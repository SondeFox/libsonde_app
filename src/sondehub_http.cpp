// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: written from the behaviour of the SondeFox apps' Kotlin SondeHubClient.put(),
// acceptedWithIssuesMessage, collectUploadIssueMessages and
// boundedResponseText. The JSON acceptance rules follow what
// kotlinx.serialization's Json.parseToJsonElement accepts on the phones (strict
// keys, unquoted literal values, no trailing commas, EOF after the root), so the
// 202 text matches the Kotlin on malformed bodies too.
#include "sonde_app/sondehub_http.h"

#include "sondehub_detail.h"

#include <string.h>

namespace sonde_app::sondehub {

namespace {

constexpr int kMaxMessages = 4;
constexpr int kDetailUnits = 240;     // per message, UTF-16 units
constexpr int kSummaryUnits = 512;    // whole detail, UTF-16 units
constexpr size_t kMsgBytes = 9 + kDetailUnits * 3 + 8;  // "warning: " + 240 BMP chars
constexpr int kMaxJsonDepth = 256;
constexpr int kMaxCollectDepth = 16;  // deviation: kotlinx has no depth bound
constexpr const char kGeneric[] = "SondeHub reported upload errors or warnings";

void copy_out(const char* s, char* out, size_t cap) {
    if (!cap) return;
    const size_t n = strlen(s);
    const size_t k = n < cap - 1 ? n : cap - 1;
    memcpy(out, s, k);
    out[k] = '\0';
}

// Encodes cp as UTF-8; surrogate code points (lone UTF-16 halves) become '?',
// as the JVM's UTF-8 encoder writes them.
size_t utf8_encode(uint32_t cp, char* o) {
    if (cp >= 0xD800 && cp <= 0xDFFF) {
        o[0] = '?';
        return 1;
    }
    if (cp < 0x80) {
        o[0] = static_cast<char>(cp);
        return 1;
    }
    if (cp < 0x800) {
        o[0] = static_cast<char>(0xC0 | (cp >> 6));
        o[1] = static_cast<char>(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        o[0] = static_cast<char>(0xE0 | (cp >> 12));
        o[1] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        o[2] = static_cast<char>(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = static_cast<char>(0xF0 | (cp >> 18));
    o[1] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    o[2] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    o[3] = static_cast<char>(0x80 | (cp & 0x3F));
    return 4;
}

int units_of(uint32_t cp) { return cp >= 0x10000 ? 2 : 1; }

// Raw body text: UTF-8 code points, each malformed byte read as U+FFFD
// (okio readUtf8 replaces malformed input).
struct RawCursor {
    const char* p;
    const char* e;
    bool next(uint32_t* cp) {
        if (p >= e) return false;
        const size_t n = detail::utf8_decode(p, static_cast<size_t>(e - p), cp);
        if (n == 0) {
            *cp = 0xFFFD;
            ++p;
        } else {
            p += n;
        }
        return true;
    }
};

int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Content of a validated JSON string literal (p at the opening quote), as
// UTF-16-faithful code points: a paired 😀 is one supplementary
// code point, an unpaired surrogate escape stays a lone surrogate value.
struct JsonStringCursor {
    const char* p;   // inside the literal
    const char* e;
    bool done = false;
    explicit JsonStringCursor(const char* open, const char* end) : p(open + 1), e(end) {}
    bool next(uint32_t* cp) {
        if (done || p >= e) return false;
        const char c = *p;
        if (c == '"') {
            done = true;
            return false;
        }
        if (c != '\\') {
            RawCursor r{p, e};
            r.next(cp);
            p = r.p;
            return true;
        }
        const char x = p[1];
        p += 2;
        switch (x) {
            case 'b': *cp = 0x08; return true;
            case 'f': *cp = 0x0C; return true;
            case 'n': *cp = 0x0A; return true;
            case 'r': *cp = 0x0D; return true;
            case 't': *cp = 0x09; return true;
            case 'u': {
                uint32_t v = 0;
                for (int i = 0; i < 4; ++i) v = (v << 4) | static_cast<uint32_t>(hexval(p[i]));
                p += 4;
                if (v >= 0xD800 && v <= 0xDBFF && p + 6 <= e && p[0] == '\\' && p[1] == 'u') {
                    uint32_t lo = 0;
                    bool ok = true;
                    for (int i = 0; i < 4; ++i) {
                        const int h = hexval(p[2 + i]);
                        if (h < 0) ok = false;
                        lo = (lo << 4) | static_cast<uint32_t>(h < 0 ? 0 : h);
                    }
                    if (ok && lo >= 0xDC00 && lo <= 0xDFFF) {
                        p += 6;
                        v = 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00);
                    }
                }
                *cp = v;
                return true;
            }
            default: *cp = static_cast<unsigned char>(x); return true;  // " \ /
        }
    }
};

// Appends text while counting UTF-16 units against a budget (Kotlin take()).
struct UnitWriter {
    char* out;
    size_t cap;
    int budget;
    size_t n = 0;
    int units = 0;
    bool full = false;
    UnitWriter(char* o, size_t c, int b) : out(o), cap(c), budget(b) {}
    void add_cp(uint32_t cp) {
        if (full) return;
        const int w = units_of(cp);
        if (units + w > budget) {
            if (units < budget && n + 1 < cap) {
                out[n++] = '?';  // take() kept half a surrogate pair
                ++units;
            }
            full = true;
            return;
        }
        char tmp[4];
        const size_t k = utf8_encode(cp, tmp);
        if (n + k >= cap) {
            full = true;
            return;
        }
        memcpy(out + n, tmp, k);
        n += k;
        units += w;
    }
    void add(const char* s, size_t len) {
        RawCursor r{s, s + len};
        uint32_t cp = 0;
        while (!full && r.next(&cp)) add_cp(cp);
    }
};

// boundedResponseText: trim (Kotlin whitespace), collapse each run of Java
// \s to one space, take `max_units` UTF-16 units. Returns the UTF-8 length.
template <typename Cursor>
size_t bounded_text(Cursor cur, char* out, size_t cap, int max_units) {
    UnitWriter w(out, cap, max_units);
    // Interior whitespace is written speculatively and rolled back if the
    // text ends after it (trimEnd), so no second buffer is needed.
    bool started = false;
    bool in_run = false;
    bool pending = false;  // whitespace written since the last visible char
    size_t mark_n = 0;
    int mark_units = 0;
    bool mark_full = false;
    uint32_t cp = 0;
    while (cur.next(&cp)) {
        if (detail::kotlin_whitespace(cp)) {
            if (!started) continue;  // trimStart
            if (!pending) {
                pending = true;
                mark_n = w.n;
                mark_units = w.units;
                mark_full = w.full;
            }
            uint32_t c = cp;
            if (cp < 0x80 && detail::java_regex_space(static_cast<unsigned char>(cp))) {
                if (in_run) continue;
                in_run = true;
                c = ' ';
            } else {
                in_run = false;
            }
            w.add_cp(c);  // no-op once the budget is spent
            continue;
        }
        started = true;
        in_run = false;
        pending = false;
        w.add_cp(cp);
        if (w.full) break;  // the prefix ends on visible text: nothing later matters
    }
    if (pending) {  // trailing whitespace: trimmed before take()
        w.n = mark_n;
        w.units = mark_units;
        w.full = mark_full;
    }
    if (cap) out[w.n < cap ? w.n : cap - 1] = '\0';
    return w.n;
}

// ---------------------------------------------------------------- JSON ---

bool json_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

const char* skip_ws(const char* p, const char* e) {
    while (p < e && json_ws(*p)) ++p;
    return p;
}

// kotlinx TC_OTHER: may appear in an unquoted literal value.
bool literal_char(char ch) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c < 0x20) return false;
    switch (c) {
        case ' ': case ',': case ':': case '{': case '}': case '[': case ']': case '"': case '\\':
            return false;
        default:
            return true;
    }
}

// p at the opening quote; returns past the closing quote or nullptr.
const char* skip_string(const char* p, const char* e) {
    ++p;
    while (p < e) {
        const char c = *p;
        if (c == '"') return p + 1;
        if (c == '\\') {
            if (p + 1 >= e) return nullptr;
            const char x = p[1];
            if (x == 'u') {
                if (p + 6 > e) return nullptr;
                for (int i = 0; i < 4; ++i) {
                    if (hexval(p[2 + i]) < 0) return nullptr;
                }
                p += 6;
                continue;
            }
            if (x != '"' && x != '\\' && x != '/' && x != 'b' && x != 'f' && x != 'n' &&
                x != 'r' && x != 't') {
                return nullptr;
            }
            p += 2;
            continue;
        }
        ++p;
    }
    return nullptr;
}

// Validates the whole body as one JSON element followed by EOF.
bool json_validate(const char* s, const char* e) {
    uint8_t stack[kMaxJsonDepth];  // 1 = object, 2 = array
    int depth = 0;
    const char* p = skip_ws(s, e);
    enum { kValue, kKey, kAfter } state = kValue;
    for (;;) {
        if (state == kValue) {
            if (p >= e) return false;
            const char c = *p;
            if (c == '{' || c == '[') {
                if (depth >= kMaxJsonDepth) return false;
                stack[depth++] = c == '{' ? 1 : 2;
                p = skip_ws(p + 1, e);
                if (p < e && *p == (c == '{' ? '}' : ']')) {
                    ++p;
                    --depth;
                    state = kAfter;
                } else {
                    state = c == '{' ? kKey : kValue;
                }
                continue;
            }
            if (c == '"') {
                p = skip_string(p, e);
                if (!p) return false;
                state = kAfter;
                continue;
            }
            const char* q = p;
            while (q < e && literal_char(*q)) ++q;
            if (q == p) return false;
            p = q;
            state = kAfter;
            continue;
        }
        if (state == kKey) {
            p = skip_ws(p, e);
            if (p >= e || *p != '"') return false;
            p = skip_string(p, e);
            if (!p) return false;
            p = skip_ws(p, e);
            if (p >= e || *p != ':') return false;
            p = skip_ws(p + 1, e);
            state = kValue;
            continue;
        }
        // kAfter
        p = skip_ws(p, e);
        if (depth == 0) return p == e;
        if (p >= e) return false;
        const uint8_t top = stack[depth - 1];
        if (*p == ',') {
            p = skip_ws(p + 1, e);
            state = top == 1 ? kKey : kValue;
            continue;
        }
        if ((top == 1 && *p == '}') || (top == 2 && *p == ']')) {
            ++p;
            --depth;
            continue;
        }
        return false;
    }
}

// Past one validated value starting at p.
const char* skip_value(const char* p, const char* e) {
    if (*p == '"') return skip_string(p, e);
    if (*p == '{' || *p == '[') {
        int depth = 0;
        while (p < e) {
            const char c = *p;
            if (c == '"') {
                p = skip_string(p, e);
                continue;
            }
            if (c == '{' || c == '[') ++depth;
            if (c == '}' || c == ']') {
                if (--depth == 0) return p + 1;
            }
            ++p;
        }
        return e;
    }
    while (p < e && literal_char(*p)) ++p;
    return p;
}

// Does the string literal at p decode to exactly `key` (ASCII)?
bool string_is(const char* p, const char* e, const char* key) {
    JsonStringCursor c(p, e);
    uint32_t cp = 0;
    size_t i = 0;
    while (c.next(&cp)) {
        if (key[i] == '\0' || static_cast<unsigned char>(key[i]) != cp) return false;
        ++i;
    }
    return key[i] == '\0';
}

// The value of the LAST member named `key` of the object at p (kotlinx keeps
// the last duplicate), or nullptr.
const char* member(const char* obj, const char* e, const char* key) {
    const char* found = nullptr;
    const char* p = skip_ws(obj + 1, e);
    if (p < e && *p == '}') return nullptr;
    while (p < e) {
        const char* k = p;
        p = skip_string(p, e);
        p = skip_ws(p, e);
        p = skip_ws(p + 1, e);  // ':'
        if (string_is(k, e, key)) found = p;
        p = skip_value(p, e);
        p = skip_ws(p, e);
        if (p >= e || *p != ',') break;
        p = skip_ws(p + 1, e);
    }
    return found;
}

bool is_literal_null(const char* p, const char* e) {
    const char* q = skip_value(p, e);
    return q - p == 4 && memcmp(p, "null", 4) == 0;
}

enum class Kind : uint8_t { None, Error, Warning };

// Up to four messages as descriptors (the JSON string value and its label),
// regenerated on output, so the parse needs one text buffer, not four.
// distinct() compares a 64-bit FNV-1a hash of each bounded message (a
// collision would hide a message; probability ~2^-64 per pair).
struct Messages {
    const char* value[kMaxMessages];
    Kind kind[kMaxMessages];
    uint64_t hash[kMaxMessages];
    int n = 0;
};

size_t label(Kind kind, char* dst) {
    if (kind == Kind::Error) {
        memcpy(dst, "error: ", 7);
        return 7;
    }
    if (kind == Kind::Warning) {
        memcpy(dst, "warning: ", 9);
        return 9;
    }
    return 0;
}

// The bounded message text with its label; 0 = blank after trimming.
size_t render_message(Kind kind, const char* v, const char* e, char* dst, size_t cap) {
    const size_t o = label(kind, dst);
    const size_t k = bounded_text(JsonStringCursor(v, e), dst + o, cap - o, kDetailUnits);
    return k == 0 ? 0 : o + k;
}

void add_message(Messages& m, Kind kind, const char* v, const char* e) {
    if (m.n >= kMaxMessages || !v || *v != '"') return;  // only string primitives
    char text[kMsgBytes];
    const size_t n = render_message(kind, v, e, text, sizeof text);
    if (n == 0) return;
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; ++i) {
        h ^= static_cast<unsigned char>(text[i]);
        h *= 1099511628211ULL;
    }
    m.value[m.n] = v;
    m.kind[m.n] = kind;
    m.hash[m.n] = h ^ n;
    ++m.n;
}

void collect(Messages& m, const char* v, const char* e, Kind kind, int depth) {
    if (m.n >= kMaxMessages || !v || depth > kMaxCollectDepth) return;
    if (*v == '[') {
        const char* p = skip_ws(v + 1, e);
        if (p < e && *p == ']') return;
        while (p < e) {
            collect(m, p, e, kind, depth + 1);
            if (m.n >= kMaxMessages) break;
            p = skip_ws(skip_value(p, e), e);
            if (p >= e || *p != ',') break;
            p = skip_ws(p + 1, e);
        }
        return;
    }
    if (*v == '{') {
        if (kind == Kind::None) {
            add_message(m, Kind::Error, member(v, e, "error_message"), e);
            add_message(m, Kind::Warning, member(v, e, "warning_message"), e);
            collect(m, member(v, e, "errors"), e, Kind::Error, depth + 1);
            collect(m, member(v, e, "warnings"), e, Kind::Warning, depth + 1);
            // A gateway's single top-level message, only when nothing precise was found.
            if (m.n == 0) add_message(m, Kind::None, member(v, e, "message"), e);
            if (m.n == 0) add_message(m, Kind::None, member(v, e, "body"), e);
        } else {
            const int before = m.n;
            const char* primary = kind == Kind::Warning ? "warning_message" : "error_message";
            const char* alternate = kind == Kind::Warning ? "error_message" : "warning_message";
            add_message(m, kind, member(v, e, primary), e);
            add_message(m, kind, member(v, e, alternate), e);
            if (m.n == before) {
                add_message(m, kind, member(v, e, "message"), e);
                if (m.n == before) add_message(m, kind, member(v, e, "body"), e);
            }
            // Tolerate an extra envelope; never visit any other key (`payload`).
            collect(m, member(v, e, "errors"), e, Kind::Error, depth + 1);
            collect(m, member(v, e, "warnings"), e, Kind::Warning, depth + 1);
        }
        return;
    }
    if (*v == '"') add_message(m, kind, v, e);
}

bool body_is_blank(const char* body, size_t len) {
    RawCursor r{body, body + len};
    uint32_t cp = 0;
    while (r.next(&cp)) {
        if (!detail::kotlin_whitespace(cp)) return false;
    }
    return true;
}

char first_non_ws(const char* body, size_t len) {
    RawCursor r{body, body + len};
    uint32_t cp = 0;
    while (r.next(&cp)) {
        if (!detail::kotlin_whitespace(cp)) return cp < 0x80 ? static_cast<char>(cp) : '\x01';
    }
    return '\0';
}

}  // namespace

size_t accepted_with_issues_message(const char* body, size_t len, bool body_complete, char* out,
                                    size_t cap) {
    if (cap == 0) return 0;
    if (!body_complete || !body) len = 0;  // an oversized body is not read at all
    Messages m;
    if (len && json_validate(body, body + len)) {
        const char* root = skip_ws(body, body + len);
        if (!is_literal_null(root, body + len)) collect(m, root, body + len, Kind::None, 0);
    }
    // distinct(): keep first occurrences.
    int keep[kMaxMessages];
    int nk = 0;
    for (int i = 0; i < m.n; ++i) {
        bool dup = false;
        for (int j = 0; j < nk && !dup; ++j) dup = m.hash[keep[j]] == m.hash[i];
        if (!dup) keep[nk++] = i;
    }
    static const char kPrefix[] = "HTTP 202: ";
    const size_t pn = (sizeof kPrefix - 1) < cap - 1 ? (sizeof kPrefix - 1) : cap - 1;
    memcpy(out, kPrefix, pn);
    UnitWriter w(out + pn, cap - pn, kSummaryUnits);  // take(512) of the detail
    char text[kMsgBytes];
    if (nk > 0) {
        for (int j = 0; j < nk && !w.full; ++j) {
            if (j) w.add("; ", 2);
            const size_t n = render_message(m.kind[keep[j]], m.value[keep[j]], body + len, text, sizeof text);
            w.add(text, n);
        }
    } else if (len == 0 || body_is_blank(body, len)) {
        w.add(kGeneric, sizeof kGeneric - 1);
    } else {
        const char c = first_non_ws(body, len);
        if (c == '{' || c == '[') {
            w.add(kGeneric, sizeof kGeneric - 1);
        } else {
            const size_t k = bounded_text(RawCursor{body, body + len}, text, sizeof text, kDetailUnits);
            w.add(text, k);
        }
    }
    const size_t total = pn + w.n;
    out[total < cap ? total : cap - 1] = '\0';
    return strlen(out);
}

bool parse_kotlin_long(const char* s, int64_t* out) {
    if (!s || !*s) return false;
    size_t i = 0;
    bool negative = false;
    if (s[0] < '0') {
        if (s[1] == '\0') return false;
        if (s[0] == '-') {
            negative = true;
        } else if (s[0] != '+') {
            return false;
        }
        i = 1;
    }
    // Accumulate negatively like Kotlin so Long.MIN_VALUE parses.
    const int64_t limit = negative ? INT64_MIN : -INT64_MAX;
    const int64_t mul_min = limit / 10;
    int64_t result = 0;
    for (; s[i]; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        const int d = s[i] - '0';
        if (result < mul_min) return false;
        result *= 10;
        if (result < limit + d) return false;
        result -= d;
    }
    *out = negative ? result : -result;
    return true;
}

const char* telemetry_path(Endpoint e) {
    return e == Endpoint::Amateur ? kPathAmateurTelemetry : kPathTelemetry;
}

Outcome outcome_skipped() { return Outcome{}; }

Outcome outcome_success(int64_t count) {
    Outcome o;
    o.kind = Outcome::Kind::Success;
    o.count = count;
    return o;
}

Outcome map_http_response(int status, const char* retry_after, const char* body, size_t body_len,
                          bool body_complete, int64_t success_count) {
    Outcome o;
    o.code = status;
    if (status == 202) {
        o.kind = Outcome::Kind::Accepted;
        accepted_with_issues_message(body, body_len, body_complete, o.message, sizeof o.message);
    } else if (status == 429) {
        o.kind = Outcome::Kind::Throttled;
        int64_t secs = 0;
        if (!retry_after || !parse_kotlin_long(retry_after, &secs)) secs = kDefaultRetryAfterMs / 1000;
        o.retry_after_ms = detail::wmul(secs, 1000);
    } else if (status >= 200 && status <= 299) {
        o.kind = Outcome::Kind::Success;
        o.count = success_count;
    } else {
        o.kind = Outcome::Kind::Error;
        char num[24];
        detail::format_i64(status, num);
        char msg[40] = "HTTP ";
        strcat(msg, num);
        copy_out(msg, o.message, sizeof o.message);
    }
    return o;
}

Outcome map_transport_error(const char* message) {
    Outcome o;
    o.kind = Outcome::Kind::Error;
    o.code = 0;
    copy_out(message && *message ? message : "network error", o.message, sizeof o.message);
    return o;
}

size_t user_agent(const Identity& id, const char* platform, char* out, size_t cap) {
    BufferSink s(out, cap);
    s.put(id.software_name);
    s.put_char('/');
    s.put(id.software_version);
    s.put(" (");
    s.put(platform ? platform : "");
    s.put_char(')');
    return s.size();
}

// --------------------------------------------------------- URL policy ---

namespace {

char lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

bool prefix_ci(const char* s, const char* prefix) {
    for (; *prefix; ++s, ++prefix) {
        if (lower(*s) != *prefix) return false;
    }
    return true;
}

bool equals_ci(const char* a, const char* b) {
    for (; *a && *b; ++a, ++b) {
        if (lower(*a) != lower(*b)) return false;
    }
    return *a == *b;
}

bool host_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '.';
}

}  // namespace

bool is_sondehub_host(const char* host) {
    if (!host) return false;
    const size_t n = strlen(host);
    const char* suffix = "sondehub.org";
    const size_t sn = strlen(suffix);
    if (n < sn) return false;
    if (!equals_ci(host + n - sn, suffix)) return false;
    return n == sn || host[n - sn - 1] == '.';
}

UrlVerdict check_base_url(const char* url, const UrlPolicy& policy, UrlParts* out) {
    UrlParts parts;
    if (out) *out = parts;
    if (!url) return UrlVerdict::Malformed;
    const char* p = url;
    if (prefix_ci(p, "https://")) {
        parts.https = true;
        p += 8;
        parts.port = 443;
    } else if (prefix_ci(p, "http://")) {
        parts.https = false;
        p += 7;
        parts.port = 80;
    } else {
        return strstr(url, "://") ? UrlVerdict::BadScheme : UrlVerdict::Malformed;
    }
    size_t hn = 0;
    while (host_char(p[hn])) ++hn;
    if (hn == 0 || hn >= kUrlHostMax) return UrlVerdict::Malformed;
    memcpy(parts.host, p, hn);
    parts.host[hn] = '\0';
    p += hn;
    if (*p == ':') {
        ++p;
        uint32_t port = 0;
        size_t dn = 0;
        while (p[dn] >= '0' && p[dn] <= '9') {
            port = port * 10 + static_cast<uint32_t>(p[dn] - '0');
            if (port > 65535) return UrlVerdict::Malformed;
            ++dn;
        }
        if (dn == 0 || port == 0) return UrlVerdict::Malformed;
        parts.port = static_cast<uint16_t>(port);
        p += dn;
    }
    if (*p != '\0' && *p != '/') return UrlVerdict::Malformed;
    size_t pn = strlen(p);
    while (pn > 0 && p[pn - 1] == '/') --pn;
    if (pn >= kUrlPathMax) return UrlVerdict::Malformed;
    for (size_t i = 0; i < pn; ++i) {
        const char c = p[i];
        if (c == '?' || c == '#' || c == '@' || c == ' ' || static_cast<unsigned char>(c) < 0x21) {
            return UrlVerdict::Malformed;
        }
    }
    memcpy(parts.base_path, p, pn);
    parts.base_path[pn] = '\0';
    if (!parts.https) {
        if (is_sondehub_host(parts.host)) return UrlVerdict::InsecureToSondeHub;
        if (!policy.allow_insecure_dev) return UrlVerdict::InsecureDisabled;
        if (!policy.insecure_host || !*policy.insecure_host ||
            !equals_ci(policy.insecure_host, parts.host)) {
            return UrlVerdict::InsecureHostMismatch;
        }
    }
    if (out) *out = parts;
    return UrlVerdict::Ok;
}

const char* url_verdict_name(UrlVerdict v) {
    switch (v) {
        case UrlVerdict::Ok: return "ok";
        case UrlVerdict::Malformed: return "malformed";
        case UrlVerdict::BadScheme: return "bad_scheme";
        case UrlVerdict::InsecureDisabled: return "insecure_disabled";
        case UrlVerdict::InsecureToSondeHub: return "insecure_to_sondehub";
        case UrlVerdict::InsecureHostMismatch: return "insecure_host_mismatch";
    }
    return "?";
}

}  // namespace sonde_app::sondehub

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: written from the behaviour of the SondeFox apps' Kotlin
// SondeHubClient.buildTelemetryEntry / buildListenerEntry / fmt / isoUtc /
// httpDate and JavaFormat.fixed: java.util.Formatter %.7f rounds the shortest
// round-trip digit string HALF_UP, which std::to_chars (shortest form)
// reproduces. Civil-date conversion follows Howard Hinnant's public-domain
// date algorithms (days_from_civil / civil_from_days).
#include "sonde_app/sondehub.h"

#include "amateur_packets.h"  // libsonde/src (LIBSONDE_DIR in CMakeLists.txt)
#include "sondehub_detail.h"

#include <charconv>
#include <math.h>
#include <string.h>

namespace sonde_app::sondehub {

// ------------------------------------------------------------------ sinks --

void Sink::put(const char* s) {
    if (s) write(s, strlen(s));
}

BufferSink::BufferSink(char* buf, size_t cap) : buf_(buf), cap_(cap) {
    if (cap_) buf_[0] = '\0';
}

void BufferSink::write(const char* data, size_t n) {
    if (cap_ == 0) {
        if (n) overflow_ = true;
        return;
    }
    const size_t room = cap_ - 1 - len_;
    const size_t take = n < room ? n : room;
    if (take) memcpy(buf_ + len_, data, take);
    len_ += take;
    buf_[len_] = '\0';
    if (take < n) overflow_ = true;
}

void BufferSink::clear() {
    len_ = 0;
    overflow_ = false;
    if (cap_) buf_[0] = '\0';
}

// ----------------------------------------------------------------- fmt7 ---

namespace {

// The JVM digit string for integer-valued doubles in [2^52, 2^63).
// JavaFormat.shortest reads Double.toString, and the JDK 17 the phones' JVM
// tests run on (any JDK before 19) does not print the shortest digits there:
// it prints the exact integer, rounded half-up by k decimal digits, where k
// depends only on the binary exponent E: 0 for E 52..57, 1 for E 58..60,
// 2 for E 61..62. Measured black-box on a JVM (4,000 values per binade, no
// exception). Above 2^63
// the JVM's general path still differs from the shortest digits in ~0.1-2 %
// of values; that range (>= 9.2e18) is accepted as a divergence.
// Returns 0 when the rule does not apply.
size_t jdk_integer_digits(double v, char* digits, int* e) {
    if (!(v >= 4503599627370496.0 && v < 9223372036854775808.0)) return 0;  // [2^52, 2^63)
    if (v != floor(v)) return 0;
    int exp2 = 0;
    frexp(v, &exp2);
    const int binexp = exp2 - 1;
    const int k = binexp <= 57 ? 0 : (binexp <= 60 ? 1 : 2);
    uint64_t n = static_cast<uint64_t>(v);
    int dropped = 0;
    if (k > 0) {
        uint64_t p = 1;
        for (int i = 0; i < k; ++i) p *= 10;
        const uint64_t r = n % p;
        n /= p;
        if (2 * r >= p) ++n;
        dropped = k;
    }
    char tmp[24];
    size_t len = 0;
    do {
        tmp[len++] = static_cast<char>('0' + n % 10);
        n /= 10;
    } while (n);
    for (size_t i = 0; i < len; ++i) digits[i] = tmp[len - 1 - i];
    *e = static_cast<int>(len) + dropped;
    while (len > 1 && digits[len - 1] == '0') --len;
    digits[len] = '\0';
    return len;
}

// Shortest round-trip digits of a finite, positive v as (digits, e) with
// v == 0.digits * 10^e, trailing zeros removed (JavaFormat.shortest), with
// the JVM's integer-range exception above.
size_t shortest_digits(double v, char* digits, int* e) {
    if (const size_t n = jdk_integer_digits(v, digits, e)) return n;
    char buf[64];
    const auto r = std::to_chars(buf, buf + sizeof buf, v, std::chars_format::scientific);
    const char* p = buf;
    size_t n = 0;
    while (p < r.ptr && *p != 'e') {
        if (*p != '.') digits[n++] = *p;
        ++p;
    }
    int exp10 = 0;
    if (p < r.ptr && *p == 'e') {
        ++p;
        bool neg = false;
        if (*p == '+' || *p == '-') neg = (*p++ == '-');
        while (p < r.ptr) exp10 = exp10 * 10 + (*p++ - '0');
        if (neg) exp10 = -exp10;
    }
    while (n > 1 && digits[n - 1] == '0') --n;
    digits[n] = '\0';
    *e = exp10 + 1;
    return n;
}

}  // namespace

size_t fmt7(double v, char* out, size_t cap) {
    char res[kFmt7Max];
    size_t rn = 0;
    if (!isfinite(v)) {
        res[rn++] = '0';
    } else {
        const bool neg = signbit(v);
        const double a = fabs(v);
        // q: the value scaled by 10^7 as a digit string (JavaFormat.fixed).
        char q[kFmt7Max];
        size_t qn = 0;
        if (a == 0.0) {
            q[qn++] = '0';
        } else {
            char digits[40];
            int e = 0;
            const size_t dn = shortest_digits(a, digits, &e);
            const int keep = e + 7;
            if (keep >= static_cast<int>(dn)) {
                memcpy(q, digits, dn);
                qn = dn;
                for (int i = 0; i < keep - static_cast<int>(dn); ++i) q[qn++] = '0';
            } else if (keep > 0) {
                memcpy(q, digits, static_cast<size_t>(keep));
                qn = static_cast<size_t>(keep);
                if (digits[keep] >= '5') {  // HALF_UP; may carry into a new digit
                    size_t i = qn;
                    while (i > 0 && q[i - 1] == '9') q[--i] = '0';
                    if (i == 0) {
                        memmove(q + 1, q, qn);
                        q[0] = '1';
                        ++qn;
                    } else {
                        ++q[i - 1];
                    }
                }
            } else if (keep == 0) {
                q[qn++] = digits[0] >= '5' ? '1' : '0';
            } else {
                q[qn++] = '0';
            }
        }
        if (neg) res[rn++] = '-';
        if (qn > 7) {
            memcpy(res + rn, q, qn - 7);
            rn += qn - 7;
            res[rn++] = '.';
            memcpy(res + rn, q + qn - 7, 7);
            rn += 7;
        } else {
            res[rn++] = '0';
            res[rn++] = '.';
            for (size_t i = qn; i < 7; ++i) res[rn++] = '0';
            memcpy(res + rn, q, qn);
            rn += qn;
        }
        while (rn > 0 && res[rn - 1] == '0') --rn;   // trimEnd('0')
        if (rn > 0 && res[rn - 1] == '.') --rn;      // trimEnd('.')
    }
    if (cap == 0) return 0;
    const size_t n = rn < cap - 1 ? rn : cap - 1;
    memcpy(out, res, n);
    out[n] = '\0';
    return n;
}

// ------------------------------------------------------------- calendar ---

namespace {

struct Civil {
    int64_t year;
    int month;  // 1..12
    int day;    // 1..31
};

Civil civil_from_days(int64_t z) {
    z += 719468;
    const int64_t era = detail::floor_div(z, 146097);
    const int64_t doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153;
    const int64_t d = doy - (153 * mp + 2) / 5 + 1;
    const int64_t m = mp < 10 ? mp + 3 : mp - 9;
    return Civil{yoe + era * 400 + (m <= 2 ? 1 : 0), static_cast<int>(m), static_cast<int>(d)};
}

void put2(char* p, int v) {
    p[0] = static_cast<char>('0' + v / 10);
    p[1] = static_cast<char>('0' + v % 10);
}

size_t finish(const char* tmp, size_t n, char* out, size_t cap) {
    if (cap == 0) return 0;
    const size_t k = n < cap - 1 ? n : cap - 1;
    memcpy(out, tmp, k);
    out[k] = '\0';
    return k;
}

constexpr const char* kDays[7] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
constexpr const char* kMonths[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                     "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

}  // namespace

size_t iso_utc(int64_t ms, char* out, size_t cap) {
    const int64_t secs = detail::floor_div(ms, 1000);
    const int milli = static_cast<int>(detail::floor_mod(ms, 1000));
    const int64_t days = detail::floor_div(secs, 86400);
    const int sod = static_cast<int>(detail::floor_mod(secs, 86400));
    const Civil c = civil_from_days(days);
    char tmp[48];
    size_t n = 0;
    if (c.year > 9999) {
        tmp[n++] = '+';
        n += detail::format_i64(c.year, tmp + n);
    } else if (c.year >= 0) {
        const int y = static_cast<int>(c.year);
        tmp[n++] = static_cast<char>('0' + y / 1000);
        tmp[n++] = static_cast<char>('0' + (y / 100) % 10);
        tmp[n++] = static_cast<char>('0' + (y / 10) % 10);
        tmp[n++] = static_cast<char>('0' + y % 10);
    } else {
        // java.time: a '-' and at least four digits.
        tmp[n++] = '-';
        char digits[24];
        const size_t dn = detail::format_i64(-c.year, digits);
        for (size_t i = dn; i < 4; ++i) tmp[n++] = '0';
        memcpy(tmp + n, digits, dn);
        n += dn;
    }
    tmp[n++] = '-';
    put2(tmp + n, c.month); n += 2;
    tmp[n++] = '-';
    put2(tmp + n, c.day); n += 2;
    tmp[n++] = 'T';
    put2(tmp + n, sod / 3600); n += 2;
    tmp[n++] = ':';
    put2(tmp + n, (sod / 60) % 60); n += 2;
    tmp[n++] = ':';
    put2(tmp + n, sod % 60); n += 2;
    if (milli != 0) {
        tmp[n++] = '.';
        tmp[n++] = static_cast<char>('0' + milli / 100);
        tmp[n++] = static_cast<char>('0' + (milli / 10) % 10);
        tmp[n++] = static_cast<char>('0' + milli % 10);
    }
    tmp[n++] = 'Z';
    return finish(tmp, n, out, cap);
}

size_t http_date(int64_t ms, char* out, size_t cap) {
    const int64_t secs = detail::floor_div(ms, 1000);
    const int64_t days = detail::floor_div(secs, 86400);
    const int sod = static_cast<int>(detail::floor_mod(secs, 86400));
    const Civil c = civil_from_days(days);
    const int dow = static_cast<int>(detail::floor_mod(days + 3, 7));  // 1970-01-01 was a Thursday
    char tmp[64];
    size_t n = 0;
    memcpy(tmp, kDays[dow], 3); n += 3;
    tmp[n++] = ',';
    tmp[n++] = ' ';
    put2(tmp + n, c.day); n += 2;
    tmp[n++] = ' ';
    memcpy(tmp + n, kMonths[c.month - 1], 3); n += 3;
    tmp[n++] = ' ';
    n += detail::format_i64(c.year, tmp + n);
    tmp[n++] = ' ';
    put2(tmp + n, sod / 3600); n += 2;
    tmp[n++] = ':';
    put2(tmp + n, (sod / 60) % 60); n += 2;
    tmp[n++] = ':';
    put2(tmp + n, sod % 60); n += 2;
    memcpy(tmp + n, " GMT", 4); n += 4;
    return finish(tmp, n, out, cap);
}

// ----------------------------------------------------------------- json ---

void json_string(Sink& out, const char* s) {
    static const char kHex[] = "0123456789abcdef";
    out.put_char('"');
    const char* run = s;
    const char* p = s;
    for (; *p; ++p) {
        const unsigned char c = static_cast<unsigned char>(*p);
        if (c != '\\' && c != '"' && c >= 0x20) continue;
        if (p > run) out.write(run, static_cast<size_t>(p - run));
        if (c == '\\') {
            out.write("\\\\", 2);
        } else if (c == '"') {
            out.write("\\\"", 2);
        } else {
            const char esc[6] = {'\\', 'u', '0', '0', kHex[c >> 4], kHex[c & 15]};
            out.write(esc, 6);
        }
        run = p + 1;
    }
    if (p > run) out.write(run, static_cast<size_t>(p - run));
    out.put_char('"');
}

namespace {

void put_key(Sink& out, bool* first, const char* key) {
    if (!*first) out.put_char(',');
    *first = false;
    out.put_char('"');
    out.put(key);
    out.write("\":", 2);
}

void put_fmt(Sink& out, double v) {
    char buf[kFmt7Max];
    const size_t n = fmt7(v, buf, sizeof buf);
    out.write(buf, n);
}

void put_i64(Sink& out, int64_t v) {
    char buf[24];
    const size_t n = detail::format_i64(v, buf);
    out.write(buf, n);
}

void put_iso(Sink& out, int64_t ms) {
    char buf[kIsoMax + 16];
    out.put_char('"');
    out.write(buf, iso_utc(ms, buf, sizeof buf));
    out.put_char('"');
}

// Kotlin Double.toInt(): NaN -> 0, saturating, truncation toward zero.
int32_t kotlin_to_int(double d) {
    if (isnan(d)) return 0;
    if (d >= 2147483647.0) return 2147483647;
    if (d <= -2147483648.0) return static_cast<int32_t>(-2147483647 - 1);
    return static_cast<int32_t>(d);
}

bool float_finite(float f) { return isfinite(f); }

// The Amateur builders print their fields with ", " between them (the
// Kotlin joins that map with the default separator).
void put_key_amateur(Sink& out, bool* first, const char* key) {
    if (!*first) out.write(", ", 2);
    *first = false;
    out.put_char('"');
    out.put(key);
    out.write("\":", 2);
}

void amateur_head(const Identity& id, const Station& s, int64_t received, int64_t frame,
                  const char* modulation, bool* first, Sink& out) {
    out.put_char('{');
    put_key_amateur(out, first, "software_name");
    json_string(out, id.software_name);
    put_key_amateur(out, first, "software_version");
    json_string(out, id.software_version);
    put_key_amateur(out, first, "uploader_callsign");
    json_string(out, s.callsign);
    put_key_amateur(out, first, "time_received");
    put_iso(out, received);
    put_key_amateur(out, first, "frame");
    put_i64(out, frame);
    put_key_amateur(out, first, "modulation");
    json_string(out, modulation);
}

void amateur_double(Sink& out, bool* first, const char* key, double v) {
    put_key_amateur(out, first, key);
    put_fmt(out, v);
}

// appendAmateurMetadata: receiver-side fields shared by every Amateur
// modulation, in one order.
void amateur_tail(const Station& s, const Frame& f, const double* rx_pos3, bool* first,
                  Sink& out) {
    if (f.freq_hz > 0) amateur_double(out, first, "frequency", static_cast<double>(f.freq_hz) / 1e6);
    if (float_finite(f.snr_db)) amateur_double(out, first, "snr", static_cast<double>(f.snr_db));
    const char* radio = entry_radio(s, f.receiver);
    const char* antenna = entry_antenna(s, f.receiver);
    if (!is_blank(radio)) {
        put_key_amateur(out, first, "uploader_radio");
        json_string(out, radio);
    }
    if (!is_blank(antenna)) {
        put_key_amateur(out, first, "uploader_antenna");
        json_string(out, antenna);
    }
    if (rx_pos3 && position_valid(rx_pos3[0], rx_pos3[1]) && isfinite(rx_pos3[2])) {
        put_key_amateur(out, first, "uploader_position");
        out.put_char('[');
        put_fmt(out, rx_pos3[0]);
        out.put_char(',');
        put_fmt(out, rx_pos3[1]);
        out.put_char(',');
        put_fmt(out, rx_pos3[2]);
        out.put_char(']');
    }
    out.put_char('}');
}

bool time_of_day_matches(int64_t sonde_utc_ms, int time_of_day) {
    return (sonde_utc_ms % 86400000LL) / 1000 == static_cast<int64_t>(time_of_day);
}

// buildRttyAmateurEntry: every telemetry value comes from the re-verified
// original sentence; the tracker labels its AHT10 readings as external.
// Custom kit fields and the raw sentence stay local.
void build_rtty_entry(const Identity& id, const Station& s, const Frame& f,
                      const double* rx_pos3, int64_t now_ms, Sink& out) {
    const int64_t received = f.rx_utc_ms > 0 ? f.rx_utc_ms : now_ms;
    sonde_amateur::OpenStratoKit kit;
    const bool have = detail::rtty_source(f, &kit);
    bool first = true;
    amateur_head(id, s, received, have ? kit.packet_number : f.frame_counter, "RTTY", &first, out);
    if (have && position_valid(kit.latitude_deg, kit.longitude_deg)) {
        amateur_double(out, &first, "lat", kit.latitude_deg);
        amateur_double(out, &first, "lon", kit.longitude_deg);
    }
    if (have && isfinite(kit.altitude_m)) amateur_double(out, &first, "alt", kit.altitude_m);
    if (have && f.sonde_utc_ms > 0 && time_of_day_matches(f.sonde_utc_ms, kit.timeOfDaySeconds()) &&
        is_plausible_sonde_time(f.sonde_utc_ms, received)) {
        put_key_amateur(out, &first, "datetime");
        put_iso(out, f.sonde_utc_ms);
    }
    char callsign[kSerialMax];
    if (amateur_payload_callsign(f, callsign, sizeof callsign)) {
        put_key_amateur(out, &first, "payload_callsign");
        json_string(out, callsign);
    }
    put_key_amateur(out, &first, "baud_rate");
    put_i64(out, sonde_amateur::kOpenStratoKitBaud);
    if (have && kit.has_temperature) amateur_double(out, &first, "ext_temperature", kit.temperature_c);
    if (have && kit.has_humidity) amateur_double(out, &first, "ext_humidity", kit.humidity_pct);
    if (have && kit.has_battery) amateur_double(out, &first, "batt", kit.battery_v);
    if (have && kit.satellites >= 0) {
        put_key_amateur(out, &first, "sats");
        put_i64(out, kit.satellites);
    }
    amateur_tail(s, f, rx_pos3, &first, out);
}

// buildAmateurTelemetryEntry: the published Amateur schema; the payload
// callsign is distinct from this station's callsign. A Horus V3 entry is
// built from the re-verified packet, V1 / V2 from the frame.
void build_horus_entry(const Identity& id, const Station& s, const Frame& f,
                       const double* rx_pos3, int64_t now_ms, Sink& out) {
    const int64_t received = f.rx_utc_ms > 0 ? f.rx_utc_ms : now_ms;
    const bool v3 = f.type == SondeType::HORUS_V3;
    sonde_amateur::HorusV3 p;
    const bool have = v3 && detail::horus_v3_source(f, &p);
    bool first = true;
    amateur_head(id, s, received, have ? p.frame_counter : f.frame_counter, "Horus Binary", &first,
                 out);
    const bool has_position = v3 ? (have && p.has_position) : true;
    const double lat = v3 ? p.latitude_deg : f.lat_deg;
    const double lon = v3 ? p.longitude_deg : f.lon_deg;
    if (has_position && position_valid(lat, lon)) {
        amateur_double(out, &first, "lat", lat);
        amateur_double(out, &first, "lon", lon);
    }
    const bool has_alt = v3 ? (have && p.has_altitude) : true;
    const double alt = v3 ? p.altitude_m : f.alt_m;
    if (has_alt && isfinite(alt)) amateur_double(out, &first, "alt", alt);
    const bool time_matches = !v3 || (have && p.time_of_day >= 0 && p.time_of_day <= 86399 &&
                                      time_of_day_matches(f.sonde_utc_ms, p.time_of_day));
    if (time_matches && is_plausible_sonde_time(f.sonde_utc_ms, received)) {
        put_key_amateur(out, &first, "datetime");
        put_iso(out, f.sonde_utc_ms);
    }
    char callsign[kSerialMax];
    if (amateur_payload_callsign(f, callsign, sizeof callsign)) {
        put_key_amateur(out, &first, "payload_callsign");
        json_string(out, callsign);
    }
    if (f.baud_rate > 0) {
        put_key_amateur(out, &first, "baud_rate");
        put_i64(out, f.baud_rate);
    }
    if (v3) {
        if (have && p.has_speed) amateur_double(out, &first, "vel_h", p.speed_mps);
        // The V3 standard temperature is external; the distinct internal
        // channel supplies `temp`.
        if (have && p.has_internal_c) amateur_double(out, &first, "temp", p.internal_c);
        if (have && p.has_external_c) amateur_double(out, &first, "ext_temperature", p.external_c);
        if (have && p.has_humidity) amateur_double(out, &first, "ext_humidity", p.humidity_pct);
        if (have && p.has_pressure) amateur_double(out, &first, "ext_pressure", p.pressure_hpa);
        if (have && p.has_climb) amateur_double(out, &first, "vel_v", p.climb_mps);
        if (have && p.has_battery) amateur_double(out, &first, "batt", p.battery_v);
        if (have && p.satellites >= 0) {
            put_key_amateur(out, &first, "sats");
            put_i64(out, p.satellites);
        }
    } else {
        if (isfinite(f.speed_mps)) amateur_double(out, &first, "vel_h", f.speed_mps);
        if (float_finite(f.temp_c)) amateur_double(out, &first, "temp", static_cast<double>(f.temp_c));
        if (float_finite(f.battery_v)) amateur_double(out, &first, "batt", static_cast<double>(f.battery_v));
        if (f.sats >= 0) {
            put_key_amateur(out, &first, "sats");
            put_i64(out, f.sats);
        }
    }
    amateur_tail(s, f, rx_pos3, &first, out);
}

}  // namespace

bool build_telemetry_entry(const Identity& id, const Station& s, const Frame& f,
                           const double* rx_pos3, int64_t now_ms, Sink& out) {
    if (f.type == SondeType::OPENSTRATOKIT) {
        build_rtty_entry(id, s, f, rx_pos3, now_ms, out);
        return true;
    }
    if (is_horus(f.type)) {
        build_horus_entry(id, s, f, rx_pos3, now_ms, out);
        return true;
    }
    const int64_t rx = f.rx_utc_ms > 0 ? f.rx_utc_ms : now_ms;
    const bool sonde_time_ok = is_plausible_sonde_time(f.sonde_utc_ms, rx);
    const int64_t datetime_ms = sonde_time_ok ? f.sonde_utc_ms : rx;

    bool first = true;
    out.put_char('{');
    put_key(out, &first, "software_name");
    json_string(out, id.software_name);
    put_key(out, &first, "software_version");
    json_string(out, id.software_version);
    put_key(out, &first, "uploader_callsign");
    json_string(out, s.callsign);
    put_key(out, &first, "time_received");
    put_iso(out, rx);
    put_key(out, &first, "manufacturer");
    json_string(out, manufacturer(f.type));
    put_key(out, &first, "type");
    json_string(out, type_tag(f.type));
    put_key(out, &first, "datetime");
    put_iso(out, datetime_ms);
    put_key(out, &first, "lat");
    put_fmt(out, f.lat_deg);
    put_key(out, &first, "lon");
    put_fmt(out, f.lon_deg);
    put_key(out, &first, "alt");
    put_fmt(out, f.alt_m);
    char ns[kSerialMax];
    if (network_serial(f.type, f.serial, ns, sizeof ns)) {
        put_key(out, &first, "serial");
        json_string(out, ns);
    }
    if (frame_is_gps_seconds(f.type)) {
        // Omitted, never fabricated from the receive clock, when the sonde
        // gave no trustworthy GPS second.
        if (sonde_time_ok) {
            put_key(out, &first, "frame");
            put_i64(out, gps_frame_seconds(f.sonde_utc_ms));
        }
    } else {
        put_key(out, &first, "frame");
        put_i64(out, f.frame_counter);
    }
    if (isfinite(f.speed_mps)) {
        put_key(out, &first, "vel_h");
        put_fmt(out, f.speed_mps);
    }
    if (isfinite(f.climb_mps)) {
        put_key(out, &first, "vel_v");
        put_fmt(out, f.climb_mps);
    }
    if (isfinite(f.heading_deg) && f.heading_deg >= 0.0 && f.heading_deg <= 360.0) {
        put_key(out, &first, "heading");
        put_fmt(out, f.heading_deg);
    }
    if (rx_pos3 && position_valid(rx_pos3[0], rx_pos3[1]) && isfinite(rx_pos3[2])) {
        put_key(out, &first, "uploader_position");
        out.put_char('[');
        put_fmt(out, rx_pos3[0]);
        out.put_char(',');
        put_fmt(out, rx_pos3[1]);
        out.put_char(',');
        put_fmt(out, rx_pos3[2]);
        out.put_char(']');
    }
    // The receiver that decoded this frame (the station's own radio
    // for every phone frame, so the Kotlin entry is unchanged).
    const char* radio = entry_radio(s, f.receiver);
    const char* antenna = entry_antenna(s, f.receiver);
    if (!is_blank(radio)) {
        put_key(out, &first, "uploader_radio");
        json_string(out, radio);
    }
    if (!is_blank(antenna)) {
        put_key(out, &first, "uploader_antenna");
        json_string(out, antenna);
    }
    if (float_finite(f.temp_c)) {
        put_key(out, &first, "temp");
        put_fmt(out, static_cast<double>(f.temp_c));
    }
    if (float_finite(f.humidity_pct)) {
        put_key(out, &first, "humidity");
        put_fmt(out, static_cast<double>(f.humidity_pct));
    }
    if (float_finite(f.pressure_hpa)) {
        put_key(out, &first, "pressure");
        put_fmt(out, static_cast<double>(f.pressure_hpa));
    }
    if (float_finite(f.battery_v)) {
        put_key(out, &first, "batt");
        put_fmt(out, static_cast<double>(f.battery_v));
    }
    // SondeHub rejects the whole frame below 4 satellites: omit, never send.
    if (f.sats >= kMinSatsToSend) {
        put_key(out, &first, "sats");
        put_i64(out, f.sats);
    }
    if (f.freq_hz > 0) {
        put_key(out, &first, "frequency");
        put_fmt(out, static_cast<double>(f.freq_hz) / 1e6);
    }
    if (strncmp(f.subtype, "RS41", 4) == 0) {
        put_key(out, &first, "subtype");
        json_string(out, f.subtype);
    } else if (f.type == SondeType::DFM06 || f.type == SondeType::DFM09 ||
               f.type == SondeType::DFM17) {
        put_key(out, &first, "subtype");
        json_string(out, short_name(f.type));
    }
    if (float_finite(f.snr_db)) {
        put_key(out, &first, "snr");
        put_fmt(out, static_cast<double>(f.snr_db));
    }
    if (f.has_burst_timer) {
        put_key(out, &first, "burst_timer");
        put_i64(out, kotlin_to_int(f.burst_timer));
    }
    out.put_char('}');
    return true;
}

bool build_listener_entry(const Identity& id, const Station& s, double lat, double lon,
                          double alt, bool mobile, Sink& out) {
    if (!position_valid(lat, lon) || !isfinite(alt)) return false;
    bool first = true;
    out.put_char('{');
    put_key(out, &first, "software_name");
    json_string(out, id.software_name);
    put_key(out, &first, "software_version");
    json_string(out, id.software_version);
    put_key(out, &first, "uploader_callsign");
    json_string(out, s.callsign);
    put_key(out, &first, "uploader_position");
    out.put_char('[');
    put_fmt(out, lat);
    out.put_char(',');
    put_fmt(out, lon);
    out.put_char(',');
    put_fmt(out, alt);
    out.put_char(']');
    put_key(out, &first, "mobile");
    out.put(mobile ? "true" : "false");
    if (!is_blank(s.radio)) {
        put_key(out, &first, "uploader_radio");
        json_string(out, s.radio);
    }
    if (!is_blank(s.antenna)) {
        put_key(out, &first, "uploader_antenna");
        json_string(out, s.antenna);
    }
    put_key(out, &first, "uploader_contact_email");
    json_string(out, is_blank(s.contact_email) ? kListenerContactEmail : s.contact_email);
    out.put_char('}');
    return true;
}

}  // namespace sonde_app::sondehub

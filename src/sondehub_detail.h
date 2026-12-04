// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: private helpers shared by the sondehub*.cpp sources. Kotlin Long
// arithmetic wraps, so the time arithmetic here wraps too; the whitespace set
// is Kotlin/JVM Char.isWhitespace (Character.isWhitespace || isSpaceChar).
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace sonde_amateur {
struct HorusV3;
struct OpenStratoKit;
}  // namespace sonde_amateur

namespace sonde_app::sondehub {
struct Frame;
namespace detail {
// The re-verified original of an Amateur frame (HorusSourcePolicy.v3Packet,
// OpenStratoKitSourcePolicy.packet); false when the frame has none that
// passes. Defined in sondehub.cpp.
bool horus_v3_source(const Frame& f, sonde_amateur::HorusV3* out);
bool rtty_source(const Frame& f, sonde_amateur::OpenStratoKit* out);
}  // namespace detail
}  // namespace sonde_app::sondehub

namespace sonde_app::sondehub::detail {

inline int64_t wadd(int64_t a, int64_t b) {
    return static_cast<int64_t>(static_cast<uint64_t>(a) + static_cast<uint64_t>(b));
}
inline int64_t wsub(int64_t a, int64_t b) {
    return static_cast<int64_t>(static_cast<uint64_t>(a) - static_cast<uint64_t>(b));
}
inline int64_t wmul(int64_t a, int64_t b) {
    return static_cast<int64_t>(static_cast<uint64_t>(a) * static_cast<uint64_t>(b));
}
inline int64_t floor_div(int64_t a, int64_t b) {
    int64_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
    return q;
}
inline int64_t floor_mod(int64_t a, int64_t b) { return wsub(a, wmul(floor_div(a, b), b)); }

// Kotlin/JVM Char.isWhitespace for a code point.
inline bool kotlin_whitespace(uint32_t cp) {
    if (cp >= 0x09 && cp <= 0x0D) return true;
    if (cp >= 0x1C && cp <= 0x20) return true;
    if (cp < 0x80) return false;
    if (cp == 0xA0 || cp == 0x1680) return true;
    if (cp >= 0x2000 && cp <= 0x200A) return true;
    return cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000;
}

// Java regex \s (the default, non-Unicode class): [ \t\n\x0B\f\r].
inline bool java_regex_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == 0x0B || c == '\f' || c == '\r';
}

// Decodes one UTF-8 sequence; returns its length, or 0 when malformed
// (overlong, surrogate, out of range or truncated).
inline size_t utf8_decode(const char* s, size_t len, uint32_t* cp) {
    if (len == 0) return 0;
    const unsigned char c = static_cast<unsigned char>(s[0]);
    if (c < 0x80) {
        *cp = c;
        return 1;
    }
    size_t n;
    uint32_t v;
    uint32_t min;
    if ((c & 0xE0) == 0xC0) {
        n = 2; v = c & 0x1F; min = 0x80;
    } else if ((c & 0xF0) == 0xE0) {
        n = 3; v = c & 0x0F; min = 0x800;
    } else if ((c & 0xF8) == 0xF0) {
        n = 4; v = c & 0x07; min = 0x10000;
    } else {
        return 0;
    }
    if (len < n) return 0;
    for (size_t i = 1; i < n; ++i) {
        const unsigned char cc = static_cast<unsigned char>(s[i]);
        if ((cc & 0xC0) != 0x80) return 0;
        v = (v << 6) | (cc & 0x3F);
    }
    if (v < min || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) return 0;
    *cp = v;
    return n;
}

// Writes a decimal int64 into buf (>= 21 bytes); returns the length.
inline size_t format_i64(int64_t v, char* buf) {
    char tmp[24];
    size_t n = 0;
    uint64_t u = v < 0 ? (~static_cast<uint64_t>(v) + 1u) : static_cast<uint64_t>(v);
    do {
        tmp[n++] = static_cast<char>('0' + (u % 10u));
        u /= 10u;
    } while (u);
    size_t o = 0;
    if (v < 0) buf[o++] = '-';
    while (n) buf[o++] = tmp[--n];
    buf[o] = '\0';
    return o;
}

}  // namespace sonde_app::sondehub::detail

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: written from the public NMEA 0183 sentence layouts (GGA, RMC,
// GSA, VTG, GSV). Civil-date conversion follows Howard Hinnant's
// public-domain date algorithms (days_from_civil).
#include "sonde_app/nmea.h"

#include <math.h>
#include <string.h>

namespace sonde_app::nmea {

namespace {

constexpr int kMaxFields = 40;
constexpr double kKnotToMps = 1852.0 / 3600.0;
constexpr double kKmhToMps = 1000.0 / 3600.0;

struct Field {
    const char* p = nullptr;
    size_t n = 0;
    bool empty() const { return n == 0; }
    bool is(char c) const { return n == 1 && p[0] == c; }
};

int split(const char* s, size_t len, Field* f, int maxf) {
    int k = 0;
    size_t start = 0;
    for (size_t i = 0; i <= len; ++i) {
        if (i == len || s[i] == ',') {
            if (k >= maxf) return -1;
            f[k].p = s + start;
            f[k].n = i - start;
            ++k;
            start = i + 1;
        }
    }
    return k;
}

bool is_digit(char c) { return c >= '0' && c <= '9'; }

int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

bool parse_uint(const Field& f, uint32_t* out) {
    if (f.empty() || f.n > 9) return false;
    uint32_t v = 0;
    for (size_t i = 0; i < f.n; ++i) {
        if (!is_digit(f.p[i])) return false;
        v = v * 10 + static_cast<uint32_t>(f.p[i] - '0');
    }
    *out = v;
    return true;
}

// [+-]digits[.digits] -> integer mantissa and decimal exponent, exact.
bool parse_fixed(const Field& f, bool allow_sign, int64_t* mant, int* frac_digits) {
    if (f.empty()) return false;
    size_t i = 0;
    bool neg = false;
    if (allow_sign && (f.p[0] == '-' || f.p[0] == '+')) {
        neg = f.p[0] == '-';
        i = 1;
    }
    int64_t m = 0;
    int digits = 0, frac = 0;
    bool dot = false;
    for (; i < f.n; ++i) {
        const char c = f.p[i];
        if (c == '.') {
            if (dot) return false;
            dot = true;
            continue;
        }
        if (!is_digit(c)) return false;
        if (digits >= 17) {
            // Ignore excess precision after the decimal point only.
            if (!dot) return false;
            continue;
        }
        m = m * 10 + (c - '0');
        ++digits;
        if (dot) ++frac;
    }
    if (digits == 0) return false;
    *mant = neg ? -m : m;
    *frac_digits = frac;
    return true;
}

double pow10i(int k) {
    double p = 1.0;
    while (k-- > 0) p *= 10.0;
    return p;
}

bool parse_double(const Field& f, double* out) {
    int64_t m;
    int k;
    if (!parse_fixed(f, true, &m, &k)) return false;
    *out = static_cast<double>(m) / pow10i(k);
    return true;
}

bool parse_float_opt(const Field& f, float* out, bool* malformed) {
    if (f.empty()) {
        *out = NAN;
        return false;
    }
    double v;
    if (!parse_double(f, &v)) {
        *malformed = true;
        return false;
    }
    *out = static_cast<float>(v);
    return true;
}

// "ddmm.mmmm" / "dddmm.mmmm" with hemisphere -> signed degrees.
bool parse_coord(const Field& f, const Field& hemi, bool is_lat, double* out) {
    int64_t m;
    int k;
    if (!parse_fixed(f, false, &m, &k)) return false;
    const int64_t scale = static_cast<int64_t>(pow10i(k));
    const int64_t whole = m / scale;  // dddmm
    const int64_t deg = whole / 100;
    const double minutes = static_cast<double>(m - deg * 100 * scale) / static_cast<double>(scale);
    if (minutes >= 60.0) return false;
    double v = static_cast<double>(deg) + minutes / 60.0;
    if (v > (is_lat ? 90.0 : 180.0)) return false;
    if (is_lat ? hemi.is('S') : hemi.is('W')) {
        v = -v;
    } else if (!(is_lat ? hemi.is('N') : hemi.is('E'))) {
        return false;
    }
    *out = v;
    return true;
}

// "hhmmss[.sss]" -> ms of day.
bool parse_time(const Field& f, int32_t* ms) {
    if (f.n < 6) return false;
    for (int i = 0; i < 6; ++i) {
        if (!is_digit(f.p[i])) return false;
    }
    const int hh = (f.p[0] - '0') * 10 + (f.p[1] - '0');
    const int mm = (f.p[2] - '0') * 10 + (f.p[3] - '0');
    const int ss = (f.p[4] - '0') * 10 + (f.p[5] - '0');
    if (hh > 23 || mm > 59 || ss > 60) return false;
    int frac_ms = 0;
    if (f.n > 6) {
        if (f.p[6] != '.') return false;
        int scale = 100;
        for (size_t i = 7; i < f.n; ++i) {
            if (!is_digit(f.p[i])) return false;
            if (scale > 0) {
                frac_ms += (f.p[i] - '0') * scale;
                scale /= 10;
            }
        }
    }
    *ms = ((hh * 60 + mm) * 60 + ss) * 1000 + frac_ms;
    return true;
}

// "ddmmyy" -> yyyymmdd.
bool parse_date(const Field& f, int32_t* ymd) {
    if (f.n != 6) return false;
    for (int i = 0; i < 6; ++i) {
        if (!is_digit(f.p[i])) return false;
    }
    const int dd = (f.p[0] - '0') * 10 + (f.p[1] - '0');
    const int mo = (f.p[2] - '0') * 10 + (f.p[3] - '0');
    const int yy = (f.p[4] - '0') * 10 + (f.p[5] - '0');
    if (dd < 1 || dd > 31 || mo < 1 || mo > 12) return false;
    const int year = yy < 80 ? 2000 + yy : 1900 + yy;
    *ymd = year * 10000 + mo * 100 + dd;
    return true;
}

bool mode_char_ok(char c) {
    return c == 'A' || c == 'D' || c == 'E' || c == 'F' || c == 'M' || c == 'N' || c == 'P' ||
           c == 'R' || c == 'S';
}

}  // namespace

Fix::Fix()
    : lat_deg(NAN),
      lon_deg(NAN),
      alt_msl_m(NAN),
      geoid_sep_m(NAN),
      speed_mps(NAN),
      course_deg(NAN),
      hdop(NAN),
      pdop(NAN),
      vdop(NAN) {}

int Fix::total_in_view() const {
    int sum = 0;
    for (int t = 0; t < static_cast<int>(Talker::kCount); ++t) {
        if (t != static_cast<int>(Talker::GN)) sum += sats_in_view[t];
    }
    return sum ? sum : sats_in_view[static_cast<int>(Talker::GN)];
}

Talker talker_from(const char* two) {
    const char a = two[0], b = two[1];
    if (a == 'G' && b == 'P') return Talker::GP;
    if (a == 'G' && b == 'N') return Talker::GN;
    if (a == 'G' && b == 'L') return Talker::GL;
    if (a == 'G' && b == 'A') return Talker::GA;
    if (a == 'G' && b == 'B') return Talker::GB;
    if (a == 'B' && b == 'D') return Talker::BD;
    return Talker::Unknown;
}

int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

void Parser::reset() {
    len_ = 0;
    in_line_ = false;
    fix_ = Fix{};
    stats_ = Stats{};
}

int Parser::feed(const uint8_t* data, size_t n) {
    int applied = 0;
    for (size_t i = 0; i < n; ++i) applied += feed_byte(data[i]) ? 1 : 0;
    return applied;
}

bool Parser::feed_byte(uint8_t c) {
    if (c == '$' || c == '!') {
        // A new start mid-line abandons the partial sentence.
        in_line_ = true;
        len_ = 0;
        line_[len_++] = static_cast<char>(c);
        return false;
    }
    if (!in_line_) return false;
    if (c == '\r' || c == '\n') {
        in_line_ = false;
        return parse_sentence(line_, len_);
    }
    if (c < 0x20 || c > 0x7E) {
        in_line_ = false;
        ++stats_.parse_errors;
        return false;
    }
    if (len_ >= kMaxLine) {
        in_line_ = false;
        ++stats_.overflows;
        return false;
    }
    line_[len_++] = static_cast<char>(c);
    return false;
}

bool Parser::parse_sentence(const char* s, size_t len) {
    if (len < 2 || (s[0] != '$' && s[0] != '!')) return false;
    // Locate the checksum delimiter: it must be followed by exactly 2 hex.
    const char* star = static_cast<const char*>(memchr(s, '*', len));
    if (!star) {
        ++stats_.missing_checksum;
        return false;
    }
    const size_t body_len = static_cast<size_t>(star - s) - 1;
    if (static_cast<size_t>(star - s) + 3 != len) {
        ++stats_.checksum_errors;
        return false;
    }
    const int h1 = hexval(star[1]), h2 = hexval(star[2]);
    if (h1 < 0 || h2 < 0) {
        ++stats_.checksum_errors;
        return false;
    }
    uint8_t x = 0;
    for (size_t i = 1; i <= body_len; ++i) x ^= static_cast<uint8_t>(s[i]);
    if (x != static_cast<uint8_t>(h1 * 16 + h2)) {
        ++stats_.checksum_errors;
        return false;
    }
    ++stats_.sentences;
    return apply(s + 1, body_len);
}

bool Parser::apply(const char* body, size_t len) {
    Field f[kMaxFields];
    const int nf = split(body, len, f, kMaxFields);
    if (nf < 1) {
        ++stats_.parse_errors;
        return false;
    }
    if (f[0].n != 5 || f[0].p[0] == 'P') {
        ++stats_.unknown;
        return false;
    }
    const Talker talker = talker_from(f[0].p);
    const char* type = f[0].p + 2;
    bool malformed = false;

    if (memcmp(type, "GGA", 3) == 0) {
        if (nf < 10) goto bad;
        uint32_t quality = 0;
        if (!f[6].empty() && !parse_uint(f[6], &quality)) goto bad;
        int32_t tod;
        if (!f[1].empty()) {
            if (!parse_time(f[1], &tod)) goto bad;
            fix_.time_of_day_ms = tod;
        }
        uint32_t sats = 0;
        if (!f[7].empty()) {
            if (!parse_uint(f[7], &sats) || sats > 255) goto bad;
            fix_.sats_used = static_cast<uint8_t>(sats);
        }
        float hdop, alt, sep = NAN;
        if (parse_float_opt(f[8], &hdop, &malformed)) fix_.hdop = hdop;
        const bool have_alt = parse_float_opt(f[9], &alt, &malformed);
        if (nf > 11) parse_float_opt(f[11], &sep, &malformed);
        if (malformed) goto bad;
        fix_.fix_quality = static_cast<uint8_t>(quality > 255 ? 255 : quality);
        if (quality > 0) {
            double lat, lon;
            if (!parse_coord(f[2], f[3], true, &lat) || !parse_coord(f[4], f[5], false, &lon)) goto bad;
            fix_.lat_deg = lat;
            fix_.lon_deg = lon;
            fix_.alt_msl_m = have_alt ? alt : NAN;
            fix_.geoid_sep_m = sep;
            fix_.valid = true;
            ++fix_.position_seq;
        } else {
            fix_.valid = false;
        }
        fix_.updated |= kGGA;
        ++stats_.by_type[0];
    } else if (memcmp(type, "RMC", 3) == 0) {
        if (nf < 10) goto bad;
        if (!(f[2].is('A') || f[2].is('V'))) goto bad;
        char mode = 0;
        if (nf > 12 && !f[12].empty()) {
            if (f[12].n != 1 || !mode_char_ok(f[12].p[0])) goto bad;
            mode = f[12].p[0];
        }
        int32_t tod = -1, ymd = 0;
        if (!f[1].empty() && !parse_time(f[1], &tod)) goto bad;
        if (!f[9].empty() && !parse_date(f[9], &ymd)) goto bad;
        float knots, course;
        const bool have_speed = parse_float_opt(f[7], &knots, &malformed);
        const bool have_course = parse_float_opt(f[8], &course, &malformed);
        if (malformed) goto bad;
        if (have_course && (course < 0.0f || course > 360.0f)) goto bad;
        const bool active = f[2].is('A') && mode != 'N';
        if (active) {
            double lat, lon;
            if (!parse_coord(f[3], f[4], true, &lat) || !parse_coord(f[5], f[6], false, &lon)) goto bad;
            fix_.lat_deg = lat;
            fix_.lon_deg = lon;
            fix_.valid = true;
            ++fix_.position_seq;
        } else {
            fix_.valid = false;
        }
        fix_.mode = mode;
        fix_.speed_mps = have_speed ? static_cast<float>(knots * kKnotToMps) : NAN;
        fix_.course_valid = have_course && active;
        fix_.course_deg = fix_.course_valid ? (course >= 360.0f ? 0.0f : course) : NAN;
        if (tod >= 0) fix_.time_of_day_ms = tod;
        if (ymd) fix_.date = ymd;
        if (tod >= 0 && ymd) {
            const int64_t days = days_from_civil(ymd / 10000, static_cast<unsigned>(ymd / 100 % 100),
                                                 static_cast<unsigned>(ymd % 100));
            fix_.utc_ms = days * 86400000LL + tod;
        }
        fix_.updated |= kRMC;
        ++stats_.by_type[1];
    } else if (memcmp(type, "GSA", 3) == 0) {
        if (nf < 18) goto bad;
        uint32_t ft = 0;
        if (!f[2].empty() && (!parse_uint(f[2], &ft) || ft < 1 || ft > 3)) goto bad;
        float pdop, hdop, vdop;
        const bool hp = parse_float_opt(f[15], &pdop, &malformed);
        const bool hh = parse_float_opt(f[16], &hdop, &malformed);
        const bool hv = parse_float_opt(f[17], &vdop, &malformed);
        if (malformed) goto bad;
        fix_.fix_type = static_cast<uint8_t>(ft);
        fix_.pdop = hp ? pdop : NAN;
        if (hh) fix_.hdop = hdop;
        fix_.vdop = hv ? vdop : NAN;
        fix_.updated |= kGSA;
        ++stats_.by_type[2];
    } else if (memcmp(type, "VTG", 3) == 0) {
        if (nf < 9) goto bad;
        if (!(f[2].empty() || f[2].is('T')) || !(f[6].empty() || f[6].is('N')) ||
            !(f[8].empty() || f[8].is('K'))) {
            goto bad;
        }
        char mode = 0;
        if (nf > 9 && !f[9].empty()) {
            if (f[9].n != 1 || !mode_char_ok(f[9].p[0])) goto bad;
            mode = f[9].p[0];
        }
        float course, knots, kmh;
        const bool have_course = parse_float_opt(f[1], &course, &malformed);
        const bool have_knots = parse_float_opt(f[5], &knots, &malformed);
        const bool have_kmh = parse_float_opt(f[7], &kmh, &malformed);
        if (malformed) goto bad;
        if (have_course && (course < 0.0f || course > 360.0f)) goto bad;
        const bool active = mode != 'N';
        fix_.speed_mps = have_knots ? static_cast<float>(knots * kKnotToMps)
                         : have_kmh ? static_cast<float>(kmh * kKmhToMps)
                                    : NAN;
        fix_.course_valid = have_course && active;
        fix_.course_deg = fix_.course_valid ? (course >= 360.0f ? 0.0f : course) : NAN;
        if (mode) fix_.mode = mode;
        fix_.updated |= kVTG;
        ++stats_.by_type[3];
    } else if (memcmp(type, "GSV", 3) == 0) {
        if (nf < 4) goto bad;
        uint32_t total, num, in_view;
        if (!parse_uint(f[1], &total) || !parse_uint(f[2], &num) || !parse_uint(f[3], &in_view)) goto bad;
        if (num < 1 || num > total || in_view > 255) goto bad;
        fix_.sats_in_view[static_cast<int>(talker)] = static_cast<uint8_t>(in_view);
        fix_.updated |= kGSV;
        ++stats_.by_type[4];
    } else {
        ++stats_.unknown;
        return false;
    }
    ++stats_.applied;
    return true;
bad:
    ++stats_.parse_errors;
    return false;
}

}  // namespace sonde_app::nmea

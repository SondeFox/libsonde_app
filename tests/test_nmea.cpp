// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: written from the public NMEA 0183 sentence layouts. The
// sentences are built here (checksums computed here), except the two
// commonly published GGA/RMC examples. Includes a fuzz of 10^6 inputs.
#include "sonde_app/nmea.h"

#include "test_harness.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace sonde_app::nmea;

namespace {

long g_fuzz = 1000000;

// "$" + body + "*" + checksum.
std::string sentence(const std::string& body) {
    uint8_t x = 0;
    for (char c : body) x ^= static_cast<uint8_t>(c);
    char tail[8];
    std::snprintf(tail, sizeof tail, "*%02X", x);
    return "$" + body + tail;
}

int feed(Parser& p, const std::string& s) {
    return p.feed(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

}  // namespace

SONDE_TEST(published_example_checksums) {
    // The textbook GGA/RMC examples and their published checksums.
    Parser p;
    SONDE_CHECK(feed(p, "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n") == 1);
    SONDE_CHECK(feed(p, "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A\r\n") == 1);
    const Fix& f = p.fix();
    SONDE_CHECK(f.valid);
    SONDE_CHECK_NEAR(f.lat_deg, 48.0 + 7.038 / 60.0, 1e-12);
    SONDE_CHECK_NEAR(f.lon_deg, 11.0 + 31.0 / 60.0, 1e-12);
    SONDE_CHECK_NEAR(f.alt_msl_m, 545.4, 1e-4);
    SONDE_CHECK_NEAR(f.geoid_sep_m, 46.9, 1e-4);
    SONDE_CHECK(f.sats_used == 8);
    SONDE_CHECK_NEAR(f.hdop, 0.9, 1e-6);
    SONDE_CHECK(f.fix_quality == 1);
    SONDE_CHECK_NEAR(f.speed_mps, 22.4 * 1852.0 / 3600.0, 1e-4);
    SONDE_CHECK(f.course_valid);
    SONDE_CHECK_NEAR(f.course_deg, 84.4, 1e-4);
    SONDE_CHECK(f.date == 19940323);
    SONDE_CHECK(f.time_of_day_ms == (12 * 3600 + 35 * 60 + 19) * 1000);
    // 1994-03-23 12:35:19 UTC
    SONDE_CHECK(f.utc_ms == 764426119000LL);
    SONDE_CHECK(p.stats().checksum_errors == 0);
    return true;
}

SONDE_TEST(gn_talker_unit_gps_epoch) {
    // A Unit GPS-style epoch with GN/GP/BD talkers, southern-western fix.
    Parser p;
    std::string in;
    in += sentence("GNRMC,061532.000,A,3351.6012,S,15112.3045,W,1.94,271.20,061026,,,A") + "\r\n";
    in += sentence("GNVTG,271.20,T,,M,1.94,N,3.59,K,A") + "\r\n";
    in += sentence("GNGGA,061532.000,3351.6012,S,15112.3045,W,1,11,0.95,42.3,M,22.1,M,,") + "\r\n";
    in += sentence("GNGSA,A,3,02,05,12,15,18,25,29,,,,,,1.62,0.95,1.31,1") + "\r\n";
    in += sentence("GPGSV,3,1,10,02,45,123,40,05,30,210,35,12,60,045,42,15,10,300,28,0") + "\r\n";
    in += sentence("BDGSV,1,1,04,01,40,100,30,03,20,200,25,06,70,050,38,09,15,330,20,0") + "\r\n";
    in += sentence("GLGSV,1,1,02,65,20,040,31,72,55,180,36,0") + "\r\n";
    in += sentence("GPTXT,01,01,01,ANTENNA OK") + "\r\n";
    SONDE_CHECK(feed(p, in) == 7);
    const Fix& f = p.fix();
    SONDE_CHECK(f.valid);
    SONDE_CHECK_NEAR(f.lat_deg, -(33.0 + 51.6012 / 60.0), 1e-12);
    SONDE_CHECK_NEAR(f.lon_deg, -(151.0 + 12.3045 / 60.0), 1e-12);
    SONDE_CHECK(f.fix_type == 3);
    SONDE_CHECK_NEAR(f.pdop, 1.62, 1e-5);
    SONDE_CHECK_NEAR(f.vdop, 1.31, 1e-5);
    SONDE_CHECK(f.sats_in_view[static_cast<int>(Talker::GP)] == 10);
    SONDE_CHECK(f.sats_in_view[static_cast<int>(Talker::BD)] == 4);
    SONDE_CHECK(f.sats_in_view[static_cast<int>(Talker::GL)] == 2);
    SONDE_CHECK(f.total_in_view() == 16);
    SONDE_CHECK(f.mode == 'A');
    SONDE_CHECK(f.time_of_day_ms == (6 * 3600 + 15 * 60 + 32) * 1000);
    SONDE_CHECK(f.date == 20261006);
    SONDE_CHECK(p.stats().unknown == 1);  // TXT
    SONDE_CHECK(p.stats().by_type[0] == 1 && p.stats().by_type[4] == 3);
    return true;
}

SONDE_TEST(no_fix_sentences) {
    Parser p;
    SONDE_CHECK(feed(p, sentence("GNRMC,,V,,,,,,,,,,N") + "\r\n") == 1);
    SONDE_CHECK(!p.fix().valid);
    SONDE_CHECK(std::isnan(p.fix().lat_deg));
    SONDE_CHECK(!p.fix().course_valid);
    SONDE_CHECK(feed(p, sentence("GNGGA,,,,,,0,00,99.99,,,,,,") + "\r\n") == 1);
    SONDE_CHECK(!p.fix().valid);
    SONDE_CHECK(p.fix().position_seq == 0);
    // A fix arrives, then is lost: coordinates are kept, validity drops.
    feed(p, sentence("GPGGA,010203,5130.0000,N,00007.5000,W,1,05,1.2,10.0,M,47.0,M,,") + "\r\n");
    SONDE_CHECK(p.fix().valid && p.fix().position_seq == 1);
    feed(p, sentence("GPGGA,010204,,,,,0,00,,,,,,,") + "\r\n");
    SONDE_CHECK(!p.fix().valid);
    SONDE_CHECK_NEAR(p.fix().lat_deg, 51.5, 1e-12);
    // Stationary RMC without a course: course invalid, speed present.
    feed(p, sentence("GPRMC,010205,A,5130.0000,N,00007.5000,W,0.02,,061026,,,A") + "\r\n");
    SONDE_CHECK(p.fix().valid);
    SONDE_CHECK(!p.fix().course_valid && std::isnan(p.fix().course_deg));
    SONDE_CHECK_NEAR(p.fix().speed_mps, 0.02 * 1852.0 / 3600.0, 1e-6);
    p.invalidate();
    SONDE_CHECK(!p.fix().valid);
    return true;
}

SONDE_TEST(checksum_and_framing_errors) {
    Parser p;
    std::string good = sentence("GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,");
    std::string bad = good;
    bad[10] = bad[10] == '1' ? '2' : '1';
    SONDE_CHECK(feed(p, bad + "\r\n") == 0);
    SONDE_CHECK(p.stats().checksum_errors == 1);
    SONDE_CHECK(feed(p, "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,\r\n") == 0);
    SONDE_CHECK(p.stats().missing_checksum == 1);
    SONDE_CHECK(feed(p, good.substr(0, good.size() - 1) + "\r\n") == 0);  // 1 hex digit
    SONDE_CHECK(feed(p, good + "Z\r\n") == 0);                               // junk after
    SONDE_CHECK(p.stats().checksum_errors == 3);
    // Lower-case hex is accepted.
    std::string lower = good;
    for (size_t i = lower.size() - 2; i < lower.size(); ++i) {
        if (lower[i] >= 'A' && lower[i] <= 'F') lower[i] = static_cast<char>(lower[i] - 'A' + 'a');
    }
    SONDE_CHECK(feed(p, lower + "\n") == 1);
    // Partial line interrupted by a new '$': the partial is dropped.
    SONDE_CHECK(feed(p, "$GPGGA,1235" + good + "\r\n") == 1);
    // Over-long line.
    SONDE_CHECK(feed(p, "$GP" + std::string(200, 'A') + "\r\n") == 0);
    SONDE_CHECK(p.stats().overflows == 1);
    // Binary garbage inside a line aborts it.
    std::string g = good;
    g[20] = '\x01';
    SONDE_CHECK(feed(p, g + "\r\n") == 0);
    return true;
}

SONDE_TEST(chunked_feed_any_split) {
    std::string s = sentence("GNRMC,061532.000,A,3351.6012,S,15112.3045,W,1.94,271.20,061026,,,A") +
                    "\r\n" + sentence("GNGGA,061532.000,3351.6012,S,15112.3045,W,1,11,0.95,42.3,M,22.1,M,,") +
                    "\r\n";
    for (size_t chunk = 1; chunk <= s.size(); ++chunk) {
        Parser p;
        int applied = 0;
        for (size_t i = 0; i < s.size(); i += chunk) {
            applied += p.feed(reinterpret_cast<const uint8_t*>(s.data() + i), std::min(chunk, s.size() - i));
        }
        SONDE_CHECK(applied == 2);
        SONDE_CHECK(p.fix().valid);
    }
    return true;
}

SONDE_TEST(malformed_fields_rejected) {
    Parser p;
    const char* bodies[] = {
        "GPGGA,123519,4867.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,",  // 67 minutes
        "GPGGA,123519,9107.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,",  // lat > 90
        "GPGGA,123519,4807.038,X,01131.000,E,1,08,0.9,545.4,M,46.9,M,,",  // hemisphere
        "GPGGA,123519,48O7.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,",  // letter O
        "GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,5.4.4,M,46.9,M,,",  // two dots
        "GPGGA,253519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,",  // hour 25
        "GPGGA,123519,,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,",          // quality 1, no lat
        "GPRMC,123519,X,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W",  // status X
        "GPRMC,123519,A,4807.038,N,01131.000,E,022.4,384.4,230394,003.1,W",  // course > 360
        "GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,321394,003.1,W",  // month 13
        "GPGSA,A,4,,,,,,,,,,,,,1.0,1.0,1.0",                                  // fix type 4
        "GPGSV,2,3,08",                                                       // msg 3 of 2
        "GPVTG,054.7,X,034.4,M,005.5,N,010.2,K",                              // unit letter
        "GPGGA,1",                                                            // too few fields
    };
    for (const char* b : bodies) {
        if (feed(p, sentence(b) + "\r\n") != 0) {
            std::fprintf(stderr, "  accepted: %s\n", b);
            return false;
        }
    }
    SONDE_CHECK(p.stats().parse_errors == sizeof bodies / sizeof bodies[0]);
    SONDE_CHECK(!p.fix().valid);
    SONDE_CHECK(p.fix().position_seq == 0);
    return true;
}

SONDE_TEST(vtg_and_old_style) {
    Parser p;
    SONDE_CHECK(feed(p, sentence("GPVTG,054.7,T,034.4,M,005.5,N,010.2,K") + "\r\n") == 1);
    SONDE_CHECK(p.fix().course_valid);
    SONDE_CHECK_NEAR(p.fix().course_deg, 54.7, 1e-4);
    SONDE_CHECK_NEAR(p.fix().speed_mps, 5.5 * 1852.0 / 3600.0, 1e-5);
    SONDE_CHECK(feed(p, sentence("GNVTG,,T,,M,,N,12.6,K,A") + "\r\n") == 1);
    SONDE_CHECK(!p.fix().course_valid);
    SONDE_CHECK_NEAR(p.fix().speed_mps, 3.5, 1e-5);
    SONDE_CHECK(feed(p, sentence("GNVTG,10.0,T,,M,0.0,N,0.0,K,N") + "\r\n") == 1);
    SONDE_CHECK(!p.fix().course_valid);  // mode N: not valid
    return true;
}

SONDE_TEST(days_from_civil_known_dates) {
    SONDE_CHECK(days_from_civil(1970, 1, 1) == 0);
    SONDE_CHECK(days_from_civil(2000, 3, 1) == 11017);
    SONDE_CHECK(days_from_civil(2026, 10, 6) == 20732);
    SONDE_CHECK(days_from_civil(1969, 12, 31) == -1);
    return true;
}

SONDE_TEST(fuzz_random_and_mutated) {
    std::mt19937_64 rng(7);
    const std::string seeds[] = {
        sentence("GNRMC,061532.000,A,3351.6012,S,15112.3045,W,1.94,271.20,061026,,,A"),
        sentence("GNGGA,061532.000,3351.6012,S,15112.3045,W,1,11,0.95,42.3,M,22.1,M,,"),
        sentence("GNGSA,A,3,02,05,12,15,18,25,29,,,,,,1.62,0.95,1.31,1"),
        sentence("GPGSV,3,1,10,02,45,123,40,05,30,210,35,12,60,045,42,15,10,300,28,0"),
        sentence("GNVTG,271.20,T,,M,1.94,N,3.59,K,A"),
    };
    Parser p;
    long applied = 0;
    std::vector<uint8_t> buf;
    for (long i = 0; i < g_fuzz; ++i) {
        buf.clear();
        switch (i % 4) {
            case 0: {  // random bytes
                const size_t n = rng() % 200;
                for (size_t k = 0; k < n; ++k) buf.push_back(static_cast<uint8_t>(rng()));
                break;
            }
            case 1: {  // random printable sentence with a correct checksum
                std::string body = (rng() & 1) ? "GNGGA" : (rng() & 1) ? "GPRMC" : (rng() & 1) ? "GNGSA"
                                                         : (rng() & 1) ? "GPGSV" : "GNVTG";
                const int fields = static_cast<int>(rng() % 22);
                for (int k = 0; k < fields; ++k) {
                    body += ',';
                    const int flen = static_cast<int>(rng() % 12);
                    static const char kAlpha[] = "0123456789.-+NSEWAVTMKN*$,";
                    for (int c = 0; c < flen; ++c) body += kAlpha[rng() % (sizeof kAlpha - 1)];
                }
                const std::string s = sentence(body) + "\r\n";
                buf.assign(s.begin(), s.end());
                break;
            }
            default: {  // mutated seed, re-checksummed half the time
                std::string s = seeds[rng() % 5];
                const int muts = 1 + static_cast<int>(rng() % 3);
                for (int m = 0; m < muts && s.size() > 4; ++m) {
                    const size_t at = 1 + rng() % (s.size() - 4);
                    switch (rng() % 3) {
                        case 0: s[at] = static_cast<char>(0x20 + rng() % 95); break;
                        case 1: s.erase(at, 1); break;
                        default: s.insert(at, 1, static_cast<char>(0x20 + rng() % 95)); break;
                    }
                }
                if (rng() & 1) {
                    const size_t star = s.rfind('*');
                    if (star != std::string::npos && star > 1) s = sentence(s.substr(1, star - 1));
                }
                s += (rng() & 1) ? "\r\n" : "\n";
                buf.assign(s.begin(), s.end());
                break;
            }
        }
        // Exact-size heap copy so ASan sees any over-read.
        std::vector<uint8_t> exact(buf);
        applied += p.feed(exact.data(), exact.size());
        const Fix& f = p.fix();
        if (f.valid) {
            if (!(f.lat_deg >= -90.0 && f.lat_deg <= 90.0 && f.lon_deg >= -180.0 && f.lon_deg <= 180.0)) {
                std::fprintf(stderr, "  out-of-range fix %f %f\n", f.lat_deg, f.lon_deg);
                return false;
            }
        }
        if (f.course_valid && !(f.course_deg >= 0.0f && f.course_deg < 360.0f)) return false;
    }
    const Stats& st = p.stats();
    std::printf("  %ld fuzz inputs: %ld applied, %u checksum errors, %u parse errors, %u overflows\n",
                g_fuzz, applied, st.checksum_errors, st.parse_errors, st.overflows);
    SONDE_CHECK(applied > 1000);
    return true;
}

int main(int argc, char** argv) {
    if (argc > 1) g_fuzz = std::strtol(argv[1], nullptr, 10);
    return sonde::test::runAll();
}

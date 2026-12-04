// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: replays format.tsv (fmt7 / iso_utc / http_date /
// gps_frame_seconds as the real Kotlin produced them), plus hand-written edge
// cases.
#include "sonde_app/sondehub.h"

#include "sondehub_vectors.h"
#include "test_harness.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

using namespace sonde_app::sondehub;

namespace {

std::string g_dir;

int g_rows = 0;

bool replay(const char* kind) {
    std::vector<std::string> lines;
    SONDE_CHECK(sondehub_vec::read_lines((g_dir + "/format.tsv").c_str(), &lines));
    int rows = 0, bad = 0;
    for (const std::string& line : lines) {
        const auto c = sondehub_vec::split_tabs(line);
        if (c.empty() || c[0] != kind) continue;
        SONDE_CHECK(c.size() == 3);
        char buf[kFmt7Max];
        std::string got;
        if (c[0] == "F") {
            fmt7(sondehub_vec::f64(c[1]), buf, sizeof buf);
            got = buf;
        } else if (c[0] == "I") {
            iso_utc(sondehub_vec::i64(c[1]), buf, sizeof buf);
            got = buf;
        } else if (c[0] == "H") {
            http_date(sondehub_vec::i64(c[1]), buf, sizeof buf);
            got = buf;
        } else if (c[0] == "S") {
            snprintf(buf, sizeof buf, "%lld", static_cast<long long>(gps_frame_seconds(sondehub_vec::i64(c[1]))));
            got = buf;
        }
        ++rows;
        if (got != c[2]) {
            if (++bad <= 10) fprintf(stderr, "  %s %s: got '%s' want '%s'\n", kind, c[1].c_str(), got.c_str(), c[2].c_str());
        }
    }
    printf("  %s rows: %d, mismatches: %d\n", kind, rows, bad);
    g_rows += rows;
    SONDE_CHECK(rows > 0);
    SONDE_CHECK(bad == 0);
    return true;
}

SONDE_TEST(fmt7_matches_kotlin_vectors) { return replay("F"); }
SONDE_TEST(iso_utc_matches_kotlin_vectors) { return replay("I"); }
SONDE_TEST(http_date_matches_kotlin_vectors) { return replay("H"); }
SONDE_TEST(gps_frame_seconds_matches_kotlin_vectors) { return replay("S"); }

SONDE_TEST(fmt7_hand_cases) {
    char b[kFmt7Max];
    struct Case { double v; const char* want; } cases[] = {
        {50.0, "50"}, {402.5, "402.5"}, {-0.0, "-0"}, {0.0, "0"}, {1e-8, "0"},
        {5e-8, "0.0000001"}, {0.12345675, "0.1234568"}, {-34.7207031, "-34.7207031"},
        {NAN, "0"}, {INFINITY, "0"}, {-INFINITY, "0"}, {0.99999995, "1"}, {1e21, "1000000000000000000000"},
    };
    for (const Case& k : cases) {
        fmt7(k.v, b, sizeof b);
        if (strcmp(b, k.want) != 0) {
            fprintf(stderr, "  fmt7(%.17g) = %s, want %s\n", k.v, b, k.want);
            return false;
        }
    }
    // Truncation is safe and terminated.
    char small[4];
    SONDE_CHECK(fmt7(123456.0, small, sizeof small) == 3);
    SONDE_CHECK(strcmp(small, "123") == 0);
    SONDE_CHECK(fmt7(1.0, small, 0) == 0);
    return true;
}

SONDE_TEST(iso_and_date_hand_cases) {
    char b[64];
    iso_utc(1751000000500LL, b, sizeof b);
    SONDE_CHECK(strcmp(b, "2025-06-27T04:53:20.500Z") == 0);
    iso_utc(1751000000000LL, b, sizeof b);
    SONDE_CHECK(strcmp(b, "2025-06-27T04:53:20Z") == 0);
    http_date(1791460800000LL, b, sizeof b);  // 2026-10-08T12:00:00Z
    SONDE_CHECK(strcmp(b, "Thu, 08 Oct 2026 12:00:00 GMT") == 0);
    // Pre-epoch values stay well formed (never uploaded, but must not crash).
    iso_utc(-1, b, sizeof b);
    SONDE_CHECK(strcmp(b, "1969-12-31T23:59:59.999Z") == 0);
    SONDE_CHECK(gps_frame_seconds(1785625004000LL) == 1469660204LL);  // archive anchor
    return true;
}

SONDE_TEST(json_string_escapes_controls_beyond_kotlin) {
    char b[64];
    BufferSink s(b, sizeof b);
    json_string(s, "a\"b\\c\x01\n");
    SONDE_CHECK(strcmp(b, "\"a\\\"b\\\\c\\u0001\\u000a\"") == 0);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    g_dir = argc > 1 ? argv[1] : ".";
    const int rc = sonde::test::runAll();
    printf("vector rows replayed: %d\n", g_rows);
    return rc;
}

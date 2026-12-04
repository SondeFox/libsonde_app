// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: replays drive.tsv (every ImprobabilityDriveTest scenario plus
// seeded random walks, run through the real Kotlin ImprobabilityDrive) decision
// for decision; plus the bounded-table eviction behaviour.
#include "sonde_app/improbability.h"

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

SONDE_TEST(drive_matches_kotlin_trace_for_trace) {
    std::vector<std::string> lines;
    SONDE_CHECK(sondehub_vec::read_lines((g_dir + "/drive.tsv").c_str(), &lines));
    // Larger than any vector scenario so eviction never fires during replay.
    static StaticImprobabilityDrive<64> drive;
    std::string scenario;
    int rows = 0, bad = 0, scenarios = 0, rejected = 0;
    for (const std::string& line : lines) {
        const auto c = sondehub_vec::split_tabs(line);
        if (c[0] == "N") {
            drive.reset();
            scenario = c[1];
            ++scenarios;
            continue;
        }
        Frame f;
        SONDE_CHECK(sondehub_vec::parse_frame(c, 1, &f));
        if (c[0] == "A") {
            drive.record_admitted(f, 0);
            continue;
        }
        const std::string want = c[1 + sondehub_vec::kFrameCols];
        const char* r = drive.reason_for(f, 0);
        const std::string got = r ? r : "-";
        if (c[0] == "X" && !r) drive.record_admitted(f, 0);
        ++rows;
        if (r) ++rejected;
        if (got != want) {
            if (++bad <= 10) fprintf(stderr, "  %s row %d rx=%s: got %s want %s\n", scenario.c_str(), rows,
                                     c[8].c_str(), got.c_str(), want.c_str());
        }
    }
    printf("  scenarios %d, decisions %d (rejected %d), mismatches %d, evictions %u\n", scenarios, rows,
           rejected, bad, drive.evictions());
    SONDE_CHECK(scenarios > 30 && rows > 1000 && rejected > 50);
    SONDE_CHECK(drive.evictions() == 0);
    SONDE_CHECK(bad == 0);
    return true;
}

Frame dfm(const char* serial, int64_t rx, double alt) {
    Frame f;
    f.type = SondeType::DFM17;
    set_text(f.serial, serial);
    f.rx_utc_ms = rx;
    f.lat_deg = 33.7668;
    f.lon_deg = -44.9148;
    f.alt_m = alt;
    f.speed_mps = 10;
    f.climb_mps = 5;
    f.temp_c = NAN;
    return f;
}

SONDE_TEST(full_table_evicts_least_recent_identity_as_first_sighting) {
    StaticImprobabilityDrive<2> d;
    d.record_admitted(dfm("A", 1000, 20000), 0);
    d.record_admitted(dfm("B", 1000, 20000), 0);
    SONDE_CHECK(d.reason_for(dfm("A", 2000, 10000), 0) == kReasonImplausibleAltitude);
    // A was touched more recently than B, so C evicts B.
    d.record_admitted(dfm("C", 3000, 500), 0);
    SONDE_CHECK(d.evictions() == 1 && d.size() == 2);
    SONDE_CHECK(d.reason_for(dfm("B", 4000, 100), 0) == nullptr);  // first sighting again
    SONDE_CHECK(d.reason_for(dfm("A", 4000, 9000), 0) == kReasonImplausibleAltitude);
    return true;
}

SONDE_TEST(unset_receive_time_uses_the_supplied_clock) {
    StaticImprobabilityDrive<4> d;
    d.record_admitted(dfm("A", 0, 20000), 1000000);
    // 1 s later by the fallback clock: a 5 km drop is impossible.
    SONDE_CHECK(d.reason_for(dfm("A", 0, 15000), 1001000) == kReasonImplausibleAltitude);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    g_dir = argc > 1 ? argv[1] : ".";
    return sonde::test::runAll();
}

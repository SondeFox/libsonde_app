// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: replays listener.tsv (every StationPositionUploaderTest scenario
// plus seeded random traces through the real Kotlin uploader) tick for tick
// (whether a PUT happens and with which position), and the
// uploadListenerPosition gate plus the document it sends.
#include "sonde_app/listener.h"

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

std::string hex64(double d) {
    uint64_t u;
    memcpy(&u, &d, sizeof u);
    char b[20];
    snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(u));
    return b;
}

SONDE_TEST(listener_matches_kotlin_tick_for_tick) {
    std::vector<std::string> lines;
    SONDE_CHECK(sondehub_vec::read_lines((g_dir + "/listener.tsv").c_str(), &lines));
    StationPositionUploader up;
    Station st;
    ReceiverFix fix;
    bool has_fix = false;
    Identity id;
    set_text(id.software_name, kSoftwareNamePhones);
    set_text(id.software_version, "0.0.0-test");
    std::string scenario;
    int scenarios = 0, ticks = 0, sends = 0, docs = 0, bad = 0;
    for (size_t i = 0; i < lines.size(); ++i) {
        const auto c = sondehub_vec::split_tabs(lines[i]);
        const std::string& op = c[0];
        if (op == "N") {
            up = StationPositionUploader();
            has_fix = false;
            scenario = c[1];
            ++scenarios;
        } else if (op == "C") {
            SONDE_CHECK(sondehub_vec::parse_station(c, 1, &st));
        } else if (op == "X") {
            has_fix = c[1] == "1";
            fix.lat_deg = sondehub_vec::f64(c[2]);
            fix.lon_deg = sondehub_vec::f64(c[3]);
            fix.alt_m = sondehub_vec::f64(c[4]);
            fix.observed_ms = sondehub_vec::i64(c[5]);
        } else if (op == "S") {
            SondeType t;
            SONDE_CHECK(type_from_name(c[2].c_str(), &t));
            up.on_sonde_seen(sondehub_vec::text(c[1]).c_str(), t);
        } else if (op == "K") {
            const int64_t now = sondehub_vec::i64(c[1]);
            StationPositionUploader::Send s;
            const bool go = up.tick(st, has_fix ? &fix : nullptr, now, &s);
            std::string got = "-";
            if (go) {
                got = hex64(s.lat) + "\t" + hex64(s.lon) + "\t" + hex64(s.alt) + "\t" + (s.mobile ? "1" : "0") +
                      "\t" + std::to_string(s.observed_ms);
                Outcome o;
                const std::string& sc = c[2];
                if (sc == "S") {
                    o = outcome_success(1);
                } else if (sc.rfind("T:", 0) == 0) {
                    o.kind = Outcome::Kind::Throttled;
                    o.code = 429;
                    o.retry_after_ms = sondehub_vec::i64(sc.substr(2));
                } else if (sc == "E") {
                    o = map_http_response(500, nullptr, "", 0, true, 1);
                } else if (sc == "W") {
                    o = map_http_response(202, nullptr, "", 0, true, 1);
                } else {
                    o = outcome_skipped();
                }
                up.on_result(o);
                ++sends;
            }
            std::string want = c[3];
            for (size_t k = 4; k < c.size(); ++k) want += "\t" + c[k];
            ++ticks;
            if (got != want) {
                if (++bad <= 10) fprintf(stderr, "  %s tick at %s: got %s want %s\n", scenario.c_str(), c[1].c_str(),
                                         got.c_str(), want.c_str());
            }
        } else if (op == "D") {
            Station s;
            SONDE_CHECK(sondehub_vec::parse_station(c, 1, &s));
            const size_t at = 1 + sondehub_vec::kStationCols;
            const int64_t now = sondehub_vec::i64(c[at]);
            const double lat = sondehub_vec::f64(c[at + 1]);
            const double lon = sondehub_vec::f64(c[at + 2]);
            const double alt = sondehub_vec::f64(c[at + 3]);
            const bool mobile = c[at + 4] == "1";
            const int64_t obs = sondehub_vec::i64(c[at + 5]);
            std::string got = "-";
            if (listener_upload_allowed(s, lat, lon, alt, obs, now)) {
                char buf[1024];
                BufferSink out(buf, sizeof buf);
                SONDE_CHECK(build_listener_entry(id, s, lat, lon, alt, mobile, out));
                got = buf;
            }
            const std::string want = c[at + 6] == "-" ? "-" : sondehub_vec::text(c[at + 6]);
            ++docs;
            if (got != want) {
                if (++bad <= 10) fprintf(stderr, "  listener doc: got %s want %s\n", got.c_str(), want.c_str());
            }
        }
    }
    printf("  scenarios %d, ticks %d, sends %d, gate rows %d, mismatches %d\n", scenarios, ticks, sends, docs, bad);
    SONDE_CHECK(scenarios >= 20 && ticks > 1000 && sends > 50 && docs > 100);
    SONDE_CHECK(bad == 0);
    return true;
}

SONDE_TEST(fixed_station_refresh_is_off_by_default_and_optional) {
    Station s = defaults_p4();
    set_text(s.callsign, "N0CALL");
    s.listener_enabled = true;
    s.listener_source = ListenerSource::Manual;
    s.manual_lat = 48.0;
    s.manual_lon = 7.0;
    s.manual_alt = 200;
    StationPositionUploader phones;
    StationPositionUploader::Config cfg;
    cfg.fixed_refresh_ms = 6LL * 3600 * 1000;
    StationPositionUploader refresh(cfg);
    StationPositionUploader::Send out;
    int64_t t = 1790000000000LL;
    SONDE_CHECK(phones.tick(s, nullptr, t, &out) && refresh.tick(s, nullptr, t, &out));
    phones.on_result(outcome_success(1));
    refresh.on_result(outcome_success(1));
    t += 6LL * 3600 * 1000;
    SONDE_CHECK(!phones.tick(s, nullptr, t, &out));
    SONDE_CHECK(refresh.tick(s, nullptr, t, &out));
    return true;
}

SONDE_TEST(seen_serial_set_is_bounded) {
    StationPositionUploader up;
    Station s = defaults_p4();
    set_text(s.callsign, "N0CALL");
    s.listener_enabled = true;
    s.listener_source = ListenerSource::Manual;
    s.manual_lat = 48.0;
    s.manual_lon = 7.0;
    StationPositionUploader::Send out;
    int64_t t = 1790000000000LL;
    SONDE_CHECK(up.tick(s, nullptr, t, &out));
    up.on_result(outcome_success(1));
    char serial[16];
    for (int i = 0; i < 200; ++i) {
        snprintf(serial, sizeof serial, "S%d", i);
        up.on_sonde_seen(serial, SondeType::RS41);
    }
    t += 30000;
    SONDE_CHECK(up.tick(s, nullptr, t, &out));  // new sondes trigger once
    up.on_result(outcome_success(1));
    up.on_sonde_seen("S199", SondeType::RS41);  // still remembered
    t += 30000;
    SONDE_CHECK(!up.tick(s, nullptr, t, &out));
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    g_dir = argc > 1 ? argv[1] : ".";
    return sonde::test::runAll();
}

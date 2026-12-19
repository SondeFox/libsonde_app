// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: replays payload.tsv (buildTelemetryEntry / buildListenerEntry
// from the real Kotlin) byte for byte, and gates.tsv (uploadSkipReason)
// decision for decision; plus the device identity rules (SondeFox-P4, release
// semver, callsign-before-upload). Optionally writes every C++ payload to a
// file (argv[1]).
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
FILE* g_dump = nullptr;  // JSONL of every C++ telemetry entry (for the checker)

SONDE_TEST(telemetry_entries_match_kotlin_byte_for_byte) {
    std::vector<std::string> lines;
    SONDE_CHECK(sondehub_vec::read_lines((g_dir + "/payload.tsv").c_str(), &lines));
    Identity id;
    int rows = 0, bad = 0, listener_rows = 0;
    static char buf[16384];
    for (const std::string& line : lines) {
        const auto c = sondehub_vec::split_tabs(line);
        if (c[0] == "V") {
            set_text(id.software_name, c[1].c_str());
            set_text(id.software_version, c[2].c_str());
            continue;
        }
        if (c[0] == "P") {
            Station s;
            Frame f;
            SONDE_CHECK(sondehub_vec::parse_station(c, 1, &s));
            const size_t rx_at = 1 + sondehub_vec::kStationCols;
            const bool has_rx = c[rx_at] == "1";
            const double rx[3] = {sondehub_vec::f64(c[rx_at + 1]), sondehub_vec::f64(c[rx_at + 2]),
                                  sondehub_vec::f64(c[rx_at + 3])};
            const int64_t now = sondehub_vec::i64(c[rx_at + 4]);
            SONDE_CHECK(sondehub_vec::parse_frame(c, rx_at + 5, &f));
            const std::string want = sondehub_vec::text(c[rx_at + 5 + sondehub_vec::kFrameCols]);
            BufferSink out(buf, sizeof buf);
            SONDE_CHECK(build_telemetry_entry(id, s, f, has_rx ? rx : nullptr, now, out));
            SONDE_CHECK(!out.overflow());
            ++rows;
            if (want != out.c_str()) {
                if (++bad <= 8) {
                    fprintf(stderr, "  row %d (%s %s)\n   got  %s\n   want %s\n", rows, c[rx_at + 5].c_str(),
                            c[rx_at + 6].c_str(), out.c_str(), want.c_str());
                }
            }
            if (g_dump) fprintf(g_dump, "%s\n", out.c_str());
            continue;
        }
        if (c[0] == "L") {
            Station s;
            SONDE_CHECK(sondehub_vec::parse_station(c, 1, &s));
            const size_t at = 1 + sondehub_vec::kStationCols;
            const double lat = sondehub_vec::f64(c[at]);
            const double lon = sondehub_vec::f64(c[at + 1]);
            const double alt = sondehub_vec::f64(c[at + 2]);
            const bool mobile = c[at + 3] == "1";
            const std::string want = sondehub_vec::text(c[at + 4]);
            BufferSink out(buf, sizeof buf);
            SONDE_CHECK(build_listener_entry(id, s, lat, lon, alt, mobile, out));
            ++listener_rows;
            if (want != out.c_str()) {
                if (++bad <= 8) fprintf(stderr, "  listener\n   got  %s\n   want %s\n", out.c_str(), want.c_str());
            }
        }
    }
    printf("  telemetry rows %d, listener rows %d, mismatches %d\n", rows, listener_rows, bad);
    SONDE_CHECK(rows > 500 && listener_rows > 50);
    SONDE_CHECK(bad == 0);
    return true;
}

// amateur.tsv: Horus Binary and openSTRATOkit RTTY frames built from real
// packets by the real Kotlin lane mapping, then edited one or more fields at
// a time. Three questions per frame, each answered by the real Kotlin: the
// payload callsign SondeHub may receive, the entry, and the gate.
SONDE_TEST(amateur_entries_and_gates_match_kotlin) {
    std::vector<std::string> lines;
    SONDE_CHECK(sondehub_vec::read_lines((g_dir + "/amateur.tsv").c_str(), &lines));
    Identity id;
    int callsigns = 0, named = 0, entries = 0, gates = 0, admitted = 0, bad = 0;
    static char buf[16384];
    for (const std::string& line : lines) {
        const auto c = sondehub_vec::split_tabs(line);
        if (c[0] == "V") {
            set_text(id.software_name, c[1].c_str());
            set_text(id.software_version, c[2].c_str());
        } else if (c[0] == "A") {
            Frame f;
            SONDE_CHECK(sondehub_vec::parse_frame_x(c, 1, &f));
            char callsign[kSerialMax];
            const bool has = amateur_payload_callsign(f, callsign, sizeof callsign);
            const bool want_has = c[1 + sondehub_vec::kFrameXCols] == "1";
            const std::string want = sondehub_vec::text(c[2 + sondehub_vec::kFrameXCols]);
            ++callsigns;
            if (has) ++named;
            if (has != want_has || (has && want != callsign)) {
                if (++bad <= 8) fprintf(stderr, "  callsign %s/%s: got %d '%s' want %d '%s'\n", c[1].c_str(),
                                        c[2].c_str(), has, callsign, want_has, want.c_str());
            }
        } else if (c[0] == "P") {
            Station s;
            Frame f;
            SONDE_CHECK(sondehub_vec::parse_station(c, 1, &s));
            const size_t rx_at = 1 + sondehub_vec::kStationCols;
            const bool has_rx = c[rx_at] == "1";
            const double rx[3] = {sondehub_vec::f64(c[rx_at + 1]), sondehub_vec::f64(c[rx_at + 2]),
                                  sondehub_vec::f64(c[rx_at + 3])};
            const int64_t now = sondehub_vec::i64(c[rx_at + 4]);
            SONDE_CHECK(sondehub_vec::parse_frame_x(c, rx_at + 5, &f));
            const std::string want = sondehub_vec::text(c[rx_at + 5 + sondehub_vec::kFrameXCols]);
            BufferSink out(buf, sizeof buf);
            SONDE_CHECK(build_telemetry_entry(id, s, f, has_rx ? rx : nullptr, now, out));
            SONDE_CHECK(!out.overflow());
            ++entries;
            if (want != out.c_str()) {
                if (++bad <= 8) fprintf(stderr, "  entry %d (%s %s)\n   got  %s\n   want %s\n", entries,
                                        c[rx_at + 5].c_str(), c[rx_at + 6].c_str(), out.c_str(), want.c_str());
            }
            if (g_dump) fprintf(g_dump, "%s\n", out.c_str());
        } else if (c[0] == "G") {
            Station s;
            Frame f;
            SONDE_CHECK(sondehub_vec::parse_station(c, 1, &s));
            const size_t at = 1 + sondehub_vec::kStationCols;
            const int64_t now = sondehub_vec::i64(c[at]);
            SONDE_CHECK(sondehub_vec::parse_frame_x(c, at + 1, &f));
            const std::string want = c[at + 1 + sondehub_vec::kFrameXCols];
            const char* r = skip_reason(s, f, now);
            const std::string got = r ? r : "-";
            ++gates;
            if (!r) ++admitted;
            if (got != want) {
                if (++bad <= 8) fprintf(stderr, "  gate %d %s/%s: got %s want %s\n", gates, c[at + 1].c_str(),
                                        c[at + 2].c_str(), got.c_str(), want.c_str());
            }
        }
    }
    printf("  callsigns %d (%d named), entries %d, gate decisions %d (%d admitted), mismatches %d\n", callsigns,
           named, entries, gates, admitted, bad);
    SONDE_CHECK(entries > 4000 && named > 1000 && admitted > 1000);
    SONDE_CHECK(bad == 0);
    return true;
}

// What a device does with libsonde's telemetry: set_amateur_fields().
SONDE_TEST(amateur_fields_from_libsonde_telemetry) {
    Frame f;
    f.type = SondeType::HORUS_V1;
    set_text(f.serial, "9A4AM-4FSK");
    SONDE_CHECK(set_amateur_fields(&f, "9A4AM-4FSK", 58, 100, "3A1900123A1C11E635422A1C864169000005169D580D"));
    char callsign[kSerialMax];
    SONDE_CHECK(f.has_payload_id && f.payload_id == 58 && f.has_payload_callsign && f.baud_rate == 100);
    SONDE_CHECK(f.source_len == 22 && amateur_payload_callsign(f, callsign, sizeof callsign));
    SONDE_CHECK(strcmp(callsign, "9A4AM-4FSK") == 0);
    // An unassigned ID: the placeholder serial stays, nothing is uploadable.
    Frame u;
    u.type = SondeType::HORUS_V2;
    set_text(u.serial, "HORUSV2-777");
    SONDE_CHECK(set_amateur_fields(&u, "", 777, 100, "00"));
    SONDE_CHECK(u.has_payload_id && !u.has_payload_callsign && strcmp(u.serial, "HORUSV2-777") == 0);
    SONDE_CHECK(!amateur_payload_callsign(u, callsign, sizeof callsign));
    // libsonde's serial field holds 15 characters: the full callsign wins.
    Frame l;
    l.type = SondeType::HORUS_V1;
    set_text(l.serial, "LONG-CALLSIGN/E");
    SONDE_CHECK(set_amateur_fields(&l, "LONG-CALLSIGN/EXAMPLE", 61, 100, "00"));
    SONDE_CHECK(strcmp(l.serial, "LONG-CALLSIGN/EXAMPLE") == 0);
    // One that does not fit a Frame at all stays local.
    Frame x;
    x.type = SondeType::HORUS_V1;
    set_text(x.serial, "LONG-CALLSIGN/E");
    SONDE_CHECK(!set_amateur_fields(&x, "LONG-CALLSIGN/EXAMPLE_0001", 61, 100, "00"));
    SONDE_CHECK(!x.has_payload_callsign && !amateur_payload_callsign(x, callsign, sizeof callsign));
    // RTTY: the identity is the serial; no Horus-named field is set.
    Frame r;
    r.type = SondeType::OPENSTRATOKIT;
    set_text(r.serial, "TEST1");
    const char sentence[] = "$$$$TEST1,42,12:34:56,50.123456,14.654321,1234,4.10,-12.5,55,9*AD00";
    char hex[2 * sizeof sentence];
    for (size_t i = 0; i + 1 < sizeof sentence; ++i) snprintf(hex + 2 * i, 3, "%02x", sentence[i]);
    SONDE_CHECK(set_amateur_fields(&r, "TEST1", -1, 300, hex));
    SONDE_CHECK(!r.has_payload_id && !r.has_payload_callsign && r.baud_rate == 0);
    SONDE_CHECK(r.source_len == sizeof sentence - 1);
    // Not Amateur, bad hex, odd length, too long: no source.
    Frame n;
    n.type = SondeType::RS41;
    SONDE_CHECK(!set_amateur_fields(&n, "X", 1, 100, "00"));
    SONDE_CHECK(!set_amateur_source_hex(&f, "0g") && f.source_len == 0);
    SONDE_CHECK(!set_amateur_source_hex(&f, "000") && !set_amateur_source_hex(&f, nullptr) &&
                !set_amateur_source_hex(&f, ""));
    std::string big(2 * kAmateurSourceMax + 2, 'A');
    SONDE_CHECK(!set_amateur_source_hex(&f, big.c_str()));
    big.resize(2 * kAmateurSourceMax);
    SONDE_CHECK(set_amateur_source_hex(&f, big.c_str()) && f.source_len == kAmateurSourceMax);
    SONDE_CHECK(strcmp(amateur_modulation(SondeType::HORUS_V3), "Horus Binary") == 0 &&
                strcmp(amateur_modulation(SondeType::OPENSTRATOKIT), "RTTY") == 0 &&
                amateur_modulation(SondeType::RS41) == nullptr);
    return true;
}

SONDE_TEST(skip_reasons_match_kotlin_decision_for_decision) {
    std::vector<std::string> lines;
    SONDE_CHECK(sondehub_vec::read_lines((g_dir + "/gates.tsv").c_str(), &lines));
    int rows = 0, bad = 0, admitted = 0;
    for (const std::string& line : lines) {
        const auto c = sondehub_vec::split_tabs(line);
        if (c[0] != "G") continue;
        Station s;
        Frame f;
        SONDE_CHECK(sondehub_vec::parse_station(c, 1, &s));
        const size_t at = 1 + sondehub_vec::kStationCols;
        const int64_t now = sondehub_vec::i64(c[at]);
        SONDE_CHECK(sondehub_vec::parse_frame(c, at + 1, &f));
        const std::string want = c[at + 1 + sondehub_vec::kFrameCols];
        const char* r = skip_reason(s, f, now);
        const std::string got = r ? r : "-";
        ++rows;
        if (!r) ++admitted;
        if (got != want) {
            if (++bad <= 10) fprintf(stderr, "  row %d %s/%s: got %s want %s\n", rows, c[at + 1].c_str(),
                                     c[at + 2].c_str(), got.c_str(), want.c_str());
        }
    }
    printf("  gate rows %d (admitted %d), mismatches %d\n", rows, admitted, bad);
    SONDE_CHECK(rows > 1000 && admitted > 20);
    SONDE_CHECK(bad == 0);
    return true;
}

SONDE_TEST(device_identity_is_sondefox_p4_with_release_semver) {
    Identity id;
    SONDE_CHECK(make_identity_p4("0.1.0", &id));
    SONDE_CHECK(strcmp(id.software_name, "SondeFox-P4") == 0);
    SONDE_CHECK(strcmp(id.software_version, "0.1.0") == 0);
    SONDE_CHECK(!make_identity_p4("0.1.0-test", &id));
    SONDE_CHECK(id.software_version[0] == '\0');
    SONDE_CHECK(!make_identity_p4("", &id));
    SONDE_CHECK(!make_identity_p4("01.2.3", &id));
    SONDE_CHECK(semver_valid("10.20.30"));
    // Only a build of exactly a tdp4-vX.Y.Z tag is a release: PROJECT_VER
    // "tdp4-vX.Y.Z", or "tdp4-tdp4-vX.Y.Z".
    char v[16];
    SONDE_CHECK(semver_from_describe("tdp4-v0.1.0", v, sizeof v) && strcmp(v, "0.1.0") == 0);
    SONDE_CHECK(semver_from_describe("tdp4-tdp4-v0.1.0", v, sizeof v) && strcmp(v, "0.1.0") == 0);
    SONDE_CHECK(semver_from_describe("tdp4-tdp4-v1.12.0", v, sizeof v) && strcmp(v, "1.12.0") == 0);
    SONDE_CHECK(semver_from_describe("tdp4-v10.20.30", v, sizeof v) && strcmp(v, "10.20.30") == 0);
    const char* const not_release[] = {
        "tdp4-v0.1.0-3-gabc1234",       // commits after the tag
        "tdp4-tdp4-v0.1.0-3-gabc1234",  // the same, doubled prefix
        "tdp4-v0.1.0-dirty",            // the tag with local changes
        "tdp4-tdp4-v0.1.0-dirty",
        "tdp4-v0.1.0-3-gabc1234-dirty",
        "tdp4-v0.1.0-rc1",              // any other suffix
        "tdp4-v0.1.0.1",
        "tdp4-v0.1.0 ",
        "tdp4-v0.1",
        "tdp4-v01.2.3",                 // semver: no leading zeros
        "tdp4-tdp4-tdp4-v0.1.0",        // one extra prefix at most
        "tdp4-0.1.0",
        "v0.1.0",
        "0.1.0",
        "tab5-v0.1.0",
        "tab5-tab5-v0.1.0",
        "xtdp4-v0.1.0",
        "tdp4-dd6e026b",                // untagged
        "tdp4-dd6e026b-dirty",
        "tdp4-abc",
        "tdp4-",
        "1.2.3.4",
        "",
    };
    for (const char* d : not_release) {
        strcpy(v, "x");
        if (semver_from_describe(d, v, sizeof v) || v[0] != '\0') {
            fprintf(stderr, "  '%s' must not be a release (got '%s')\n", d, v);
            SONDE_CHECK(false);
        }
    }
    SONDE_CHECK(!semver_from_describe(nullptr, v, sizeof v));
    // The output must fit: "10.20.30" needs 9 bytes.
    SONDE_CHECK(!semver_from_describe("tdp4-v10.20.30", v, 8) && v[0] == '\0');
    SONDE_CHECK(semver_from_describe("tdp4-v10.20.30", v, 9) && strcmp(v, "10.20.30") == 0);
    // A real entry carries the device identity.
    SONDE_CHECK(make_identity_p4("0.1.0", &id));
    Station s = defaults_p4();
    set_text(s.callsign, "N0CALL-P4");
    SONDE_CHECK(set_upload_enabled(&s, true));
    Frame f;
    f.type = SondeType::RS41;
    set_text(f.serial, "S1234567");
    f.crc_ok = f.serial_confirmed = f.position_epoch_complete = true;
    f.sonde_utc_ms = 1784123138000LL + 18000;
    f.rx_utc_ms = 1784123138500LL;
    f.lat_deg = 48.0;
    f.lon_deg = 7.0;
    f.alt_m = 1000;
    f.temp_c = f.humidity_pct = f.pressure_hpa = f.battery_v = NAN;
    f.snr_db = NAN;
    f.sats = 9;
    f.frame_counter = 77;
    char buf[2048];
    BufferSink out(buf, sizeof buf);
    SONDE_CHECK(build_telemetry_entry(id, s, f, nullptr, f.rx_utc_ms, out));
    const char* head = "{\"software_name\":\"SondeFox-P4\",\"software_version\":\"0.1.0\",";
    SONDE_CHECK(strncmp(buf, head, strlen(head)) == 0);
    SONDE_CHECK(strstr(buf, "\"uploader_radio\":\"RTL-SDR Blog V3\"") != nullptr);
    SONDE_CHECK(strstr(buf, "\"uploader_antenna\":\"403 MHz whip\"") != nullptr);
    SONDE_CHECK(strstr(buf, "\"sats\":9") != nullptr);
    SONDE_CHECK(strstr(buf, "\"dev\"") == nullptr);
    return true;
}

SONDE_TEST(upload_cannot_be_enabled_without_a_callsign) {
    Station s = defaults_p4();
    SONDE_CHECK(!s.upload_enabled && !s.listener_enabled && !s.chase_enabled);  // off by default
    SONDE_CHECK(!set_upload_enabled(&s, true));
    SONDE_CHECK(!s.upload_enabled);
    set_text(s.callsign, "   ");
    SONDE_CHECK(!set_upload_enabled(&s, true));
    set_text(s.callsign, "N0CALL\x7f");
    SONDE_CHECK(!callsign_valid(s.callsign));
    set_text(s.callsign, "N0CALL");
    SONDE_CHECK(set_upload_enabled(&s, true) && s.upload_enabled);
    s.listener_enabled = true;
    set_text(s.callsign, "");
    SONDE_CHECK(enforce_callsign_rule(&s));
    SONDE_CHECK(!s.upload_enabled && !s.listener_enabled);
    SONDE_CHECK(set_upload_enabled(&s, false));
    // And the gate itself skips a blank callsign regardless.
    Frame f;
    f.type = SondeType::RS41;
    set_text(f.serial, "S1");
    f.crc_ok = f.serial_confirmed = f.position_epoch_complete = true;
    f.lat_deg = 1;
    f.lon_deg = 1;
    f.rx_utc_ms = 1000000;
    f.sonde_utc_ms = 1000000;
    s.upload_enabled = true;
    SONDE_CHECK(strcmp(skip_reason(s, f, 1000000), kReasonBlankCallsign) == 0);
    return true;
}

SONDE_TEST(bare_horus_frame_and_overflow_are_handled_cleanly) {
    Identity id;
    make_identity_p4("0.1.0", &id);
    Station s = defaults_p4();
    Frame f;
    f.type = SondeType::HORUS_V2;
    char buf[64];
    BufferSink out(buf, sizeof buf);
    // A Horus frame with no identity of its own (as every Frame was before
    // the Amateur fields existed): never admitted, and its diagnostic entry
    // has the Amateur shape without a payload_callsign.
    f.crc_ok = f.serial_confirmed = true;
    set_text(f.serial, "HORUS-1");
    SONDE_CHECK(telemetry_upload_issue(f, 1000) == Issue::InvalidNetworkSerial);
    char big[512];
    BufferSink whole(big, sizeof big);
    SONDE_CHECK(build_telemetry_entry(id, s, f, nullptr, 1000, whole) && !whole.overflow());
    SONDE_CHECK(strstr(big, "\"modulation\":\"Horus Binary\"") != nullptr);
    SONDE_CHECK(strstr(big, "payload_callsign") == nullptr && strstr(big, "serial") == nullptr);
    SONDE_CHECK(telemetry_endpoint(f.type) == Endpoint::Amateur);
    f = Frame{};
    f.type = SondeType::RS41;
    SONDE_CHECK(telemetry_endpoint(f.type) == Endpoint::Sondes);
    SONDE_CHECK(build_telemetry_entry(id, s, f, nullptr, 0, out));
    SONDE_CHECK(out.overflow());
    SONDE_CHECK(strlen(buf) == sizeof buf - 1);
    SONDE_CHECK(type_from_libsonde(14) == SondeType::DFM && type_from_libsonde(5) == SondeType::DFM17);
    SONDE_CHECK(type_from_libsonde(99) == SondeType::Unknown);
    SONDE_CHECK(type_from_libsonde(18) == SondeType::HORUS_V1 &&
                type_from_libsonde(20) == SondeType::HORUS_V3 &&
                type_from_libsonde(21) == SondeType::OPENSTRATOKIT);
    SONDE_CHECK(type_from_libsonde(15) == SondeType::IMET &&
                type_from_libsonde(16) == SondeType::IMET1 &&
                type_from_libsonde(17) == SondeType::C50);
    SONDE_CHECK(type_from_libsonde(8) == SondeType::IMET4);
    SONDE_CHECK(type_from_libsonde(22) == SondeType::Unknown);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    g_dir = argc > 1 ? argv[1] : ".";
    if (argc > 2) g_dump = fopen(argv[2], "wb");
    const int rc = sonde::test::runAll();
    if (g_dump) fclose(g_dump);
    return rc;
}

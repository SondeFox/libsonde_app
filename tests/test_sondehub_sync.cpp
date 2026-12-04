// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: replays sync.tsv (every SondeHubSyncTest upload scenario plus
// seeded long scenarios, run through the real Kotlin SondeHubSync /
// SondeHubClient against a scripted mock) decision for decision and request
// for request (path, Date, Content-Encoding, User-Agent, the gunzipped JSON
// array, status afterwards), with the C++ bundle streamed through GzipWriter.
// Then the device-only behaviour: the SondeHub API retry policy, queue limits,
// synthetic-frame refusal and the send-time re-check.
#include "sonde_app/gzip.h"
#include "sonde_app/sondehub_queue.h"

#include "sondehub_vectors.h"
#include "test_harness.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <memory>
#include <string>
#include <vector>

using namespace sonde_app::sondehub;

namespace {

std::string g_dir;

using Sync = StaticUploadSync<1024, 64, 64>;

struct VecSink final : public Sink {
    std::string data;
    void write(const char* d, size_t n) override { data.append(d, n); }
};

// Minimal inflater for stored-block gzip members (what StoredDeflater emits).
bool gunzip_stored(const std::string& gz, std::string* out) {
    if (gz.size() < 18 || static_cast<uint8_t>(gz[0]) != 0x1f || static_cast<uint8_t>(gz[1]) != 0x8b) return false;
    size_t p = 10;
    for (;;) {
        if (p + 5 > gz.size()) return false;
        const uint8_t hdr = static_cast<uint8_t>(gz[p]);
        const size_t len = static_cast<uint8_t>(gz[p + 1]) | (static_cast<uint8_t>(gz[p + 2]) << 8);
        const size_t nlen = static_cast<uint8_t>(gz[p + 3]) | (static_cast<uint8_t>(gz[p + 4]) << 8);
        if ((hdr & 6) != 0 || (len ^ 0xFFFF) != nlen) return false;
        p += 5;
        if (p + len > gz.size()) return false;
        out->append(gz, p, len);
        p += len;
        if (hdr & 1) break;
    }
    return p + 8 == gz.size();
}

uint32_t parse_policy(const std::string& v) {
    if (v == "*") return 0xFFFFFFFFu;
    if (v == "none") return 0;
    uint32_t mask = 0;
    size_t a = 0;
    while (a <= v.size()) {
        const size_t b = v.find(',', a);
        const std::string name = v.substr(a, b == std::string::npos ? std::string::npos : b - a);
        SondeType t;
        if (type_from_name(name.c_str(), &t)) mask |= type_bit(t);
        if (b == std::string::npos) break;
        a = b + 1;
    }
    return mask;
}

struct ReplayCounts {
    int scenarios = 0, decisions = 0, requests = 0, flushes = 0, bad = 0;
    int by_endpoint[kEndpointCount] = {0, 0};
    int two_request_flushes = 0;
};

// Replays a sync vector file against a PhoneParity queue. `extended`:
// sync_amateur.tsv (FRAMEX rows, an Amateur policy on the N line, up to two
// requests per flush).
bool replay_sync(const char* file, bool extended, ReplayCounts* counts) {
    std::vector<std::string> lines;
    SONDE_CHECK(sondehub_vec::read_lines((g_dir + "/" + file).c_str(), &lines));
    Identity id;
    set_text(id.software_name, kSoftwareNamePhones);
    set_text(id.software_version, "0.0.0-test");
    char ua[160];
    user_agent(id, "radiosonde chase; github.com/SondeFox/SondeFox", ua, sizeof ua);
    const size_t frame_cols = extended ? sondehub_vec::kFrameXCols : sondehub_vec::kFrameCols;

    std::unique_ptr<Sync> sync;
    Station station;
    ReceiverFix fix;
    bool has_fix = false;
    std::string scenario;
    ReplayCounts& n = *counts;
    auto fail = [&](size_t i, const std::string& what) {
        if (++n.bad <= 12) fprintf(stderr, "  %s line %zu: %s\n", scenario.c_str(), i + 1, what.c_str());
    };
    for (size_t i = 0; i < lines.size(); ++i) {
        const auto c = sondehub_vec::split_tabs(lines[i]);
        const std::string& op = c[0];
        if (op == "N") {
            scenario = c[1];
            ++n.scenarios;
            QueueConfig cfg;
            cfg.retry = RetryPolicy::PhoneParity;
            cfg.transmittable = parse_policy(c[2]);
            // The phones' default Amateur policy is every Amateur type.
            cfg.transmittable_amateur = extended ? parse_policy(c[3]) : 0xFFFFFFFFu;
            sync.reset(new Sync(cfg));
            has_fix = false;
        } else if (op == "C") {
            SONDE_CHECK(sondehub_vec::parse_station(c, 1, &station));
        } else if (op == "U") {
            has_fix = c[1] == "1";
            fix.lat_deg = sondehub_vec::f64(c[2]);
            fix.lon_deg = sondehub_vec::f64(c[3]);
            fix.alt_m = sondehub_vec::f64(c[4]);
            fix.observed_ms = sondehub_vec::i64(c[5]);
        } else if (op == "T") {
            Frame f;
            SONDE_CHECK(extended ? sondehub_vec::parse_frame_x(c, 2, &f) : sondehub_vec::parse_frame(c, 2, &f));
            const int64_t now = sondehub_vec::i64(c[1]);
            const Decision d = sync->on_telemetry(station, f, now);
            const std::string got = d.reason ? d.reason : "-";
            const std::string& want = c[2 + frame_cols];
            ++n.decisions;
            if (got != want) fail(i, "decision " + got + " want " + want);
        } else if (op == "F") {
            const int64_t now = sondehub_vec::i64(c[1]);
            ++n.flushes;
            sync->begin_flush(now);
            int sent = 0;
            // One request per destination in flight.
            for (int guard = 0; sync->inflight_count() > 0 && guard < 4; ++guard) {
                const Endpoint endpoint = sync->inflight_endpoint();
                VecSink gz;
                StaticStoredDeflater<1000> deflater;  // small blocks: exercise block splitting
                GzipWriter writer(deflater, gz);
                SONDE_CHECK(writer.begin());
                const size_t entries = sync->write_batch(id, station, has_fix ? &fix : nullptr, now, writer);
                SONDE_CHECK(writer.finish());
                if (entries == 0) {
                    sync->complete(outcome_skipped(), now);
                    continue;
                }
                if (i + 2 >= lines.size()) {
                    fail(i, "C++ sent a request the Kotlin did not");
                    return false;
                }
                const auto q = sondehub_vec::split_tabs(lines[i + 1]);
                const auto a = sondehub_vec::split_tabs(lines[i + 2]);
                if (q[0] != "Q" || a[0] != "A") {
                    fail(i, std::string("C++ sent a request the Kotlin did not: ") + telemetry_path(endpoint));
                    sync->complete(outcome_skipped(), now);
                    continue;
                }
                i += 2;
                ++n.requests;
                ++n.by_endpoint[static_cast<int>(endpoint)];
                ++sent;
                std::string json;
                if (!gunzip_stored(gz.data, &json)) fail(i, "gzip member does not inflate");
                char date[kHttpDateMax];
                http_date(now, date, sizeof date);
                if (q[1] != telemetry_path(endpoint)) fail(i, "path " + q[1] + " but C++ addressed " + telemetry_path(endpoint));
                if (q[2] != date) fail(i, std::string("date ") + date + " want " + q[2]);
                if (q[3] != "gzip") fail(i, "encoding " + q[3]);
                if (sondehub_vec::text(q[4]) != ua) fail(i, "user agent " + q[4]);
                if (json != sondehub_vec::text(q[5])) {
                    fail(i, "body\n   got  " + json.substr(0, 600) + "\n   want " +
                                sondehub_vec::text(q[5]).substr(0, 600));
                }
                Outcome o;
                if (a[2] == "drop") {
                    o = map_transport_error("MockSondeHubServer: connection dropped at start");
                } else {
                    const std::string body = sondehub_vec::text(a[4]);
                    const std::string ra = sondehub_vec::text(a[3]);
                    o = map_http_response(static_cast<int>(sondehub_vec::i64(a[1])),
                                          a[3] == "-" ? nullptr : ra.c_str(), body.data(), body.size(),
                                          true, static_cast<int64_t>(entries));
                }
                sync->complete(o, now);
            }
            if (sync->inflight_count() != 0) fail(i, "frames left in flight after the flush");
            if (sent == 2) ++n.two_request_flushes;
            if (i + 1 < lines.size() && sondehub_vec::split_tabs(lines[i + 1])[0] == "Q") {
                fail(i, "Kotlin sent a request the C++ did not");
                while (i + 1 < lines.size() && sondehub_vec::split_tabs(lines[i + 1])[0] != "Z") ++i;
            }
            if (i + 1 >= lines.size()) return false;
            const auto z = sondehub_vec::split_tabs(lines[++i]);
            SONDE_CHECK(z[0] == "Z");
            const UploadStatus& st = sync->status();
            const std::string err = st.has_error ? st.last_error : "-";
            const std::string want_err = z[4] == "-" ? "-" : sondehub_vec::text(z[4]);
            if (std::to_string(st.telemetry_uploaded) != z[1] || std::to_string(st.last_success_ms) != z[2] ||
                (st.throttled ? "1" : "0") != z[3] || err != want_err) {
                fail(i, "status uploaded=" + std::to_string(st.telemetry_uploaded) + " success=" +
                            std::to_string(st.last_success_ms) + " throttled=" + (st.throttled ? "1" : "0") +
                            " error='" + err + "' want " + z[1] + " " + z[2] + " " + z[3] + " '" + want_err + "'");
            }
        }
    }
    printf("  %s: scenarios %d, decisions %d, flushes %d, requests %d (sondes %d, amateur %d; %d flushes made "
           "two), mismatches %d\n",
           file, n.scenarios, n.decisions, n.flushes, n.requests, n.by_endpoint[0], n.by_endpoint[1],
           n.two_request_flushes, n.bad);
    return true;
}

SONDE_TEST(sync_matches_kotlin_request_for_request) {
    ReplayCounts n;
    SONDE_CHECK(replay_sync("sync.tsv", false, &n));
    SONDE_CHECK(n.scenarios >= 30 && n.requests > 40 && n.decisions > 1000);
    // Radiosondes only: one destination, never two requests in a flush.
    SONDE_CHECK(n.by_endpoint[1] == 0 && n.two_request_flushes == 0);
    SONDE_CHECK(n.bad == 0);
    return true;
}

// Two destinations: each request's path, body and outcome, the per-endpoint
// 429 hold and dedup, and the order of the two requests of one flush.
SONDE_TEST(two_destination_sync_matches_kotlin_request_for_request) {
    ReplayCounts n;
    SONDE_CHECK(replay_sync("sync_amateur.tsv", true, &n));
    SONDE_CHECK(n.scenarios >= 20 && n.decisions > 1000);
    SONDE_CHECK(n.by_endpoint[0] > 40 && n.by_endpoint[1] > 40 && n.two_request_flushes > 20);
    SONDE_CHECK(n.bad == 0);
    return true;
}

// ------------------------------------------------------ device behaviour --

constexpr int64_t kT0 = 1790000000000LL;

Station on_station() {
    Station s = defaults_p4();
    set_text(s.callsign, "N0CALL-1");
    s.upload_enabled = true;
    return s;
}

Identity p4() {
    Identity id;
    make_identity_p4("0.1.0", &id);
    return id;
}

Frame rs41(const char* serial, int64_t rx, int64_t counter) {
    Frame f;
    f.type = SondeType::RS41;
    set_text(f.serial, serial);
    f.crc_ok = f.serial_confirmed = f.position_epoch_complete = true;
    f.rx_utc_ms = rx;
    f.sonde_utc_ms = rx + 17000;
    f.lat_deg = 45.0 + counter * 1e-5;
    f.lon_deg = 9.0;
    f.alt_m = 5000 + counter;
    f.temp_c = f.humidity_pct = f.pressure_hpa = f.battery_v = f.snr_db = NAN;
    f.frame_counter = counter;
    return f;
}

size_t send(UploadSync& s, int64_t now, std::string* json = nullptr) {
    if (!s.begin_flush(now)) return 0;
    VecSink out;
    const Station st = on_station();
    const size_t n = s.write_batch(p4(), st, nullptr, now, out);
    if (json) *json = out.data;
    return n;
}

SONDE_TEST(api_policy_drops_a_4xx_batch_without_retry) {
    std::unique_ptr<StaticUploadSync<64>> s(new StaticUploadSync<64>());
    SONDE_CHECK(s->config().retry == RetryPolicy::SondeHubApi);
    const Station st = on_station();
    SONDE_CHECK(s->on_telemetry(st, rs41("A", kT0, 1), kT0).reason == nullptr);
    SONDE_CHECK(s->on_telemetry(st, rs41("A", kT0 + 1000, 2), kT0 + 1000).reason == nullptr);
    SONDE_CHECK(send(*s, kT0 + 2000) == 2);
    s->complete(map_http_response(400, nullptr, "bad", 3, true, 2), kT0 + 2000);
    SONDE_CHECK(s->pending_count() == 0 && s->inflight_count() == 0);
    SONDE_CHECK(s->status().rejected == 2 && strcmp(s->status().last_error, "HTTP 400") == 0);
    SONDE_CHECK(s->begin_flush(kT0 + 17000) == 0);
    // 202 is terminal too, and does not count as uploaded.
    SONDE_CHECK(s->on_telemetry(st, rs41("A", kT0 + 3000, 3), kT0 + 3000).reason == nullptr);
    SONDE_CHECK(send(*s, kT0 + 4000) == 1);
    s->complete(map_http_response(202, nullptr, "{}", 2, true, 1), kT0 + 4000);
    SONDE_CHECK(s->pending_count() == 0 && s->status().telemetry_uploaded == 0);
    SONDE_CHECK(s->status().accepted_with_issues == 1);
    return true;
}

SONDE_TEST(api_policy_retries_5xx_with_backoff_inside_the_window) {
    std::unique_ptr<StaticUploadSync<64>> s(new StaticUploadSync<64>());
    const Station st = on_station();
    s->on_telemetry(st, rs41("B", kT0, 1), kT0);
    int64_t t = kT0 + 1000;
    SONDE_CHECK(send(*s, t) == 1);
    s->complete(map_http_response(503, nullptr, "", 0, true, 1), t);
    SONDE_CHECK(s->pending_count() == 1 && s->retry_until_ms() == t + 15000);
    SONDE_CHECK(s->begin_flush(t + 14999) == 0);              // held by the backoff
    t += 15000;
    SONDE_CHECK(send(*s, t) == 1);                           // retry 1
    s->complete(map_transport_error("connection reset"), t);  // transport failures retry too
    SONDE_CHECK(s->retry_until_ms() == t + 30000);
    SONDE_CHECK(s->begin_flush(t + 29999) == 0);
    t += 30000;
    SONDE_CHECK(send(*s, t) == 1);                           // retry 2
    s->complete(map_http_response(500, nullptr, "", 0, true, 1), t);
    SONDE_CHECK(s->retry_until_ms() == t + 60000);
    t += 60000;                                               // 106 s after receipt
    SONDE_CHECK(send(*s, t) == 1);                           // retry 3, still inside 120 s
    s->complete(map_http_response(500, nullptr, "", 0, true, 1), t);
    SONDE_CHECK(s->retry_until_ms() == t + 60000);            // capped
    t += 60000;
    SONDE_CHECK(s->begin_flush(t) == 0);                      // aged out: never replayed
    SONDE_CHECK(s->status().expired == 1 && s->status().telemetry_uploaded == 0);
    // Success clears the failure streak.
    s->on_telemetry(st, rs41("B", t, 9), t);
    SONDE_CHECK(send(*s, t) == 1);
    s->complete(outcome_success(1), t);
    SONDE_CHECK(s->retry_until_ms() == 0 && s->status().telemetry_uploaded == 1 && !s->status().has_error);
    return true;
}

SONDE_TEST(api_policy_gives_up_after_max_retries) {
    QueueConfig cfg;
    cfg.max_retries = 2;
    cfg.retry_backoff_base_ms = 1000;
    cfg.retry_backoff_cap_ms = 1000;
    std::unique_ptr<StaticUploadSync<64>> s(new StaticUploadSync<64>(cfg));
    const Station st = on_station();
    s->on_telemetry(st, rs41("C", kT0, 1), kT0);
    int64_t t = kT0;
    for (int attempt = 0; attempt < 3; ++attempt) {
        SONDE_CHECK(send(*s, t) == 1);
        s->complete(map_http_response(502, nullptr, "", 0, true, 1), t);
        t += 1000;
    }
    SONDE_CHECK(s->pending_count() == 0 && s->status().retry_exhausted == 1);
    return true;
}

SONDE_TEST(throttle_holds_and_requeues_ahead_of_new_frames) {
    std::unique_ptr<StaticUploadSync<64>> s(new StaticUploadSync<64>());
    const Station st = on_station();
    s->on_telemetry(st, rs41("D", kT0, 1), kT0);
    SONDE_CHECK(send(*s, kT0) == 1);
    s->complete(map_http_response(429, "17", "", 0, true, 1), kT0);
    SONDE_CHECK(s->status().throttled && strcmp(s->status().last_error, "rate-limited") == 0);
    s->on_telemetry(st, rs41("E", kT0 + 1000, 1), kT0 + 1000);
    SONDE_CHECK(s->begin_flush(kT0 + 16999) == 0);
    std::string json;
    SONDE_CHECK(send(*s, kT0 + 17000, &json) == 2);
    SONDE_CHECK(json.find("\"serial\":\"D\"") < json.find("\"serial\":\"E\""));
    s->complete(outcome_success(2), kT0 + 17000);
    SONDE_CHECK(!s->status().throttled && s->status().telemetry_uploaded == 2);
    return true;
}

SONDE_TEST(full_queue_drops_the_oldest_frame) {
    std::unique_ptr<StaticUploadSync<4>> s(new StaticUploadSync<4>());
    const Station st = on_station();
    for (int i = 0; i < 6; ++i) s->on_telemetry(st, rs41("F", kT0 + i * 1000, i + 1), kT0 + i * 1000);
    SONDE_CHECK(s->pending_count() == 4 && s->status().queue_overflow == 2);
    std::string json;
    SONDE_CHECK(send(*s, kT0 + 6000, &json) == 4);
    SONDE_CHECK(json.find("\"frame\":1,") == std::string::npos && json.find("\"frame\":3,") != std::string::npos);
    return true;
}

SONDE_TEST(synthetic_frames_never_reach_the_queue_unless_allowed) {
    std::unique_ptr<StaticUploadSync<16>> s(new StaticUploadSync<16>());
    const Station st = on_station();
    Frame f = rs41("G", kT0, 1);
    f.synthetic = true;
    SONDE_CHECK(s->on_telemetry(st, f, kT0).reason == kReasonSyntheticFrame);
    SONDE_CHECK(s->pending_count() == 0);
    QueueConfig cfg;
    cfg.allow_synthetic = true;
    std::unique_ptr<StaticUploadSync<16>> m(new StaticUploadSync<16>(cfg));
    SONDE_CHECK(m->on_telemetry(st, f, kT0).reason == nullptr && m->pending_count() == 1);
    return true;
}

SONDE_TEST(send_time_recheck_drops_a_dfm_group_that_fell_below_eleven) {
    // SondeHubClientTest.finalFreshnessFilterNeverShrinksHighDfmGroupBelowEleven,
    // driven through the queue with a later send time than the flush.
    std::unique_ptr<StaticUploadSync<64>> s(new StaticUploadSync<64>());
    const Station st = on_station();
    for (int i = 0; i < 11; ++i) {
        Frame f = rs41("20202020", kT0 + i * 1000, i);
        f.type = SondeType::DFM17;
        f.sonde_utc_ms = f.rx_utc_ms;
        f.alt_m = 8000 + i;
        SONDE_CHECK(s->on_telemetry(st, f, kT0 + 11000).reason == nullptr);
    }
    s->on_telemetry(st, rs41("N1234567", kT0 + 10000, 5), kT0 + 11000);
    SONDE_CHECK(s->begin_flush(kT0 + 119000) == 12);
    VecSink out;
    // One second later the first DFM frame is 120.001 s old and is dropped.
    // That leaves ten above 2500 m, one fewer than this library sends for a
    // DFM serial (kDfmMinFramesPerPut = 11; sondehub.h says why it is not
    // 10), so the group goes as a whole.
    SONDE_CHECK(s->write_batch(p4(), st, nullptr, kT0 + 120001, out) == 1);
    SONDE_CHECK(out.data.find("N1234567") != std::string::npos && out.data.find("20202020") == std::string::npos);
    // Consent revoked between flush and send: nothing goes.
    Station off = st;
    off.upload_enabled = false;
    VecSink none;
    SONDE_CHECK(s->write_batch(p4(), off, nullptr, kT0 + 120001, none) == 0 && none.data.empty());
    s->complete(outcome_skipped(), kT0 + 120001);
    SONDE_CHECK(s->inflight_count() == 0);
    return true;
}

SONDE_TEST(uploader_position_rides_only_a_recent_fix) {
    std::unique_ptr<StaticUploadSync<16>> s(new StaticUploadSync<16>());
    const Station st = on_station();
    s->on_telemetry(st, rs41("H", kT0, 1), kT0);
    SONDE_CHECK(s->begin_flush(kT0) == 1);
    ReceiverFix fix;
    fix.lat_deg = 47.123456789;
    fix.lon_deg = 8.5;
    fix.alt_m = 400.25;
    fix.observed_ms = kT0 - 1000;
    VecSink a;
    SONDE_CHECK(s->write_batch(p4(), st, &fix, kT0, a) == 1);
    SONDE_CHECK(a.data.find("\"uploader_position\":[47.1234568,8.5,400.25]") != std::string::npos);
    fix.observed_ms = kT0 - 120001;
    VecSink b;
    SONDE_CHECK(s->write_batch(p4(), st, &fix, kT0, b) == 1);
    SONDE_CHECK(b.data.find("uploader_position") == std::string::npos);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    g_dir = argc > 1 ? argv[1] : ".";
    return sonde::test::runAll();
}

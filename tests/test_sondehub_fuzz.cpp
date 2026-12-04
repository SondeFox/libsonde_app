// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: random frames, stations and HTTP outcomes through the whole
// pipeline (gate, dedup, drive, queue, payload, gzip, listener, 202 parser).
// Checks: no crash or UB under the sanitizers, every payload is strict JSON
// with the required keys and no null/NaN/Infinity/dev key, sats never below 4,
// and no heap allocation after construction (a counting global operator new).
#include "sonde_app/gzip.h"
#include "sonde_app/listener.h"
#include "sonde_app/sondehub_http.h"
#include "sonde_app/sondehub_queue.h"

#include "test_harness.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <new>

using namespace sonde_app::sondehub;

// ------------------------------------------------------ counting allocator --

static long g_allocs = 0;
void* operator new(size_t n) {
    ++g_allocs;
    void* p = malloc(n ? n : 1);
    if (!p) abort();
    return p;
}
void* operator new[](size_t n) {
    ++g_allocs;
    void* p = malloc(n ? n : 1);
    if (!p) abort();
    return p;
}
void operator delete(void* p) noexcept { free(p); }
void operator delete[](void* p) noexcept { free(p); }
void operator delete(void* p, size_t) noexcept { free(p); }
void operator delete[](void* p, size_t) noexcept { free(p); }

namespace {

uint64_t g_rng = 0x9E3779B97F4A7C15ull;
uint64_t rnd() {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return g_rng;
}
int ri(int n) { return static_cast<int>(rnd() % static_cast<uint64_t>(n)); }
double rd(double lo, double hi) { return lo + (hi - lo) * static_cast<double>(rnd() >> 11) / 9007199254740992.0; }

double weird() {
    switch (ri(8)) {
        case 0: return NAN;
        case 1: return INFINITY;
        case 2: return -INFINITY;
        case 3: return -0.0;
        case 4: { uint64_t b = rnd(); double d; memcpy(&d, &b, 8); return d; }
        default: return rd(-1e4, 1e4);
    }
}

// --------------------------------------------- strict JSON (test-local) ---

struct J {
    const char* p;
    const char* e;
    bool ok = true;
    void ws() { while (p < e && (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r')) ++p; }
    bool lit(const char* s) {
        const size_t n = strlen(s);
        if (static_cast<size_t>(e - p) < n || memcmp(p, s, n) != 0) return false;
        p += n;
        return true;
    }
    void str() {
        if (p >= e || *p != '"') { ok = false; return; }
        ++p;
        while (p < e && *p != '"') {
            if (static_cast<unsigned char>(*p) < 0x20) { ok = false; return; }
            if (*p == '\\') {
                ++p;
                if (p >= e) { ok = false; return; }
                if (*p == 'u') {
                    for (int i = 0; i < 4; ++i) {
                        ++p;
                        if (p >= e || !isxdigit(static_cast<unsigned char>(*p))) { ok = false; return; }
                    }
                } else if (!strchr("\"\\/bfnrt", *p)) { ok = false; return; }
            }
            ++p;
        }
        if (p >= e) { ok = false; return; }
        ++p;
    }
    void num() {
        const char* s = p;
        if (p < e && *p == '-') ++p;
        if (p >= e || !isdigit(static_cast<unsigned char>(*p))) { ok = false; return; }
        if (*p == '0') ++p; else while (p < e && isdigit(static_cast<unsigned char>(*p))) ++p;
        if (p < e && *p == '.') {
            ++p;
            if (p >= e || !isdigit(static_cast<unsigned char>(*p))) { ok = false; return; }
            while (p < e && isdigit(static_cast<unsigned char>(*p))) ++p;
        }
        if (p == s) ok = false;
    }
    void value(int depth) {
        if (!ok || depth > 8) { ok = false; return; }
        ws();
        if (p >= e) { ok = false; return; }
        if (*p == '{') {
            ++p; ws();
            if (p < e && *p == '}') { ++p; return; }
            for (;;) {
                ws(); str(); ws();
                if (!ok || p >= e || *p != ':') { ok = false; return; }
                ++p; value(depth + 1);
                ws();
                if (p < e && *p == ',') { ++p; continue; }
                if (p < e && *p == '}') { ++p; return; }
                ok = false; return;
            }
        }
        if (*p == '[') {
            ++p; ws();
            if (p < e && *p == ']') { ++p; return; }
            for (;;) {
                value(depth + 1); ws();
                if (p < e && *p == ',') { ++p; continue; }
                if (p < e && *p == ']') { ++p; return; }
                ok = false; return;
            }
        }
        if (*p == '"') { str(); return; }
        if (lit("true") || lit("false")) return;
        num();  // `null` is rejected on purpose: payloads never contain it
    }
};

bool strict_json(const char* s, size_t n) {
    J j{s, s + n};
    j.value(0);
    j.ws();
    return j.ok && j.p == j.e;
}

const char* const kRequired[] = {"\"software_name\":", "\"software_version\":", "\"uploader_callsign\":",
                                 "\"time_received\":", "\"manufacturer\":", "\"type\":", "\"datetime\":",
                                 "\"lat\":", "\"lon\":", "\"alt\":"};

const char* const kRequiredAmateur[] = {"\"software_name\":", "\"software_version\":",
                                        "\"uploader_callsign\":", "\"time_received\":", "\"frame\":",
                                        "\"modulation\":\"Horus Binary\""};

struct NullSink final : public Sink {
    size_t n = 0;
    void write(const char*, size_t k) override { n += k; }
};

const SondeType kTypes[] = {SondeType::RS41, SondeType::DFM, SondeType::DFM17, SondeType::DFM09, SondeType::M10,
                            SondeType::M20, SondeType::IMET4, SondeType::RS92, SondeType::APRS, SondeType::IMET1,
                            SondeType::MTS01, SondeType::HORUS_V2};
const char* const kSerials[] = {"S1", "S2", "25045244", "IMET-D1A5DBC6", "", " ", "M20-1-2", "q\"\\x"};

Frame random_frame(int64_t now) {
    Frame f;
    f.type = kTypes[ri(sizeof kTypes / sizeof kTypes[0])];
    set_text(f.serial, kSerials[ri(sizeof kSerials / sizeof kSerials[0])]);
    set_text(f.subtype, ri(3) ? "" : (ri(2) ? "RS41-SGP" : "x\x01"));
    f.crc_ok = ri(10) != 0;
    f.serial_confirmed = ri(10) != 0;
    f.position_epoch_complete = ri(10) != 0;
    f.synthetic = ri(50) == 0;
    f.rx_utc_ms = ri(20) ? now - ri(130000) + 5000 : 0;
    f.sonde_utc_ms = ri(6) ? f.rx_utc_ms - ri(60000) + 30000 : 0;
    f.lat_deg = ri(5) ? rd(-90, 90) : weird();
    f.lon_deg = ri(5) ? rd(-180, 180) : weird();
    f.alt_m = ri(5) ? rd(-100, 40000) : weird();
    f.speed_mps = ri(4) ? rd(0, 250) : weird();
    f.heading_deg = ri(4) ? rd(-5, 365) : weird();
    f.climb_mps = ri(4) ? rd(-350, 350) : weird();
    f.temp_c = static_cast<float>(ri(3) ? rd(-90, 40) : weird());
    f.humidity_pct = static_cast<float>(ri(3) ? rd(0, 100) : weird());
    f.pressure_hpa = static_cast<float>(ri(3) ? rd(1, 1100) : weird());
    f.battery_v = static_cast<float>(ri(3) ? rd(2, 4) : weird());
    f.sats = ri(30) - 2;
    f.frame_counter = static_cast<int64_t>(rnd() % 100000) - (ri(50) == 0 ? 200000 : 0);
    f.freq_hz = ri(6) ? 400000000 + ri(6000000) : -ri(10);
    f.snr_db = static_cast<float>(ri(2) ? rd(0, 20) : weird());
    f.has_burst_timer = ri(4) == 0;
    f.burst_timer = ri(2) ? 65535.0 : weird();
    if (ri(2) == 0) {
        // A clean frame of one of a few sondes, so the queue really fills.
        static int64_t counter = 0;
        const int which = ri(3);
        f.type = which == 0 ? SondeType::RS41 : (which == 1 ? SondeType::DFM17 : SondeType::M20);
        set_text(f.serial, which == 0 ? "R1" : (which == 1 ? "D1" : "M1"));
        f.crc_ok = f.serial_confirmed = f.position_epoch_complete = true;
        f.synthetic = false;
        f.rx_utc_ms = now;
        f.sonde_utc_ms = now - 1000 * (counter % 3);
        f.lat_deg = 45.0 + 1e-4 * static_cast<double>(counter % 1000);
        f.lon_deg = 9.0 + 1e-4 * static_cast<double>(counter % 1000);
        f.alt_m = 1000.0 + static_cast<double>(counter % 1000) * 3.0;
        f.speed_mps = 10;
        f.climb_mps = 5;
        f.temp_c = NAN;
        f.frame_counter = ++counter;
    }
    return f;
}

SONDE_TEST(random_pipeline_is_safe_valid_and_allocation_free) {
    static StaticUploadSync<256, 16, 32> sync;  // static: constructed before counting
    static StationPositionUploader listener;
    static char json[1 << 18];
    static char gzbuf[1 << 18];
    static StaticStoredDeflater<4096> deflater;
    Identity id;
    make_identity_p4("0.1.0", &id);
    Station st = defaults_p4();
    set_text(st.callsign, "N0CALL \"x\\");
    int64_t now = 1790000000000LL;
    const long allocs_before = g_allocs;
    long entries_checked = 0, requests = 0;
    for (int step = 0; step < 20000; ++step) {
        now += ri(800);
        if (ri(500) == 0) st.upload_enabled = !st.upload_enabled;
        if (ri(400) == 0) set_text(st.callsign, ri(4) ? "N0CALL" : "  ");
        const Frame f = random_frame(now);
        sync.on_telemetry(st, f, now);
        listener.on_sonde_seen(f.serial, f.type);
        // Every single entry: strict JSON, required keys, no forbidden values.
        BufferSink one(json, sizeof json);
        const double rx[3] = {weird(), weird(), weird()};
        if (build_telemetry_entry(id, st, f, ri(2) ? rx : nullptr, now, one)) {
            SONDE_CHECK(!one.overflow());
            SONDE_CHECK(strict_json(json, one.size()));
            // An Amateur entry has its own schema (and here, with no payload
            // identity on the frame, it is one the gate never lets out).
            const bool amateur = is_amateur(f.type);
            if (amateur) {
                for (const char* k : kRequiredAmateur) SONDE_CHECK(strstr(json, k) != nullptr);
                SONDE_CHECK(strstr(json, "\"manufacturer\"") == nullptr &&
                            strstr(json, "\"serial\"") == nullptr);
            } else {
                for (const char* k : kRequired) SONDE_CHECK(strstr(json, k) != nullptr);
            }
            SONDE_CHECK(strstr(json, "null") == nullptr || strstr(json, "\"q\\\"\\\\x\"") != nullptr);
            SONDE_CHECK(strstr(json, "NaN") == nullptr && strstr(json, "Infinity") == nullptr);
            SONDE_CHECK(strstr(json, "\"dev\"") == nullptr);
            const char* sats = strstr(json, "\"sats\":");
            if (sats) SONDE_CHECK(atoi(sats + 7) >= (amateur ? 0 : 4));
            ++entries_checked;
        }
        if (step % 25 == 0) {
            if (sync.begin_flush(now)) {
                BufferSink gz(gzbuf, sizeof gzbuf);
                GzipWriter w(deflater, gz);
                w.begin();
                BufferSink plain(json, sizeof json);
                const ReceiverFix fix{rd(-80, 80), rd(-170, 170), rd(0, 500), now - ri(200000)};
                const size_t n = sync.write_batch(id, st, &fix, now, plain);
                w.write(plain.c_str(), plain.size());
                SONDE_CHECK(w.finish() || plain.size() == 0);
                if (n) {
                    SONDE_CHECK(!plain.overflow() && strict_json(json, plain.size()));
                    ++requests;
                }
                Outcome o;
                switch (ri(7)) {
                    case 0: o = map_http_response(500, nullptr, "", 0, true, static_cast<int64_t>(n)); break;
                    case 1: o = map_http_response(429, ri(2) ? "3" : "x", "", 0, true, static_cast<int64_t>(n)); break;
                    case 2: o = map_http_response(202, nullptr, "{\"errors\":[{\"error_message\":\"e\"}]}", 33, true, static_cast<int64_t>(n)); break;
                    case 3: o = map_transport_error("reset"); break;
                    case 4: o = map_http_response(400, nullptr, "", 0, true, static_cast<int64_t>(n)); break;
                    default: o = map_http_response(200, nullptr, "", 0, true, static_cast<int64_t>(n)); break;
                }
                sync.complete(n ? o : outcome_skipped(), now);
            }
            const ReceiverFix lf{rd(-80, 80), rd(-170, 170), weird(), now - ri(200000)};
            StationPositionUploader::Send s;
            Station ls = st;
            ls.listener_enabled = ri(2);
            ls.chase_enabled = ri(3) == 0;
            if (listener.tick(ls, ri(5) ? &lf : nullptr, now, &s)) {
                BufferSink doc(json, sizeof json);
                if (build_listener_entry(id, ls, s.lat, s.lon, s.alt, s.mobile, doc)) {
                    SONDE_CHECK(strict_json(json, doc.size()));
                }
                listener.on_result(ri(3) ? outcome_success(1) : map_http_response(429, "1", "", 0, true, 1));
            }
            // Random 202 bodies through the bounded parser.
            char body[256];
            const int bl = ri(sizeof body);
            for (int i = 0; i < bl; ++i) body[i] = "{}[]\",:\\ uaerror_messagewarnings0123\x01\xc3\xa9"[ri(40)];
            char msg[kOutcomeMessageMax];
            accepted_with_issues_message(body, static_cast<size_t>(bl), true, msg, sizeof msg);
            SONDE_CHECK(strncmp(msg, "HTTP 202: ", 10) == 0);
        }
    }
    const long allocs = g_allocs - allocs_before;
    printf("  entries checked %ld, requests %ld, admitted %u, heap allocations %ld\n", entries_checked, requests,
           sync.status().admitted, allocs);
    SONDE_CHECK(entries_checked > 10000 && requests > 50);
    SONDE_CHECK(allocs == 0);
    return true;
}

}  // namespace

int main() { return sonde::test::runAll(); }

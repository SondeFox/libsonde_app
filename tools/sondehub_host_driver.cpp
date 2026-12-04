// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: a host stand-in for a device's uplink task. It drives the
// portable upload core (UploadSync, StationPositionUploader, GzipWriter, the
// HTTP mapping and the base-URL policy) against the local stand-in server
// (tools/sondehub_mock.py) over POSIX sockets, plain HTTP, in the request
// shape a device sends (PUT, Content-Length, gzip, Date, User-Agent). Host
// tool: it allocates and uses the C++ library freely.
//
//   sondehub_host_driver --base-url http://127.0.0.1:PORT --scenario live
//       [--seconds 240] [--policy api|parity] [--timeout-ms 3000] [--out DIR]
//       [--stored]
//   sondehub_host_driver --base-url http://127.0.0.1:PORT --scenario replay
//       --vectors DIR/sync.tsv [--timeout-ms 3000] [--out DIR] [--stored]
//   sondehub_host_driver --help
//     (also DIR/sync_amateur.tsv: Horus / RTTY frames and two destinations,
//     each request PUT to telemetry_path() of its own endpoint)
//
// live:   three synthetic sondes (RS41 with the GPS-time lead, a DFM17 above
//         2500 m with same-second subframes and torn epochs, an M20) on a
//         compressed virtual clock; a flush every 15 s and a listener tick
//         every 10 s of virtual time. Prints a JSON summary on stdout and
//         writes every request it made to DIR/requests.jsonl.
// replay: re-runs the Kotlin sync.tsv scenarios (PhoneParity) over HTTP,
//         scripting the mock's exact responses through /_mock/script, and
//         checks every body it sends against the vector.
#include "sonde_app/gzip.h"
#include "sonde_app/listener.h"
#include "sonde_app/sondehub.h"
#include "sonde_app/sondehub_http.h"
#include "sonde_app/sondehub_queue.h"

#if SONDE_HAVE_ZLIB
#include "zlib_deflater.h"
#endif

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <memory>
#include <string>
#include <vector>

using namespace sonde_app::sondehub;

namespace {

struct Options {
    std::string base_url;
    std::string scenario = "live";
    std::string vectors;
    std::string out_dir;
    int seconds = 240;
    int timeout_ms = 3000;
    bool parity = false;
    bool stored = false;
};

struct StrSink final : public Sink {
    std::string data;
    void write(const char* d, size_t n) override { data.append(d, n); }
};

std::string json_escape(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            o += '\\';
            o += static_cast<char>(c);
        } else if (c < 0x20) {
            char b[8];
            snprintf(b, sizeof b, "\\u%04x", c);
            o += b;
        } else {
            o += static_cast<char>(c);
        }
    }
    return o;
}

// ------------------------------------------------------------- transport --

struct Response {
    bool transport_ok = false;
    std::string error;
    int status = 0;
    bool has_retry_after = false;
    std::string retry_after;
    std::string body;
    bool body_complete = true;
};

int connect_with_timeout(const char* host, uint16_t port, int timeout_ms, std::string* err) {
    char service[8];
    snprintf(service, sizeof service, "%u", port);
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    if (getaddrinfo(host, service, &hints, &res) != 0 || !res) {
        *err = "dns failure";
        return -1;
    }
    int fd = -1;
    for (addrinfo* ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        const int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc != 0 && errno == EINPROGRESS) {
            pollfd p{fd, POLLOUT, 0};
            rc = poll(&p, 1, timeout_ms) == 1 ? 0 : -1;
            int soerr = 0;
            socklen_t len = sizeof soerr;
            if (rc == 0 && (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &len) != 0 || soerr != 0)) rc = -1;
        }
        if (rc == 0) {
            fcntl(fd, F_SETFL, flags);
            timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#ifdef SO_NOSIGPIPE
            const int one = 1;
            setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) *err = "connect failed";
    return fd;
}

bool send_all(int fd, const char* p, size_t n) {
    while (n) {
#ifdef MSG_NOSIGNAL
        const ssize_t k = send(fd, p, n, MSG_NOSIGNAL);
#else
        const ssize_t k = send(fd, p, n, 0);
#endif
        if (k <= 0) return false;
        p += k;
        n -= static_cast<size_t>(k);
    }
    return true;
}

Response http_request(const UrlParts& url, const char* method, const std::string& path,
                      const std::vector<std::pair<std::string, std::string>>& headers, const std::string& body,
                      int timeout_ms) {
    Response r;
    const int fd = connect_with_timeout(url.host, url.port, timeout_ms, &r.error);
    if (fd < 0) return r;
    std::string req = std::string(method) + " " + url.base_path + path + " HTTP/1.1\r\n";
    req += "Host: " + std::string(url.host) + ":" + std::to_string(url.port) + "\r\n";
    for (const auto& h : headers) req += h.first + ": " + h.second + "\r\n";
    req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    req += "Connection: close\r\n\r\n";
    if (!send_all(fd, req.data(), req.size()) || !send_all(fd, body.data(), body.size())) {
        r.error = "send failed";
        close(fd);
        return r;
    }
    std::string in;
    char buf[8192];
    size_t header_end = std::string::npos;
    long content_length = -1;
    for (;;) {
        const ssize_t k = recv(fd, buf, sizeof buf, 0);
        if (k < 0) {
            r.error = (errno == EAGAIN || errno == EWOULDBLOCK) ? "timeout" : "receive failed";
            close(fd);
            return r;
        }
        if (k == 0) break;
        in.append(buf, static_cast<size_t>(k));
        if (header_end == std::string::npos) {
            header_end = in.find("\r\n\r\n");
            if (header_end == std::string::npos && in.size() > 16384) {
                r.error = "header too large";
                close(fd);
                return r;
            }
            if (header_end != std::string::npos) {
                // Status line and the headers we use.
                const std::string head = in.substr(0, header_end);
                if (sscanf(head.c_str(), "HTTP/%*s %d", &r.status) != 1) {
                    r.error = "bad status line";
                    close(fd);
                    return r;
                }
                size_t pos = head.find("\r\n");
                while (pos != std::string::npos && pos < head.size()) {
                    const size_t next = head.find("\r\n", pos + 2);
                    const std::string line = head.substr(pos + 2, next == std::string::npos ? std::string::npos : next - pos - 2);
                    const size_t colon = line.find(':');
                    if (colon != std::string::npos) {
                        std::string name = line.substr(0, colon);
                        for (char& c : name) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
                        std::string value = line.substr(colon + 1);
                        while (!value.empty() && value[0] == ' ') value.erase(0, 1);
                        if (name == "content-length") content_length = atol(value.c_str());
                        if (name == "retry-after") {
                            r.has_retry_after = true;
                            r.retry_after = value;
                        }
                    }
                    pos = next;
                }
            }
        }
        if (header_end != std::string::npos && content_length >= 0 &&
            in.size() >= header_end + 4 + static_cast<size_t>(content_length)) {
            break;
        }
    }
    close(fd);
    if (header_end == std::string::npos) {
        r.error = "connection closed without a response";
        return r;
    }
    r.transport_ok = true;
    r.body = in.substr(header_end + 4);
    if (content_length > static_cast<long>(kMaxResponseBodyBytes) || r.body.size() > kMaxResponseBodyBytes) {
        r.body_complete = false;
    }
    return r;
}

Outcome to_outcome(const Response& r, int64_t entries) {
    if (!r.transport_ok) return map_transport_error(r.error.c_str());
    return map_http_response(r.status, r.has_retry_after ? r.retry_after.c_str() : nullptr, r.body.data(),
                             r.body_complete ? r.body.size() : 0, r.body_complete, entries);
}

const char* kind_name(Outcome::Kind k) {
    switch (k) {
        case Outcome::Kind::Skipped: return "skipped";
        case Outcome::Kind::Success: return "success";
        case Outcome::Kind::Accepted: return "accepted_with_issues";
        case Outcome::Kind::Throttled: return "throttled";
        case Outcome::Kind::Error: return "error";
    }
    return "?";
}

std::string gzip_text(const std::string& json, bool stored) {
    StrSink out;
#if SONDE_HAVE_ZLIB
    sondehub_test::ZlibDeflater zd;
#endif
    StaticStoredDeflater<16384> sd;
    Deflater* d = &sd;
#if SONDE_HAVE_ZLIB
    if (!stored) d = &zd;
#else
    (void)stored;
#endif
    GzipWriter w(*d, out);
    w.begin();
    w.write(json.data(), json.size());
    w.finish();
    return out.data;
}

// ------------------------------------------------------------------ live --

struct LiveSonde {
    SondeType type;
    const char* serial;
    double lat, lon, alt, climb;
    int64_t counter;
};

int run_live(const Options& o, const UrlParts& url) {
    QueueConfig cfg;
    cfg.retry = o.parity ? RetryPolicy::PhoneParity : RetryPolicy::SondeHubApi;
    std::unique_ptr<StaticUploadSync<1024>> sync(new StaticUploadSync<1024>(cfg));
    StationPositionUploader listener;
    Identity id;
    make_identity_p4("0.1.0", &id);
    Station st = defaults_p4();
    set_text(st.callsign, "N0CALL-T1");
    set_upload_enabled(&st, true);
    st.listener_enabled = true;
    char ua[160];
    user_agent(id, "host driver; tools/sondehub_mock.py", ua, sizeof ua);

    timeval tv;
    gettimeofday(&tv, nullptr);
    const int64_t t0 = static_cast<int64_t>(tv.tv_sec) * 1000 + tv.tv_usec / 1000;
    int64_t t = t0;
    LiveSonde sondes[3] = {
        {SondeType::RS41, "T1RS0001", 48.10, 7.80, 3000.0, 5.0, 100},
        {SondeType::DFM17, "T1DF0002", 48.20, 7.90, 6000.0, 4.5, 0},
        {SondeType::M20, "T1M20003", 48.05, 7.70, 1500.0, 5.5, 0},
    };
    FILE* log = nullptr;
    if (!o.out_dir.empty()) log = fopen((o.out_dir + "/requests.jsonl").c_str(), "wb");
    int64_t next_flush = t0 + kBatchWindowMs;
    int64_t next_tick = t0;
    int requests = 0, transport_errors = 0, listener_puts = 0;
    uint64_t rng = 0x5DEECE66DULL;
    auto rnd = [&rng]() {
        rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<uint32_t>(rng >> 33);
    };
    const int64_t end = t0 + static_cast<int64_t>(o.seconds) * 1000;
    while (t < end) {
        t += 300 + rnd() % 200;  // ~2.9 frames/s across the three sondes
        LiveSonde& s = sondes[rnd() % 3];
        s.alt += s.climb * 0.4;
        s.lat += 0.00002;
        s.lon += 0.00003;
        Frame f;
        f.type = s.type;
        set_text(f.serial, s.serial);
        f.crc_ok = f.serial_confirmed = true;
        f.position_epoch_complete = s.type != SondeType::DFM17 || rnd() % 4 != 0;
        f.rx_utc_ms = t;
        if (s.type == SondeType::RS41) {
            f.sonde_utc_ms = (t / 1000) * 1000 + 18000;  // GPS time leads UTC
            f.frame_counter = ++s.counter;
            if (rnd() % 10 == 0) --s.counter;            // a re-emitted counter
            f.subtype[0] = 0;
            set_text(f.subtype, "RS41-SG");
            f.temp_c = static_cast<float>(15.0 - s.alt * 0.0065);
            f.humidity_pct = 40.0f;
            f.battery_v = 2.9f;
            f.sats = 9;
        } else {
            f.sonde_utc_ms = (t / 1000) * 1000;           // whole GPS seconds
            f.frame_counter = 4;                           // DFM's config-channel id
            f.temp_c = f.humidity_pct = f.pressure_hpa = f.battery_v = NAN;
            f.sats = s.type == SondeType::DFM17 ? 11 : 3;  // 3 must be omitted
        }
        f.lat_deg = s.lat;
        f.lon_deg = s.lon;
        f.alt_m = s.alt;
        f.speed_mps = 9.5;
        f.heading_deg = 63.0;
        f.climb_mps = s.climb;
        f.freq_hz = s.type == SondeType::RS41 ? 403500000 : (s.type == SondeType::DFM17 ? 404100000 : 405300000);
        f.snr_db = 9.25f;
        if (s.type == SondeType::M20) f.pressure_hpa = NAN;
        sync->on_telemetry(st, f, t);
        listener.on_sonde_seen(f.serial, f.type);

        ReceiverFix fix{48.0, 7.0, 200.0, t - 500};
        if (t >= next_tick) {
            next_tick = t + 10000;
            StationPositionUploader::Send send;
            if (listener.tick(st, &fix, t, &send)) {
                Outcome res = outcome_skipped();
                if (listener_upload_allowed(st, send.lat, send.lon, send.alt, send.observed_ms, t)) {
                    StrSink doc;
                    build_listener_entry(id, st, send.lat, send.lon, send.alt, send.mobile, doc);
                    const Response r = http_request(url, "PUT", kPathListeners,
                                                    {{"User-Agent", ua}, {"Content-Type", "application/json"}},
                                                    doc.data, o.timeout_ms);
                    res = to_outcome(r, 1);
                    ++listener_puts;
                    if (log) {
                        fprintf(log, "{\"t_ms\":%lld,\"path\":\"/listeners\",\"status\":%d,\"outcome\":\"%s\",\"json\":\"%s\"}\n",
                                static_cast<long long>(t), r.status, kind_name(res.kind), json_escape(doc.data).c_str());
                    }
                }
                listener.on_result(res);
            }
        }
        if (t >= next_flush) {
            next_flush = t + kBatchWindowMs;
            if (sync->begin_flush(t)) {
                StrSink json;
                const size_t n = sync->write_batch(id, st, &fix, t, json);
                if (n == 0) {
                    sync->complete(outcome_skipped(), t);
                } else {
                    char date[kHttpDateMax];
                    http_date(t, date, sizeof date);
                    const std::string gz = gzip_text(json.data, o.stored);
                    const Response r = http_request(url, "PUT", kPathTelemetry,
                                                    {{"User-Agent", ua},
                                                     {"Content-Type", "application/json"},
                                                     {"Content-Encoding", "gzip"},
                                                     {"Date", date}},
                                                    gz, o.timeout_ms);
                    const Outcome res = to_outcome(r, static_cast<int64_t>(n));
                    ++requests;
                    if (!r.transport_ok) ++transport_errors;
                    if (log) {
                        fprintf(log,
                                "{\"t_ms\":%lld,\"path\":\"/sondes/telemetry\",\"date\":\"%s\",\"entries\":%zu,"
                                "\"gzip_bytes\":%zu,\"status\":%d,\"outcome\":\"%s\",\"message\":\"%s\",\"json\":\"%s\"}\n",
                                static_cast<long long>(t), date, n, gz.size(), r.status, kind_name(res.kind),
                                json_escape(res.message).c_str(), json_escape(json.data).c_str());
                    }
                    sync->complete(res, t);
                }
            }
        }
    }
    if (log) fclose(log);
    const UploadStatus& s = sync->status();
    printf("{\"requests\":%d,\"transport_errors\":%d,\"listener_puts\":%d,\"uploaded\":%lld,\"admitted\":%u,"
           "\"skipped\":%u,\"expired\":%u,\"retry_exhausted\":%u,\"rejected\":%u,\"accepted_with_issues\":%u,"
           "\"queue_overflow\":%u,\"pending\":%zu,\"last_error\":\"%s\"}\n",
           requests, transport_errors, listener_puts, static_cast<long long>(s.telemetry_uploaded), s.admitted,
           s.skipped, s.expired, s.retry_exhausted, s.rejected, s.accepted_with_issues, s.queue_overflow,
           sync->pending_count(), json_escape(s.has_error ? s.last_error : "").c_str());
    return 0;
}

// ---------------------------------------------------------------- replay --

std::vector<std::string> split_tabs(const std::string& s) {
    std::vector<std::string> out;
    size_t a = 0;
    for (;;) {
        const size_t b = s.find('\t', a);
        out.push_back(s.substr(a, b == std::string::npos ? std::string::npos : b - a));
        if (b == std::string::npos) break;
        a = b + 1;
    }
    return out;
}

std::string pct(const std::string& v) {
    if (v == "~") return "";
    std::string o;
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] == '%' && i + 2 < v.size()) {
            o.push_back(static_cast<char>(strtol(v.substr(i + 1, 2).c_str(), nullptr, 16)));
            i += 2;
        } else {
            o.push_back(v[i]);
        }
    }
    return o;
}

double f64(const std::string& h) {
    const uint64_t b = strtoull(h.c_str(), nullptr, 16);
    double d;
    memcpy(&d, &b, sizeof d);
    return d;
}

float f32(const std::string& h) {
    const uint32_t b = static_cast<uint32_t>(strtoul(h.c_str(), nullptr, 16));
    float f;
    memcpy(&f, &b, sizeof f);
    return f;
}

bool parse_frame(const std::vector<std::string>& c, size_t at, Frame* f) {
    if (c.size() < at + 23 || !type_from_name(c[at].c_str(), &f->type)) return false;
    set_text(f->serial, pct(c[at + 1]).c_str());
    set_text(f->subtype, pct(c[at + 2]).c_str());
    f->crc_ok = c[at + 3] == "1";
    f->serial_confirmed = c[at + 4] == "1";
    f->position_epoch_complete = c[at + 5] == "1";
    f->sonde_utc_ms = strtoll(c[at + 6].c_str(), nullptr, 10);
    f->rx_utc_ms = strtoll(c[at + 7].c_str(), nullptr, 10);
    f->lat_deg = f64(c[at + 8]);
    f->lon_deg = f64(c[at + 9]);
    f->alt_m = f64(c[at + 10]);
    f->speed_mps = f64(c[at + 11]);
    f->heading_deg = f64(c[at + 12]);
    f->climb_mps = f64(c[at + 13]);
    f->temp_c = f32(c[at + 14]);
    f->humidity_pct = f32(c[at + 15]);
    f->pressure_hpa = f32(c[at + 16]);
    f->battery_v = f32(c[at + 17]);
    f->sats = static_cast<int32_t>(strtol(c[at + 18].c_str(), nullptr, 10));
    f->frame_counter = strtoll(c[at + 19].c_str(), nullptr, 10);
    f->freq_hz = strtoll(c[at + 20].c_str(), nullptr, 10);
    f->snr_db = f32(c[at + 21]);
    f->has_burst_timer = c[at + 22] != "-";
    if (f->has_burst_timer) f->burst_timer = f64(c[at + 22]);
    return true;
}

// FRAMEX (sync_amateur.tsv): FRAME plus has_id id has_callsign callsign
// baud raw_frame_hex.
bool parse_frame_x(const std::vector<std::string>& c, size_t at, Frame* f) {
    if (c.size() < at + 29 || !parse_frame(c, at, f)) return false;
    f->has_payload_id = c[at + 23] == "1";
    f->payload_id = static_cast<int32_t>(strtol(c[at + 24].c_str(), nullptr, 10));
    f->has_payload_callsign = c[at + 25] == "1";
    set_text(f->payload_callsign, pct(c[at + 26]).c_str());
    f->baud_rate = static_cast<int32_t>(strtol(c[at + 27].c_str(), nullptr, 10));
    set_amateur_source_hex(f, pct(c[at + 28]).c_str());
    return true;
}

uint32_t parse_policy(const std::string& v) {
    if (v == "*") return 0xFFFFFFFFu;
    uint32_t mask = 0;
    if (v == "none") return mask;
    size_t a = 0;
    while (a <= v.size()) {
        const size_t b = v.find(',', a);
        SondeType t;
        if (type_from_name(v.substr(a, b == std::string::npos ? std::string::npos : b - a).c_str(), &t)) {
            mask |= type_bit(t);
        }
        if (b == std::string::npos) break;
        a = b + 1;
    }
    return mask;
}

bool parse_station(const std::vector<std::string>& c, size_t at, Station* s) {
    if (c.size() < at + 11) return false;
    *s = Station{};
    s->upload_enabled = c[at] == "1";
    s->listener_enabled = c[at + 1] == "1";
    s->chase_enabled = c[at + 2] == "1";
    set_text(s->callsign, pct(c[at + 3]).c_str());
    set_text(s->radio, pct(c[at + 4]).c_str());
    set_text(s->antenna, pct(c[at + 5]).c_str());
    set_text(s->contact_email, pct(c[at + 6]).c_str());
    return true;
}

int run_replay(const Options& o, const UrlParts& url) {
    FILE* in = fopen(o.vectors.c_str(), "rb");
    if (!in) {
        fprintf(stderr, "cannot open %s\n", o.vectors.c_str());
        return 2;
    }
    std::vector<std::string> lines;
    {
        std::string cur;
        int ch;
        while ((ch = fgetc(in)) != EOF) {
            if (ch == '\n') {
                if (!cur.empty() && cur[0] != '#') lines.push_back(cur);
                cur.clear();
            } else {
                cur.push_back(static_cast<char>(ch));
            }
        }
        fclose(in);
    }
    Identity id;
    set_text(id.software_name, kSoftwareNamePhones);
    set_text(id.software_version, "0.0.0-test");
    char ua[160];
    user_agent(id, "radiosonde chase; github.com/SondeFox/SondeFox", ua, sizeof ua);
    FILE* log = nullptr;
    if (!o.out_dir.empty()) log = fopen((o.out_dir + "/replay.jsonl").c_str(), "wb");
    std::unique_ptr<StaticUploadSync<1024, 64, 64>> sync;
    Station st;
    ReceiverFix fix;
    bool has_fix = false;
    int requests = 0, mismatches = 0, outcome_mismatch = 0;
    bool extended = false;
    for (size_t i = 0; i < lines.size(); ++i) {
        const auto c = split_tabs(lines[i]);
        if (c[0] == "N") {
            QueueConfig cfg;
            cfg.retry = RetryPolicy::PhoneParity;
            cfg.transmittable = parse_policy(c[2]);
            // sync_amateur.tsv names the Amateur policy too; the phones'
            // default is every Amateur type.
            extended = c.size() > 3;
            cfg.transmittable_amateur = extended ? parse_policy(c[3]) : 0xFFFFFFFFu;
            sync.reset(new StaticUploadSync<1024, 64, 64>(cfg));
            has_fix = false;
        } else if (c[0] == "C") {
            parse_station(c, 1, &st);
        } else if (c[0] == "U") {
            has_fix = c[1] == "1";
            fix = ReceiverFix{f64(c[2]), f64(c[3]), f64(c[4]), strtoll(c[5].c_str(), nullptr, 10)};
        } else if (c[0] == "T") {
            Frame f;
            if (extended ? parse_frame_x(c, 2, &f) : parse_frame(c, 2, &f)) {
                sync->on_telemetry(st, f, strtoll(c[1].c_str(), nullptr, 10));
            }
        } else if (c[0] == "F") {
            const int64_t now = strtoll(c[1].c_str(), nullptr, 10);
            sync->begin_flush(now);
            // One request per destination in flight, each to its own path.
            for (int guard = 0; sync->inflight_count() > 0 && guard < 4; ++guard) {
                const char* path = telemetry_path(sync->inflight_endpoint());
                StrSink json;
                const size_t n = sync->write_batch(id, st, has_fix ? &fix : nullptr, now, json);
                if (n == 0 || i + 2 >= lines.size() || split_tabs(lines[i + 1])[0] != "Q") {
                    sync->complete(outcome_skipped(), now);
                    if (n) ++mismatches;
                    continue;
                }
                const auto q = split_tabs(lines[i + 1]);
                const auto a = split_tabs(lines[i + 2]);
                i += 2;
                const std::string want = pct(q[5]);
                if (want != json.data || q[1] != path) ++mismatches;
                // Script the exact Kotlin-side response, then PUT for real.
                std::string script = "[{\"status\":" + a[1] + ",\"drop\":" + (a[2] == "drop" ? "true" : "false");
                if (a[3] != "-") script += ",\"retry_after\":\"" + json_escape(pct(a[3])) + "\"";
                script += ",\"body\":\"" + json_escape(pct(a[4])) + "\"}]";
                http_request(url, "POST", "/_mock/script", {{"Content-Type", "application/json"}}, script,
                             o.timeout_ms);
                char date[kHttpDateMax];
                http_date(now, date, sizeof date);
                const Response r = http_request(url, "PUT", path,
                                                {{"User-Agent", ua},
                                                 {"Content-Type", "application/json"},
                                                 {"Content-Encoding", "gzip"},
                                                 {"Date", date}},
                                                gzip_text(json.data, o.stored), o.timeout_ms);
                Outcome res = to_outcome(r, static_cast<int64_t>(n));
                if (a[2] == "drop") {
                    if (r.transport_ok) ++outcome_mismatch;
                    res = map_transport_error("MockSondeHubServer: connection dropped at start");
                } else if (!r.transport_ok || r.status != atoi(a[1].c_str())) {
                    ++outcome_mismatch;
                }
                ++requests;
                if (log) {
                    fprintf(log, "{\"path\":\"%s\",\"date\":\"%s\",\"status\":%d,\"json\":\"%s\"}\n", path, date,
                            r.status, json_escape(json.data).c_str());
                }
                sync->complete(res, now);
            }
            // A request the Kotlin made and this queue did not.
            if (i + 1 < lines.size() && split_tabs(lines[i + 1])[0] == "Q") ++mismatches;
            // Skip to the status line of this flush.
            while (i + 1 < lines.size() && split_tabs(lines[i + 1])[0] != "Z") ++i;
        }
    }
    if (log) fclose(log);
    printf("{\"requests\":%d,\"body_mismatches\":%d,\"outcome_mismatches\":%d}\n", requests, mismatches,
           outcome_mismatch);
    return (mismatches || outcome_mismatch) ? 1 : 0;
}

void usage(FILE* to) {
    fputs(
        "usage: sondehub_host_driver --base-url http://127.0.0.1:PORT [--scenario live]\n"
        "           [--seconds 240] [--policy api|parity] [--timeout-ms 3000] [--out DIR] [--stored]\n"
        "       sondehub_host_driver --base-url http://127.0.0.1:PORT --scenario replay\n"
        "           --vectors DIR/sync.tsv [--timeout-ms 3000] [--out DIR] [--stored]\n"
        "       sondehub_host_driver --help\n"
        "\n"
        "Drives the upload queue of libsonde_app against the stand-in server\n"
        "tools/sondehub_mock.py on this machine. Plain HTTP to 127.0.0.1 only: it refuses\n"
        "every other base URL, so it cannot reach SondeHub.\n"
        "\n"
        "  --base-url URL    where the stand-in listens (required)\n"
        "  --scenario live   three synthetic sondes on a compressed clock; a JSON summary\n"
        "                    on stdout (the default)\n"
        "  --scenario replay re-runs the scenarios of a sync.tsv golden vector (and of\n"
        "                    sync_amateur.tsv) and compares every body it sends with it\n"
        "  --vectors FILE    the unpacked vector, for replay\n"
        "  --seconds N       virtual seconds of the live scenario (240)\n"
        "  --policy P        api (the default) or parity: the retry policy of the live\n"
        "                    scenario\n"
        "  --timeout-ms N    per request (3000)\n"
        "  --out DIR         an existing directory: every request made is written to\n"
        "                    DIR/requests.jsonl (live) or DIR/replay.jsonl (replay)\n"
        "  --stored          gzip members of stored blocks instead of deflate (the only\n"
        "                    kind in a build without zlib)\n"
        "\n"
        "Exit status: 0 when the scenario ran (live) or every request matched the\n"
        "vector (replay); 1 when a replayed request did not match; 2 for a usage error\n"
        "or a vector that cannot be read.\n",
        to);
}

}  // namespace

int main(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&](void) -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
        if (a == "--help" || a == "-h") {
            usage(stdout);
            return 0;
        }
        if (a == "--base-url") o.base_url = next();
        else if (a == "--scenario") o.scenario = next();
        else if (a == "--vectors") o.vectors = next();
        else if (a == "--out") o.out_dir = next();
        else if (a == "--seconds") o.seconds = atoi(next().c_str());
        else if (a == "--timeout-ms") o.timeout_ms = atoi(next().c_str());
        else if (a == "--policy") o.parity = next() == "parity";
        else if (a == "--stored") o.stored = true;
        else {
            fprintf(stderr, "unknown argument %s\n\n", a.c_str());
            usage(stderr);
            return 2;
        }
    }
    if (o.base_url.empty()) {
        fputs("--base-url is required\n\n", stderr);
        usage(stderr);
        return 2;
    }
    // The rule an uploader on a device follows too: plain HTTP only to the
    // one configured stand-in host.
    UrlParts url;
    UrlPolicy policy;
    policy.allow_insecure_dev = true;
    policy.insecure_host = "127.0.0.1";
    const UrlVerdict v = check_base_url(o.base_url.c_str(), policy, &url);
    if (v != UrlVerdict::Ok) {
        fprintf(stderr, "base URL refused: %s\n", url_verdict_name(v));
        return 2;
    }
    if (url.https) {
        fprintf(stderr, "this host driver speaks plain HTTP to the local mock only\n");
        return 2;
    }
    if (o.scenario == "live") return run_live(o, url);
    if (o.scenario == "replay") return run_replay(o, url);
    fprintf(stderr, "unknown scenario %s\n", o.scenario.c_str());
    return 2;
}

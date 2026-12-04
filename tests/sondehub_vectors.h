// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: reader for the golden vectors in
// testdata/golden/sondehub/*.tsv.gz, which test code of the SondeFox apps
// (SondeHubVectorExport, not part of this repository) exports from the real
// Kotlin.
//
// Format (v1). One record per line, tab separated, '#' comments. Encodings:
//   bool    "0" / "1"
//   f64     16 hex digits: the IEEE-754 bit pattern (Double.doubleToRawLongBits)
//   f32     8 hex digits (Float.floatToRawIntBits)
//   long    decimal
//   text    UTF-8 with '%', '~', controls, DEL and non-ASCII bytes as %XX;
//           "~" alone is the empty string
// FRAME (23 columns): type(Kotlin enum name) serial(text) subtype(text) crc
//   serial_confirmed epoch_complete sonde_ms(long) rx_ms(long) lat lon alt
//   vel_h heading vel_v (f64) temp hum press batt (f32) sats fc freq_hz (long)
//   snr (f32) burst_timer (f64, or "-" when absent)
// FRAMEX (29 columns; amateur.tsv and sync_amateur.tsv): FRAME, then
//   has_payload_id(bool) payload_id(long) has_payload_callsign(bool)
//   payload_callsign(text) baud_rate(long; 0 = null) raw_frame_hex(text; the
//   Kotlin string as it is, possibly not hex; empty = null or empty)
// STATION (11 columns): upload listener chase (bool) callsign radio antenna
//   email (text) source ("G"/"M") manual_lat manual_lon manual_alt (f64)
//
// format.tsv   F f64 fmt7 | I ms iso | H ms http-date | S ms gps-seconds
// payload.tsv  V name version | P STATION rx_has rx_lat rx_lon rx_alt now FRAME entry
//              | L STATION lat lon alt mobile document
// gates.tsv    G STATION now FRAME reason("-" = admitted)
// drive.tsv    N name | A FRAME | R FRAME reason | X FRAME reason
//              (R = reasonFor only; A = recordAdmitted; X = reasonFor, then
//              recordAdmitted when it passed)
// response.tsv R status drop("drop"/"-") retry_after(text/"-") body(text)
//              kind(S/W/T/E/K) value message(text/"-")
// sync.tsv     N name policy("*" | "none" | comma list) | C STATION
//              | U has lat lon alt observed_ms | T now FRAME reason
//              | F now | Q path date encoding user_agent(text) json(text)
//              | A status drop retry_after body | Z uploaded last_success throttled error
// amateur.tsv V name version | A FRAMEX has(bool) callsign(text)
//              | P STATION rx_has rx_lat rx_lon rx_alt now FRAMEX entry
//              | G STATION now FRAMEX reason
// sync_amateur.tsv   sync.tsv with FRAMEX in T rows and a third N column,
//              the Amateur policy ("*" | "none" | comma list); a flush (F)
//              is followed by up to two Q/A pairs, one per destination
// listener.tsv N name | C STATION | X has lat lon alt observed_ms | S serial type
//              | K now outcome(S/T:<ms>/E/W/K) ("-" | lat lon alt mobile observed)
//              | D STATION now lat lon alt mobile observed doc("-" = no request)
#pragma once

#include "sonde_app/sondehub.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

namespace sondehub_vec {

using sonde_app::sondehub::Frame;
using sonde_app::sondehub::ListenerSource;
using sonde_app::sondehub::SondeType;
using sonde_app::sondehub::Station;

inline std::vector<std::string> split_tabs(const std::string& s) {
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

inline std::string text(const std::string& v) {
    if (v == "~") return std::string();
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] == '%' && i + 2 < v.size()) {
            const std::string hex = v.substr(i + 1, 2);
            out.push_back(static_cast<char>(strtol(hex.c_str(), nullptr, 16)));
            i += 2;
        } else {
            out.push_back(v[i]);
        }
    }
    return out;
}

inline double f64(const std::string& h) {
    const uint64_t bits = strtoull(h.c_str(), nullptr, 16);
    double d;
    memcpy(&d, &bits, sizeof d);
    return d;
}

inline float f32(const std::string& h) {
    const uint32_t bits = static_cast<uint32_t>(strtoul(h.c_str(), nullptr, 16));
    float f;
    memcpy(&f, &bits, sizeof f);
    return f;
}

inline int64_t i64(const std::string& v) { return strtoll(v.c_str(), nullptr, 10); }

constexpr size_t kFrameCols = 23;
constexpr size_t kStationCols = 11;

// Parses a FRAME starting at column `at`. False on a malformed record.
inline bool parse_frame(const std::vector<std::string>& c, size_t at, Frame* f) {
    if (c.size() < at + kFrameCols) return false;
    *f = Frame{};
    if (!sonde_app::sondehub::type_from_name(c[at].c_str(), &f->type)) return false;
    const std::string serial = text(c[at + 1]);
    const std::string subtype = text(c[at + 2]);
    if (serial.size() >= sizeof f->serial || subtype.size() >= sizeof f->subtype) return false;
    sonde_app::sondehub::set_text(f->serial, serial.c_str());
    sonde_app::sondehub::set_text(f->subtype, subtype.c_str());
    f->crc_ok = c[at + 3] == "1";
    f->serial_confirmed = c[at + 4] == "1";
    f->position_epoch_complete = c[at + 5] == "1";
    f->sonde_utc_ms = i64(c[at + 6]);
    f->rx_utc_ms = i64(c[at + 7]);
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
    f->sats = static_cast<int32_t>(i64(c[at + 18]));
    f->frame_counter = i64(c[at + 19]);
    f->freq_hz = i64(c[at + 20]);
    f->snr_db = f32(c[at + 21]);
    if (c[at + 22] != "-") {
        f->has_burst_timer = true;
        f->burst_timer = f64(c[at + 22]);
    }
    return true;
}

constexpr size_t kFrameXCols = 29;

// Parses a FRAMEX starting at column `at`. False on a malformed record, and
// for an identity that does not fit a Frame (the exporter keeps them short).
inline bool parse_frame_x(const std::vector<std::string>& c, size_t at, Frame* f) {
    if (c.size() < at + kFrameXCols || !parse_frame(c, at, f)) return false;
    const size_t x = at + kFrameCols;
    f->has_payload_id = c[x] == "1";
    f->payload_id = static_cast<int32_t>(i64(c[x + 1]));
    f->has_payload_callsign = c[x + 2] == "1";
    const std::string callsign = text(c[x + 3]);
    if (callsign.size() >= sizeof f->payload_callsign) return false;
    sonde_app::sondehub::set_text(f->payload_callsign, callsign.c_str());
    f->baud_rate = static_cast<int32_t>(i64(c[x + 4]));
    // A string that is not usable hex leaves the frame without a source,
    // which is what the Kotlin source policies make of it.
    sonde_app::sondehub::set_amateur_source_hex(f, text(c[x + 5]).c_str());
    return true;
}

inline bool parse_station(const std::vector<std::string>& c, size_t at, Station* s) {
    if (c.size() < at + kStationCols) return false;
    *s = Station{};
    s->upload_enabled = c[at] == "1";
    s->listener_enabled = c[at + 1] == "1";
    s->chase_enabled = c[at + 2] == "1";
    const std::string call = text(c[at + 3]);
    const std::string radio = text(c[at + 4]);
    const std::string ant = text(c[at + 5]);
    const std::string mail = text(c[at + 6]);
    if (call.size() >= sizeof s->callsign || radio.size() >= sizeof s->radio ||
        ant.size() >= sizeof s->antenna || mail.size() >= sizeof s->contact_email) {
        return false;
    }
    sonde_app::sondehub::set_text(s->callsign, call.c_str());
    sonde_app::sondehub::set_text(s->radio, radio.c_str());
    sonde_app::sondehub::set_text(s->antenna, ant.c_str());
    sonde_app::sondehub::set_text(s->contact_email, mail.c_str());
    s->listener_source = c[at + 7] == "M" ? ListenerSource::Manual : ListenerSource::Gps;
    s->manual_lat = f64(c[at + 8]);
    s->manual_lon = f64(c[at + 9]);
    s->manual_alt = f64(c[at + 10]);
    return true;
}

// Reads every non-comment line of an unpacked vector file.
inline bool read_lines(const char* path, std::vector<std::string>* lines) {
    FILE* f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "cannot open %s\n", path);
        return false;
    }
    std::string cur;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
        for (size_t i = 0; i < n; ++i) {
            if (buf[i] == '\n') {
                if (!cur.empty() && cur[0] != '#') lines->push_back(cur);
                cur.clear();
            } else {
                cur.push_back(buf[i]);
            }
        }
    }
    if (!cur.empty() && cur[0] != '#') lines->push_back(cur);
    fclose(f);
    return true;
}

// The vector directory: argv[1] when given, else SONDEHUB_VECTOR_DIR.
inline std::string vector_path(int argc, char** argv, const char* file) {
    std::string dir;
    if (argc > 1) {
        dir = argv[1];
    } else {
#ifdef SONDEHUB_VECTOR_DIR
        dir = SONDEHUB_VECTOR_DIR;
#endif
    }
    return dir + "/" + file;
}

}  // namespace sondehub_vec

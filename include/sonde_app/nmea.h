// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: written from the public NMEA 0183 sentence layouts (GGA, RMC,
// GSA, VTG, GSV; checksum = XOR of the characters between '$' and '*').
//
// Incremental NMEA 0183 parser: feed raw UART bytes in any chunking; complete,
// checksum-valid sentences update one aggregated Fix. No heap, no locale, no
// strtod; robust to garbage, truncation and over-long lines.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace sonde_app::nmea {

enum class Talker : uint8_t {
    Unknown = 0,
    GP,  // GPS
    GN,  // combined GNSS
    GL,  // GLONASS
    GA,  // Galileo
    GB,  // BeiDou (NMEA 4.11)
    BD,  // BeiDou (legacy)
    kCount,
};

// Sentence types seen (Fix::updated bits).
enum SentenceBit : uint32_t {
    kGGA = 1u << 0,
    kRMC = 1u << 1,
    kGSA = 1u << 2,
    kVTG = 1u << 3,
    kGSV = 1u << 4,
};

struct Fix {
    // Position: valid while the latest GGA (quality > 0) or RMC (status A,
    // mode not N) says so. lat/lon/alt keep the last valid values.
    bool valid = false;
    double lat_deg = 0;         // NaN until the first valid position
    double lon_deg = 0;
    float alt_msl_m = 0;        // GGA altitude above mean sea level, NaN = absent
    float geoid_sep_m = 0;      // GGA geoid separation, NaN = absent
    float speed_mps = 0;        // RMC/VTG ground speed, NaN = absent
    float course_deg = 0;       // RMC/VTG course over ground (true), NaN = absent
    bool course_valid = false;  // the latest speed/course sentence carried a course
    float hdop = 0, pdop = 0, vdop = 0;  // NaN = absent
    uint8_t fix_quality = 0;    // GGA: 0 invalid, 1 GPS, 2 DGPS, 4 RTK, 6 dead reckoning...
    uint8_t fix_type = 0;       // GSA: 0 unknown, 1 none, 2 2D, 3 3D
    uint8_t sats_used = 0;      // GGA satellites used
    uint8_t sats_in_view[static_cast<int>(Talker::kCount)] = {0};  // GSV per talker
    int32_t time_of_day_ms = -1;  // UTC ms since midnight from the latest GGA/RMC
    int32_t date = 0;             // yyyymmdd from RMC, 0 = unknown
    int64_t utc_ms = 0;           // Unix ms from RMC date+time, 0 = unknown
    char mode = 0;                // RMC/VTG mode indicator (A/D/E/F/M/N/P/R/S), 0 = absent
    uint32_t updated = 0;         // SentenceBit mask of sentence types ever applied
    uint32_t position_seq = 0;    // increments whenever a valid position is applied

    Fix();
    // Total satellites in view across constellations (GN is never counted
    // twice: receivers send GSV per constellation).
    int total_in_view() const;
};

struct Stats {
    uint32_t sentences = 0;        // checksum-valid sentences
    uint32_t applied = 0;          // ...that parsed and updated the fix
    uint32_t checksum_errors = 0;
    uint32_t missing_checksum = 0;
    uint32_t parse_errors = 0;     // checksum OK but malformed field
    uint32_t overflows = 0;        // line longer than kMaxLine
    uint32_t unknown = 0;          // valid but unhandled sentence type (ZDA, TXT...)
    uint32_t by_type[5] = {0};     // GGA, RMC, GSA, VTG, GSV applied
};

class Parser {
public:
    // NMEA allows 82 characters; some receivers exceed it with extended
    // fields, so allow a little more and discard anything longer.
    static constexpr size_t kMaxLine = 120;

    Parser() = default;
    // Feed bytes; returns how many sentences were applied to the fix.
    int feed(const uint8_t* data, size_t n);
    // Feed one byte; true when it completed a sentence that was applied.
    bool feed_byte(uint8_t c);
    // Parse one complete sentence ("$...*hh", without CR/LF) directly.
    bool parse_sentence(const char* s, size_t len);
    const Fix& fix() const { return fix_; }
    const Stats& stats() const { return stats_; }
    void reset();
    // Mark the position stale (e.g. no sentences for 5 s) without losing the
    // last coordinates.
    void invalidate() { fix_.valid = false; }

private:
    bool apply(const char* body, size_t len);

    char line_[kMaxLine + 1] = {0};
    size_t len_ = 0;
    bool in_line_ = false;
    Fix fix_{};
    Stats stats_{};
};

// Talker for a two-character id ("GP", "GN", ...), Unknown otherwise.
Talker talker_from(const char* two);
// Days since 1970-01-01 for a proleptic Gregorian date.
int64_t days_from_civil(int y, unsigned m, unsigned d);

}  // namespace sonde_app::nmea

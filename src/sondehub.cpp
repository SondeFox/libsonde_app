// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: written from the behaviour of the SondeFox apps' Kotlin
// SondeHubClient.telemetryUploadIssue, SondeHubSync.uploadSkipReason /
// uploadDedupKey and the type tables in SondeHubClient.
#include "sonde_app/sondehub.h"

#include "sonde_app/geo.h"
#include "amateur_packets.h"  // libsonde/src (LIBSONDE_DIR in CMakeLists.txt)
#include "sondehub_detail.h"
#include "util.h"

#include <math.h>
#include <string.h>

namespace sonde_app::sondehub {

const char kReasonCrcFailed[] = "crc_failed";
const char kReasonNonSondeType[] = "non_sonde_type";
const char kReasonBlankSerial[] = "blank_serial";
const char kReasonSerialUnconfirmed[] = "serial_unconfirmed";
const char kReasonInvalidNetworkSerial[] = "invalid_network_serial";
const char kReasonNoGpsFix[] = "no_gps_fix";
const char kReasonPositionEpochTorn[] = "position_epoch_torn";
const char kReasonNoReceiveTime[] = "no_receive_time";
const char kReasonFutureReceiveTime[] = "future_receive_time";
const char kReasonStaleReceiveTime[] = "stale_receive_time";
const char kReasonNoSondeTime[] = "no_sonde_time";
const char kReasonUploadDisabled[] = "upload_disabled";
const char kReasonBlankCallsign[] = "blank_callsign";
const char kReasonDuplicateFrame[] = "duplicate_frame";
const char kReasonClientPolicyBlocked[] = "client_policy_blocked";
const char kReasonSyntheticFrame[] = "synthetic_frame";

namespace {

struct TypeInfo {
    const char* name;        // Kotlin enum name
    const char* short_name;  // SondeType.shortName
    const char* manufacturer;
    const char* tag;
};

// Indexed by SondeType.
constexpr TypeInfo kTypes[kSondeTypeCount] = {
    {"Unknown", "?", "Unknown", "Unknown"},
    {"RS41", "RS41", "Vaisala", "RS41"},
    {"RS92", "RS92", "Vaisala", "RS41"},  // no RS92 enum server-side; never transmitted
    {"DFM", "DFM", "Graw", "DFM"},
    {"DFM06", "DFM06", "Graw", "DFM"},
    {"DFM09", "DFM09", "Graw", "DFM"},
    {"DFM17", "DFM17", "Graw", "DFM"},
    {"M10", "M10", "Meteomodem", "M10"},
    {"M20", "M20", "Meteomodem", "M20"},
    {"IMET", "iMet", "Unknown", "Unknown"},
    {"IMET1", "iMet-1", "Intermet Systems", "iMet-1"},
    {"IMET4", "iMet-4", "Intermet Systems", "iMet-4"},
    {"IMET54", "iMet-54", "Intermet Systems", "iMet-54"},
    {"LMS6", "LMS6", "Lockheed Martin", "LMS6-400"},
    {"MEISEI", "Meisei", "Unknown", "Unknown"},
    {"MRZ", "MRZ", "Meteo-Radiy", "MRZ"},
    {"MTS01", "MTS01", "Meteosis", "MTS01"},
    {"APRS", "APRS", "Unknown", "Unknown"},
    {"MESHTASTIC", "Mesh", "Unknown", "Unknown"},
    {"C50", "C50", "Unknown", "Unknown"},
    {"WSPR", "WSPR", "Unknown", "Unknown"},
    {"HORUS_V1", "HorusV1", "Unknown", "Unknown"},
    {"HORUS_V2", "HorusV2", "Unknown", "Unknown"},
    {"HORUS_V3", "HorusV3", "Unknown", "Unknown"},
    {"OPENSTRATOKIT", "openSTRATOkit", "Unknown", "Unknown"},
};

const TypeInfo& info(SondeType t) {
    const unsigned i = static_cast<uint8_t>(t);
    return kTypes[i < static_cast<unsigned>(kSondeTypeCount) ? i : 0];
}

constexpr uint32_t kUploadableMask =
    type_bit(SondeType::RS41) | type_bit(SondeType::RS92) | type_bit(SondeType::DFM) |
    type_bit(SondeType::DFM06) | type_bit(SondeType::DFM09) | type_bit(SondeType::DFM17) |
    type_bit(SondeType::M10) | type_bit(SondeType::M20) | type_bit(SondeType::IMET1) |
    type_bit(SondeType::IMET4) | type_bit(SondeType::IMET54) | type_bit(SondeType::LMS6) |
    type_bit(SondeType::MEISEI) | type_bit(SondeType::MRZ) | type_bit(SondeType::MTS01);

constexpr uint32_t kTransmittableMask =
    type_bit(SondeType::RS41) | type_bit(SondeType::DFM) | type_bit(SondeType::DFM06) |
    type_bit(SondeType::DFM09) | type_bit(SondeType::DFM17) | type_bit(SondeType::M10) |
    type_bit(SondeType::M20) | type_bit(SondeType::IMET1) | type_bit(SondeType::IMET4) |
    type_bit(SondeType::IMET54) | type_bit(SondeType::MRZ) | type_bit(SondeType::MTS01);

constexpr uint32_t kTransmittableAmateurMask =
    type_bit(SondeType::HORUS_V1) | type_bit(SondeType::HORUS_V2) |
    type_bit(SondeType::HORUS_V3) | type_bit(SondeType::OPENSTRATOKIT);

bool is_upper_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'); }

// Strict local iMet identity: "IMET-" + 8 uppercase hex digits.
bool imet_local_suffix(const char* s, const char** suffix) {
    if (strncmp(s, "IMET-", 5) != 0) return false;
    for (int i = 0; i < 8; ++i) {
        if (!is_upper_hex(s[5 + i])) return false;
    }
    if (s[13] != '\0') return false;
    *suffix = s + 5;
    return true;
}

}  // namespace

const char* type_name(SondeType t) { return info(t).name; }
const char* short_name(SondeType t) { return info(t).short_name; }
const char* manufacturer(SondeType t) { return info(t).manufacturer; }
const char* type_tag(SondeType t) { return info(t).tag; }

bool type_from_name(const char* name, SondeType* out) {
    if (!name) return false;
    for (int i = 0; i < kSondeTypeCount; ++i) {
        if (strcmp(kTypes[i].name, name) == 0) {
            *out = static_cast<SondeType>(i);
            return true;
        }
    }
    return false;
}

SondeType type_from_libsonde(uint8_t v) {
    switch (v) {
        case 1: return SondeType::RS41;
        case 2: return SondeType::RS92;
        case 3: return SondeType::DFM06;
        case 4: return SondeType::DFM09;
        case 5: return SondeType::DFM17;
        case 6: return SondeType::M10;
        case 7: return SondeType::M20;
        case 8: return SondeType::IMET4;
        case 9: return SondeType::IMET54;
        case 10: return SondeType::LMS6;
        case 11: return SondeType::MEISEI;
        case 12: return SondeType::MRZ;
        case 13: return SondeType::MTS01;
        case 14: return SondeType::DFM;
        // The AFSK lanes: iMet with its model pending or identity
        // quarantined (never uploadable), iMet-1, SRS-C50.
        case 15: return SondeType::IMET;
        case 16: return SondeType::IMET1;
        case 17: return SondeType::C50;
        case 18: return SondeType::HORUS_V1;
        case 19: return SondeType::HORUS_V2;
        case 20: return SondeType::HORUS_V3;
        case 21: return SondeType::OPENSTRATOKIT;
        default: return SondeType::Unknown;
    }
}

bool is_horus(SondeType t) {
    return t == SondeType::HORUS_V1 || t == SondeType::HORUS_V2 || t == SondeType::HORUS_V3;
}

bool is_amateur(SondeType t) { return is_horus(t) || t == SondeType::OPENSTRATOKIT; }

bool is_dfm_family(SondeType t) {
    return t == SondeType::DFM || t == SondeType::DFM06 || t == SondeType::DFM09 ||
           t == SondeType::DFM17;
}

bool frame_is_gps_seconds(SondeType t) {
    return is_dfm_family(t) || t == SondeType::M10 || t == SondeType::M20;
}

bool uploadable_type(SondeType t) {
    return static_cast<uint8_t>(t) < kSondeTypeCount && (kUploadableMask & type_bit(t)) != 0;
}

uint32_t transmittable_mask() { return kTransmittableMask; }
uint32_t transmittable_amateur_mask() { return kTransmittableAmateurMask; }

Endpoint telemetry_endpoint(SondeType t) {
    return static_cast<uint8_t>(t) < kSondeTypeCount && (kTransmittableAmateurMask & type_bit(t))
               ? Endpoint::Amateur
               : Endpoint::Sondes;
}

const char* endpoint_name(Endpoint e) { return e == Endpoint::Amateur ? "amateur" : "sondes"; }

const char* amateur_modulation(SondeType t) {
    if (is_horus(t)) return "Horus Binary";
    return t == SondeType::OPENSTRATOKIT ? "RTTY" : nullptr;
}

bool set_amateur_source_hex(Frame* f, const char* hex) {
    f->source_len = 0;
    if (!hex) return false;
    const size_t n = ::sonde_app::detail::bounded_strlen(hex, 2 * kAmateurSourceMax + 1);
    if (n == 0 || (n & 1) != 0 || n > 2 * kAmateurSourceMax) return false;
    for (size_t i = 0; i < n / 2; ++i) {
        const int high = sonde_amateur::hexDigit(hex[2 * i]);
        const int low = sonde_amateur::hexDigit(hex[2 * i + 1]);
        if (high < 0 || low < 0) return false;
        f->source[i] = static_cast<uint8_t>((high << 4) | low);
    }
    f->source_len = static_cast<uint16_t>(n / 2);
    return true;
}

bool set_amateur_fields(Frame* f, const char* payload_callsign, int32_t payload_id,
                        int32_t baud_rate, const char* raw_frame_hex) {
    f->has_payload_id = false;
    f->has_payload_callsign = false;
    f->payload_id = 0;
    f->payload_callsign[0] = '\0';
    f->baud_rate = 0;
    f->source_len = 0;
    if (!is_amateur(f->type)) return false;
    const size_t n = payload_callsign ? strlen(payload_callsign) : 0;
    if (n >= kSerialMax) return false;
    if (is_horus(f->type)) {
        // The Kotlin frame carries horusBaudRate for Horus only.
        f->baud_rate = baud_rate;
        if (f->type != SondeType::HORUS_V3 && payload_id >= 0) {
            f->has_payload_id = true;
            f->payload_id = payload_id;
        }
        if (n > 0) {
            f->has_payload_callsign = true;
            set_text(f->payload_callsign, payload_callsign);
        }
    }
    if (n > 0) set_text(f->serial, payload_callsign);
    return set_amateur_source_hex(f, raw_frame_hex);
}

namespace {

// HorusSourcePolicy.v3Packet.
bool v3_source(const Frame& f, sonde_amateur::HorusV3* out) {
    return f.type == SondeType::HORUS_V3 &&
           sonde_amateur::horusV3Decode(f.source, f.source_len, out);
}

// The stamped UTC must carry exactly the source's transmitted time of day.
bool time_of_day_matches(int64_t sonde_utc_ms, int time_of_day) {
    return (sonde_utc_ms % 86400000LL) / 1000 == static_cast<int64_t>(time_of_day);
}

}  // namespace

namespace detail {

// OpenStratoKitSourcePolicy.packet: printable ASCII only, then the parser.
bool rtty_source(const Frame& f, sonde_amateur::OpenStratoKit* out) {
    if (f.type != SondeType::OPENSTRATOKIT || f.source_len == 0) return false;
    for (size_t i = 0; i < f.source_len; ++i) {
        if (f.source[i] < 0x20 || f.source[i] > 0x7E) return false;
    }
    return sonde_amateur::openStratoKitParse(reinterpret_cast<const char*>(f.source),
                                             f.source_len, out);
}

bool horus_v3_source(const Frame& f, sonde_amateur::HorusV3* out) { return v3_source(f, out); }

}  // namespace detail

bool amateur_payload_callsign(const Frame& f, char* out, size_t cap) {
    if (cap) out[0] = '\0';
    const char* result = nullptr;
    sonde_amateur::OpenStratoKit kit;
    sonde_amateur::HorusV3 v3;
    if (f.type == SondeType::OPENSTRATOKIT) {
        if (f.has_payload_id || f.has_payload_callsign) return false;
        if (!detail::rtty_source(f, &kit)) return false;
        if (strncmp(kit.callsign, f.serial, kSerialMax) != 0 || strlen(kit.callsign) >= kSerialMax) {
            return false;
        }
        // The firmware's unedited default identifies nobody (any case).
        static const char kDefault[] = "N0CALL";
        bool is_default = strlen(kit.callsign) == sizeof(kDefault) - 1;
        for (size_t i = 0; is_default && i < sizeof(kDefault) - 1; ++i) {
            const char c = kit.callsign[i];
            const char upper = (c >= 'a' && c <= 'z') ? static_cast<char>(c - 32) : c;
            if (upper != kDefault[i]) is_default = false;
        }
        if (is_default) return false;
        result = kit.callsign;
    } else {
        if (!f.has_payload_callsign ||
            strncmp(f.payload_callsign, f.serial, kSerialMax) != 0) {
            return false;
        }
        const size_t n = ::sonde_app::detail::bounded_strlen(f.payload_callsign, kSerialMax);
        switch (f.type) {
            case SondeType::HORUS_V1:
                if (!f.has_payload_id || f.payload_id < 0 || f.payload_id > 255) return false;
                if (!sonde_amateur::validCallsign(f.payload_callsign, n)) return false;
                result = f.payload_callsign;
                break;
            case SondeType::HORUS_V2:
                if (!f.has_payload_id || f.payload_id < 0 || f.payload_id > 65535) return false;
                if (!sonde_amateur::validCallsign(f.payload_callsign, n)) return false;
                result = f.payload_callsign;
                break;
            case SondeType::HORUS_V3:
                if (!v3_source(f, &v3) || !v3.upload_allowed || f.has_payload_id) return false;
                if (strcmp(v3.callsign, f.payload_callsign) != 0) return false;
                result = v3.callsign;
                break;
            default:
                return false;
        }
    }
    const size_t n = strlen(result);
    if (n + 1 > cap) return false;
    memcpy(out, result, n + 1);
    return true;
}

void set_text(char* field, size_t cap, const char* s) {
    if (cap == 0) return;
    size_t n = s ? ::sonde_app::detail::bounded_strlen(s, cap - 1) : 0;
    if (n) memcpy(field, s, n);
    field[n] = '\0';
}

Station defaults_p4() {
    Station s;
    set_text(s.radio, kDefaultRadio);
    set_text(s.antenna, kDefaultAntenna);
    s.manual_lat = NAN;
    s.manual_lon = NAN;
    s.manual_alt = 0.0;
    return s;
}

const char* receiver_name(Receiver r) {
    switch (r) {
        case Receiver::Station: return "station";
        case Receiver::Cc1101: return "cc1101";
    }
    return "?";
}

// An entry names the receiver that
// decoded it. The station's strings for its own radio (the phones' entry);
// the chip, and no antenna, for the keyboard CC1101.
const char* entry_radio(const Station& s, Receiver r) {
    return r == Receiver::Cc1101 ? kRadioCc1101 : s.radio;
}

const char* entry_antenna(const Station& s, Receiver r) {
    return r == Receiver::Cc1101 ? "" : s.antenna;
}

bool callsign_valid(const char* c) {
    if (!c) return false;
    const size_t n = ::sonde_app::detail::bounded_strlen(c, kCallsignMax);
    if (n == 0 || n >= kCallsignMax) return false;
    for (size_t i = 0; i < n; ++i) {
        const unsigned char ch = static_cast<unsigned char>(c[i]);
        if (ch < 0x20 || ch > 0x7E) return false;
    }
    return !is_blank(c, n);
}

bool set_upload_enabled(Station* s, bool enabled) {
    if (enabled && !callsign_valid(s->callsign)) {
        s->upload_enabled = false;
        return false;
    }
    s->upload_enabled = enabled;
    return true;
}

bool enforce_callsign_rule(Station* s) {
    if (callsign_valid(s->callsign)) return false;
    const bool any = s->upload_enabled || s->listener_enabled || s->chase_enabled;
    s->upload_enabled = s->listener_enabled = s->chase_enabled = false;
    return any;
}

namespace {

// Parses one decimal component; *len = digits consumed (0 = none).
bool semver_component(const char* p, size_t* len) {
    size_t n = 0;
    while (p[n] >= '0' && p[n] <= '9') ++n;
    if (n == 0 || n > 9) return false;
    if (n > 1 && p[0] == '0') return false;  // semver: no leading zeros
    *len = n;
    return true;
}

// Length of a MAJOR.MINOR.PATCH run at p, or 0.
size_t semver_run(const char* p) {
    size_t total = 0;
    for (int part = 0; part < 3; ++part) {
        size_t n = 0;
        if (!semver_component(p + total, &n)) return 0;
        total += n;
        if (part < 2) {
            if (p[total] != '.') return 0;
            ++total;
        }
    }
    return total;
}

}  // namespace

bool semver_valid(const char* v) {
    if (!v) return false;
    const size_t n = semver_run(v);
    return n > 0 && v[n] == '\0';
}

bool semver_from_describe(const char* d, char* out, size_t cap) {
    if (cap) out[0] = '\0';
    if (!d) return false;
    // A version string may carry the "tdp4-" prefix twice
    // ("tdp4-tdp4-v..."): skip one doubled prefix, no more.
    static const char kPrefix[] = "tdp4-";
    static const char kTag[] = "tdp4-v";
    const size_t np = sizeof kPrefix - 1, nt = sizeof kTag - 1;
    if (strncmp(d, kPrefix, np) == 0 && strncmp(d + np, kTag, nt) == 0) d += np;
    if (strncmp(d, kTag, nt) != 0) return false;
    d += nt;
    // Exactly the tag: a later commit ("-3-gabc1234"), a dirty tree
    // ("-dirty") or any other suffix is not that release.
    const size_t n = semver_run(d);
    if (n == 0 || d[n] != '\0' || n + 1 > cap) return false;
    memcpy(out, d, n + 1);
    return true;
}

bool make_identity_p4(const char* version, Identity* out) {
    *out = Identity{};
    set_text(out->software_name, kSoftwareNameP4);
    if (!semver_valid(version)) return false;
    set_text(out->software_version, version);
    return true;
}

// ------------------------------------------------------------- the gate --

bool is_blank(const char* s) { return is_blank(s, s ? strlen(s) : 0); }

bool is_blank(const char* s, size_t len) {
    size_t i = 0;
    while (i < len) {
        uint32_t cp = 0;
        const size_t n = detail::utf8_decode(s + i, len - i, &cp);
        if (n == 0) return false;  // malformed: a replacement char, not blank
        if (!detail::kotlin_whitespace(cp)) return false;
        i += n;
    }
    return true;
}

bool network_serial(SondeType type, const char* local, char* out, size_t cap) {
    if (cap) out[0] = '\0';
    const char* src = nullptr;
    switch (type) {
        case SondeType::IMET:
            return false;
        case SondeType::IMET1:
        case SondeType::IMET4: {
            const char* suffix = nullptr;
            if (!imet_local_suffix(local, &suffix)) return false;
            src = suffix;
            break;
        }
        default:
            if (is_blank(local)) return false;
            src = local;
            break;
    }
    const size_t n = strlen(src);
    if (n + 1 > cap) return false;
    memcpy(out, src, n + 1);
    return true;
}

bool position_valid(double lat, double lon) { return geo::position_valid(lat, lon); }

bool is_plausible_sonde_time(int64_t sonde_ms, int64_t rx_ms) {
    if (sonde_ms <= 0) return false;
    const int64_t d = detail::wsub(rx_ms, sonde_ms);
    return d >= -kMaxSondeClockLeadMs && d <= kMaxSondeClockLagMs;
}

bool is_recent_observation(int64_t observed_ms, int64_t now_ms) {
    return observed_ms > 0 && observed_ms <= detail::wadd(now_ms, kMaxObservationLeadMs) &&
           observed_ms >= detail::wsub(now_ms, kMaxLiveUploadAgeMs);
}

int64_t gps_frame_seconds(int64_t datetime_ms) {
    return detail::wsub(detail::floor_div(detail::wadd(datetime_ms, 500), 1000),
                        kGpsEpochUnixSeconds);
}

int64_t upload_dedup_key(const Frame& f) {
    if (!frame_is_gps_seconds(f.type)) return f.frame_counter;
    const int64_t dt = is_plausible_sonde_time(f.sonde_utc_ms, f.rx_utc_ms) ? f.sonde_utc_ms
                                                                            : f.rx_utc_ms;
    return gps_frame_seconds(dt);
}

Issue telemetry_upload_issue(const Frame& f, int64_t now_ms) {
    if (!f.crc_ok) return Issue::CrcFailed;
    if (!uploadable_type(f.type) && !is_amateur(f.type)) return Issue::NonSondeType;
    if (is_blank(f.serial)) return Issue::BlankSerial;
    if (!f.serial_confirmed) return Issue::SerialUnconfirmed;
    char ns[kSerialMax];
    if (is_amateur(f.type)) {
        // The payload callsign, from the frame's own metadata or original.
        if (!amateur_payload_callsign(f, ns, sizeof ns)) return Issue::InvalidNetworkSerial;
    } else if (!network_serial(f.type, f.serial, ns, sizeof ns)) {
        return Issue::InvalidNetworkSerial;
    }
    if (f.type == SondeType::OPENSTRATOKIT) {
        // Uploaded values come from the sentence, so the fix is judged there
        // too. It has no fix flag; a 3D fix needs at least four satellites,
        // which also keeps a lost fix's last position from being repeated.
        sonde_amateur::OpenStratoKit kit;
        if (!detail::rtty_source(f, &kit)) return Issue::InvalidNetworkSerial;
        if (!position_valid(kit.latitude_deg, kit.longitude_deg) ||
            (kit.satellites < 0 ? 0 : kit.satellites) < kMinRttySatellites) {
            return Issue::NoGpsFix;
        }
        // Only the sentence's own time of day may date it.
        if (f.sonde_utc_ms <= 0 || !time_of_day_matches(f.sonde_utc_ms, kit.timeOfDaySeconds())) {
            return Issue::NoSondeTime;
        }
    }
    if (f.type == SondeType::HORUS_V3) {
        sonde_amateur::HorusV3 v3;
        if (!v3_source(f, &v3)) return Issue::InvalidNetworkSerial;
        if (!v3.has_position || !v3.has_altitude) return Issue::NoGpsFix;
        if (v3.time_of_day < 0 || v3.time_of_day > 86399 || f.sonde_utc_ms <= 0 ||
            !time_of_day_matches(f.sonde_utc_ms, v3.time_of_day)) {
            return Issue::NoSondeTime;
        }
    }
    if (!position_valid(f.lat_deg, f.lon_deg) || !isfinite(f.alt_m)) return Issue::NoGpsFix;
    if (!f.position_epoch_complete) return Issue::PositionEpochTorn;
    if (f.rx_utc_ms <= 0) return Issue::NoReceiveTime;
    if (f.rx_utc_ms > detail::wadd(now_ms, kMaxObservationLeadMs)) return Issue::FutureReceiveTime;
    if (f.rx_utc_ms < detail::wsub(now_ms, kMaxLiveUploadAgeMs)) return Issue::StaleReceiveTime;
    if (!is_plausible_sonde_time(f.sonde_utc_ms, f.rx_utc_ms)) return Issue::NoSondeTime;
    return Issue::None;
}

const char* issue_reason(Issue issue) {
    switch (issue) {
        case Issue::None: return nullptr;
        case Issue::CrcFailed: return kReasonCrcFailed;
        case Issue::NonSondeType: return kReasonNonSondeType;
        case Issue::BlankSerial: return kReasonBlankSerial;
        case Issue::SerialUnconfirmed: return kReasonSerialUnconfirmed;
        case Issue::InvalidNetworkSerial: return kReasonInvalidNetworkSerial;
        case Issue::NoGpsFix: return kReasonNoGpsFix;
        case Issue::PositionEpochTorn: return kReasonPositionEpochTorn;
        case Issue::NoReceiveTime: return kReasonNoReceiveTime;
        case Issue::FutureReceiveTime: return kReasonFutureReceiveTime;
        case Issue::StaleReceiveTime: return kReasonStaleReceiveTime;
        case Issue::NoSondeTime: return kReasonNoSondeTime;
    }
    return nullptr;
}

const char* skip_reason(const Station& s, const Frame& f, int64_t now_ms) {
    const Issue issue = telemetry_upload_issue(f, now_ms);
    if (issue != Issue::None) return issue_reason(issue);
    if (!s.upload_enabled) return kReasonUploadDisabled;
    if (is_blank(s.callsign)) return kReasonBlankCallsign;
    return nullptr;
}

bool listener_upload_allowed(const Station& s, double lat, double lon, double alt,
                             int64_t observed_ms, int64_t now_ms) {
    if (!s.listener_enabled && !s.chase_enabled) return false;
    if (is_blank(s.callsign)) return false;
    if (!position_valid(lat, lon) || !isfinite(alt)) return false;
    return is_recent_observation(observed_ms, now_ms);
}

}  // namespace sonde_app::sondehub

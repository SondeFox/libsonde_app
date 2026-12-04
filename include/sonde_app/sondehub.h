// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: written from the behaviour of the SondeFox apps' Kotlin upload path
// (SondeHubClient and SondeHubSync; first-party, not part of this repository)
// and the SondeHub telemetry format. Byte parity is proven against golden
// vectors exported from that Kotlin (testdata/golden/sondehub). See
// PROVENANCE.md.
//
// SondeHub telemetry: the per-frame admission gate, the number/time
// formatting the payload uses, and the JSON builders for one telemetry entry
// and for the listener (station) document. Portable C++17: no IDF headers, no
// heap, no exceptions. All functions are pure and thread-safe.
//
// Deliberate deviations from the Kotlin:
//  - json_string() also escapes U+0000..U+001F as \u00XX (the Kotlin q()
//    escapes only '\' and '"'); identical for every printable input.
//  - Amateur telemetry (Horus Binary, openSTRATOkit RTTY): built and gated
//    like the Kotlin, from the
//    checksum-protected original a frame carries (Frame::source). A frame's
//    identity is limited by kSerialMax: a payload callsign of 24..64
//    characters, which the Kotlin can upload, has no Frame and stays local.
//    The Kotlin keeps the original as a hex string and accepts any Unicode
//    digit in it; here it is bytes (set_amateur_source_hex(): ASCII hex).
//  - Strings are UTF-8 byte strings; Kotlin's Unicode whitespace set is
//    applied to decoded code points, so isBlank() parity holds for UTF-8.
//  - Two receivers (T-Display-P4): a
//    frame carries the receiver that decoded it (Frame::receiver). An entry
//    from the keyboard CC1101 names that chip as uploader_radio and carries
//    no uploader_antenna; an entry from the station's own radio is byte for
//    byte the Kotlin entry (the phones have one receiver, so their
//    uploader_radio is the station setting on every entry).
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace sonde_app::sondehub {

// ------------------------------------------------------------ sonde types --

// Mirrors the Kotlin SondeType enum (same order, same names).
enum class SondeType : uint8_t {
    Unknown = 0,
    RS41,
    RS92,
    DFM,
    DFM06,
    DFM09,
    DFM17,
    M10,
    M20,
    IMET,   // iMet, model pending: never uploadable
    IMET1,
    IMET4,
    IMET54,
    LMS6,
    MEISEI,
    MRZ,
    MTS01,
    APRS,
    MESHTASTIC,
    C50,
    WSPR,
    HORUS_V1,
    HORUS_V2,
    HORUS_V3,
    OPENSTRATOKIT,
};
constexpr int kSondeTypeCount = 25;

// Kotlin enum name ("RS41", "HORUS_V3", ...); "Unknown" for out-of-range.
const char* type_name(SondeType t);
// Inverse of type_name(); false for an unknown name.
bool type_from_name(const char* name, SondeType* out);
// sonde.h sonde_type (the libsonde C ABI value) -> SondeType.
// RS41, RS92, DFM06/09/17, M10, M20, IMET4, IMET54, LMS6, Meisei, MRZ, MTS01,
// generic DFM, and the Amateur types (SONDE_TYPE_HORUS_V1 / _V2 / _V3 = 18,
// 19, 20 and SONDE_TYPE_OPENSTRATOKIT = 21) map 1:1; anything else is
// Unknown.
SondeType type_from_libsonde(uint8_t sonde_type);

constexpr uint32_t type_bit(SondeType t) { return 1u << static_cast<uint8_t>(t); }

bool is_horus(SondeType t);
// Kotlin SondeType.isAmateur: Horus plus openSTRATOkit RTTY (payload callsign,
// Amateur endpoint, repeated complete fixes).
bool is_amateur(SondeType t);
// DFM, DFM06, DFM09, DFM17: the families subject to the >= 11-frame hold.
bool is_dfm_family(SondeType t);
// DFM family + M10 + M20: `frame` and the dedup key are GPS-epoch seconds.
bool frame_is_gps_seconds(SondeType t);
// UPLOADABLE_SONDE_TYPES: genuine radiosondes (RS92, LMS6 and Meisei included).
bool uploadable_type(SondeType t);
// TRANSMITTABLE_SONDE_TYPES as a bit mask (RS41, DFM*, M10, M20, IMET1/4/54,
// MRZ, MTS01). An injected client policy may only narrow it.
uint32_t transmittable_mask();
// TRANSMITTABLE_AMATEUR_TYPES as a bit mask (HORUS_V1/V2/V3, OPENSTRATOKIT).
uint32_t transmittable_amateur_mask();

// SondeHub has two telemetry APIs with different schemas. A request never
// mixes them (SondeHubClient.telemetryEndpoint).
enum class Endpoint : uint8_t {
    Sondes = 0,    // PUT /sondes/telemetry: radiosondes
    Amateur = 1,   // PUT /amateur/telemetry: Horus Binary, openSTRATOkit RTTY
};
constexpr int kEndpointCount = 2;
Endpoint telemetry_endpoint(SondeType t);
// "sondes" / "amateur" (logs, status).
const char* endpoint_name(Endpoint e);
// The `modulation` an Amateur entry reports: "Horus Binary", "RTTY";
// nullptr for every other type.
const char* amateur_modulation(SondeType t);

// SondeHub manufacturer / type enums (sondeManufacturer / sondeTypeTag).
const char* manufacturer(SondeType t);
const char* type_tag(SondeType t);
// SondeType.shortName ("DFM17", "iMet-1", ...).
const char* short_name(SondeType t);

// -------------------------------------------------------------- constants --

constexpr int64_t kMaxLiveUploadAgeMs = 120000;      // inclusive
constexpr int64_t kMaxObservationLeadMs = 5000;
constexpr int64_t kMaxSondeClockLeadMs = 25000;      // sonde time ahead of rx
constexpr int64_t kMaxSondeClockLagMs = 30000;       // sonde time behind rx
constexpr int64_t kGpsEpochUnixSeconds = 315964800;
// A DFM group is held back until it has this many frames, unless none of
// them is above kDfmAltTrapMeters. Why 11, when the stand-in server
// tools/sondehub_mock.py refuses only fewer than 10 (DFM_Z_CHECK_MIN): there
// are two accounts of the service's rule. As SondeHub documents it, a DFM
// serial needs at least 10 frames in a request while any is above that
// altitude; that is what the stand-in models. The SondeFox apps, from whose
// uploader this number comes, found a group of 10 still refused and 11 the
// smallest that was safe. The uploader follows the stricter account, since
// a refused group is lost without an error; which of the two the service
// applies today was not checked for this library. So a group of exactly 10
// passes the stand-in and is still held here.
constexpr int kDfmMinFramesPerPut = 11;
constexpr double kDfmAltTrapMeters = 2500.0;
constexpr int kMinSatsToSend = 4;
constexpr int kMinRttySatellites = 4;                // a 3D fix, judged in the sentence
constexpr int64_t kBatchWindowMs = 15000;

// SondeFox's own device identity. Other software uploads under its own name.
constexpr const char* kSoftwareNameP4 = "SondeFox-P4";
// The phone apps' identity (used only to replay the Kotlin vectors).
constexpr const char* kSoftwareNamePhones = "SondeFox";
constexpr const char* kListenerContactEmail = "none@none.com";
constexpr const char* kDefaultAntenna = "403 MHz whip";
constexpr const char* kDefaultRadio = "RTL-SDR Blog V3";
// uploader_radio of an entry the keyboard CC1101 decoded (Receiver::Cc1101).
constexpr const char* kRadioCc1101 = "TI CC1101 (T-Display-P4 keyboard)";

// Skip reasons (the dev-capture strings of SondeHubSync / ImprobabilityDrive).
extern const char kReasonCrcFailed[];
extern const char kReasonNonSondeType[];
extern const char kReasonBlankSerial[];
extern const char kReasonSerialUnconfirmed[];
extern const char kReasonInvalidNetworkSerial[];
extern const char kReasonNoGpsFix[];
extern const char kReasonPositionEpochTorn[];
extern const char kReasonNoReceiveTime[];
extern const char kReasonFutureReceiveTime[];
extern const char kReasonStaleReceiveTime[];
extern const char kReasonNoSondeTime[];
extern const char kReasonUploadDisabled[];
extern const char kReasonBlankCallsign[];
extern const char kReasonDuplicateFrame[];
extern const char kReasonClientPolicyBlocked[];
// C++-only (no Kotlin counterpart): a synthetic (replay/synth) frame offered
// to the uploader while synthetic upload is not allowed.
extern const char kReasonSyntheticFrame[];

// ------------------------------------------------------------------ input --

constexpr size_t kSerialMax = 24;   // libsonde serials are <= 15 chars; IMET- ids 13
// The checksum-protected original of an Amateur frame: a Horus packet (at
// most 128 bytes) or an openSTRATOkit sentence (at most 256 characters).
constexpr size_t kAmateurSourceMax = 256;
constexpr size_t kSubtypeMax = 16;

// C++-only (T-Display-P4): the receiver that decoded a frame.
// Station: the station's own radio, described by Station::radio and
// Station::antenna (the RTL-SDR on the device, and every phone frame).
// Cc1101: the T-Display-P4 keyboard's CC1101 (kRadioCc1101; its antenna is
// the module's own, which no setting describes).
enum class Receiver : uint8_t { Station = 0, Cc1101 = 1 };
constexpr uint8_t kReceiverCount = 2;
// "station" / "cc1101" (logs, status); "?" for out-of-range.
const char* receiver_name(Receiver r);

// One decoded frame as the uploader sees it (the SondeTelemetry fields the
// Kotlin upload path reads). NaN = never decoded for the float/double
// fields; sats = -1 = never decoded.
struct Frame {
    SondeType type = SondeType::Unknown;
    char serial[kSerialMax] = {0};
    char subtype[kSubtypeMax] = {0};   // sonde-reported model ("RS41-SGP"), never guessed
    bool crc_ok = false;
    bool serial_confirmed = false;
    bool position_epoch_complete = false;
    // C++-only: the frame came from a console replay/synth source.
    bool synthetic = false;
    // C++-only: which receiver decoded it. One byte that sits in the
    // padding before sonde_utc_ms.
    Receiver receiver = Receiver::Station;
    int64_t sonde_utc_ms = 0;          // sonde's own GPS time; 0 = unknown
    int64_t rx_utc_ms = 0;             // wall-clock UTC stamped at decode; 0 = unset
    double lat_deg = 0, lon_deg = 0, alt_m = 0;
    double speed_mps = 0, heading_deg = 0, climb_mps = 0;
    float temp_c = 0, humidity_pct = 0, pressure_hpa = 0, battery_v = 0;
    int32_t sats = -1;
    int64_t frame_counter = 0;
    int64_t freq_hz = 0;
    float snr_db = 0;                  // station in-band C/N; NaN = unmeasured
    bool has_burst_timer = false;      // rawChannels["burst_timer"] present
    double burst_timer = 0;

    // Amateur frames only (SondeTelemetry.horusPayloadId, horusPayloadCallsign,
    // horusBaudRate and rawFrameHex); every other frame leaves them unset.
    // Fill them with set_amateur_fields() from libsonde's telemetry.
    //  - Horus V1 / V2: payload_id, and payload_callsign once the payload-ID
    //    list names it (it must equal `serial`).
    //  - Horus V3: payload_callsign (equal to `serial`), no payload_id.
    //  - openSTRATOkit: neither; `serial` is the sentence's callsign.
    // `source` is the original packet / sentence. The uploaded identity and
    // values of a V3 or RTTY entry come from re-verifying it, at admission
    // and again when the request is built, never from the fields above.
    bool has_payload_id = false;
    bool has_payload_callsign = false;
    int32_t payload_id = 0;
    int32_t baud_rate = 0;             // <= 0 = not stated
    char payload_callsign[kSerialMax] = {0};
    uint16_t source_len = 0;
    uint8_t source[kAmateurSourceMax] = {0};
};

// Stores the original of an Amateur frame from its hex form (libsonde's
// raw_frame_hex; upper or lower case). False, leaving the frame without a
// source, for a null / empty / odd-length / non-hex string or one longer than
// kAmateurSourceMax bytes: such a frame then fails the gate the same way a
// frame without rawFrameHex does in the Kotlin.
bool set_amateur_source_hex(Frame* f, const char* hex);
// The Amateur half of a Frame from libsonde's sonde_telemetry (sonde.h):
// payload_callsign, payload_id, baud_rate and raw_frame_hex, for a frame
// whose `type` is already set. The identity becomes payload_callsign (the
// full callsign; libsonde's `serial` field is cut to 15 characters) when
// there is one, else `serial` is left as it is (the local "HORUSV1-<id>"
// placeholder, which is never uploaded). False when the callsign does not
// fit kSerialMax or the hex is unusable; the frame then stays local.
bool set_amateur_fields(Frame* f, const char* payload_callsign, int32_t payload_id,
                        int32_t baud_rate, const char* raw_frame_hex);
// SondeHubClient.amateurPayloadCallsign: the payload callsign SondeHub may
// receive, or false. Horus V1 / V2: the registry callsign, equal to the
// serial, with an in-range ID. Horus V3: the callsign inside the re-verified
// packet, equal to both, and only while the packet allows upload (no `via`
// nohub marking, no unknown extension). openSTRATOkit: the callsign inside
// the re-verified sentence, equal to the serial, and not the firmware's
// default N0CALL.
bool amateur_payload_callsign(const Frame& f, char* out, size_t cap);

// Copies `s` into a fixed field, truncating at cap - 1 bytes.
void set_text(char* field, size_t cap, const char* s);
template <size_t N>
inline void set_text(char (&field)[N], const char* s) { set_text(field, N, s); }

// The receiver's own position (the device's GNSS fix or configured fixed
// coordinates; never a companion's). observed_ms = when it was observed
// (0 = unknown, which never uploads).
struct ReceiverFix {
    double lat_deg = 0, lon_deg = 0, alt_m = 0;
    int64_t observed_ms = 0;
};

enum class ListenerSource : uint8_t { Gps = 0, Manual = 1 };

constexpr size_t kCallsignMax = 32;
constexpr size_t kRadioMax = 48;
constexpr size_t kAntennaMax = 48;
constexpr size_t kEmailMax = 64;

// The SondeHub settings (SondeHubSettings / AppSettings subset). Defaults are
// the off-by-default posture; use defaults_p4() for the device defaults.
struct Station {
    bool upload_enabled = false;     // sh_upload
    bool listener_enabled = false;   // sh_listener
    bool chase_enabled = false;      // sh_chase
    char callsign[kCallsignMax] = {0};
    char radio[kRadioMax] = {0};
    char antenna[kAntennaMax] = {0};
    char contact_email[kEmailMax] = {0};
    ListenerSource listener_source = ListenerSource::Gps;
    double manual_lat = 0, manual_lon = 0, manual_alt = 0;
};

// Device defaults: everything off, blank callsign, radio "RTL-SDR Blog V3",
// antenna "403 MHz whip", blank email (sent as none@none.com), manual
// coordinates unset (NaN, alt 0).
Station defaults_p4();

// The uploader_radio / uploader_antenna of a telemetry entry decoded by `r`:
// the station's strings for Receiver::Station; for
// Receiver::Cc1101 kRadioCc1101 and "" (the entry omits uploader_antenna:
// the station's antenna setting describes its own radio's antenna, not the
// keyboard module's). The listener document always describes the station.
const char* entry_radio(const Station& s, Receiver r);
const char* entry_antenna(const Station& s, Receiver r);

// Upload cannot be enabled until a callsign is set. A valid
// callsign is non-blank printable ASCII (0x20..0x7E) that fits the field.
bool callsign_valid(const char* callsign);
// Sets station->upload_enabled; refuses (returns false, leaves it off) while
// the callsign is invalid. Disabling always succeeds.
bool set_upload_enabled(Station* station, bool enabled);
// Turns every upload toggle off when the callsign became invalid (call after
// editing the callsign). Returns true if anything was switched off.
bool enforce_callsign_rule(Station* station);

constexpr size_t kVersionMax = 24;
constexpr size_t kSoftwareNameMax = 24;

struct Identity {
    char software_name[kSoftwareNameMax] = {0};
    char software_version[kVersionMax] = {0};
};

// Identity{"SondeFox-P4", version}. `version` must be a release semver
// (see semver_valid()); returns false and leaves the version empty otherwise.
bool make_identity_p4(const char* version, Identity* out);
// MAJOR.MINOR.PATCH with decimal components and no suffix ("0.1.0").
bool semver_valid(const char* v);
// The release semver of a firmware version string that is exactly a
// tdp4-vX.Y.Z tag, with at most one extra "tdp4-" in front:
// "tdp4-v0.1.0" and "tdp4-tdp4-v0.1.0" -> "0.1.0". False (out
// empty) for anything else, including a build after the tag
// ("tdp4-v0.1.0-3-gabc1234"), a dirty tree ("tdp4-v0.1.0-dirty") and an
// untagged build ("tdp4-dd6e026b"): those are not releases.
bool semver_from_describe(const char* describe, char* out, size_t cap);

// --------------------------------------------------------------- the gate --

enum class Issue : uint8_t {
    None = 0,
    CrcFailed,
    NonSondeType,
    BlankSerial,
    SerialUnconfirmed,
    InvalidNetworkSerial,
    NoGpsFix,
    PositionEpochTorn,
    NoReceiveTime,
    FutureReceiveTime,
    StaleReceiveTime,
    NoSondeTime,
};

// SondeHubClient.telemetryUploadIssue: the time-sensitive frame-quality gate
// (repeated at the final socket boundary).
Issue telemetry_upload_issue(const Frame& f, int64_t now_ms);
// The reason string for an issue; nullptr for Issue::None.
const char* issue_reason(Issue issue);
// SondeHubSync.uploadSkipReason: frame quality first, then opt-in, then the
// callsign. nullptr = the frame may proceed to dedup and the drive.
const char* skip_reason(const Station& s, const Frame& f, int64_t now_ms);

// receive - sonde in [-25 s, +30 s] and sonde time > 0.
bool is_plausible_sonde_time(int64_t sonde_ms, int64_t rx_ms);
// observed > 0, <= now + 5 s, >= now - 120 s.
bool is_recent_observation(int64_t observed_ms, int64_t now_ms);
// floorDiv(ms + 500, 1000) - 315964800 (GPS-epoch seconds, half-up).
int64_t gps_frame_seconds(int64_t datetime_ms);
// The dedup key: GPS-epoch seconds for the DFM family/M10/M20 (of the sonde
// time when plausible, else the receive time), the frame counter otherwise.
int64_t upload_dedup_key(const Frame& f);
// PositionValidity.isValid (finite, in range, not exactly (0,0)).
bool position_valid(double lat, double lon);

// Kotlin String.isBlank over UTF-8 (Java whitespace + non-breaking spaces).
bool is_blank(const char* s);
bool is_blank(const char* s, size_t len);
// sondeHubNetworkSerial(type, local): iMet-1/iMet-4 strip a strict
// "IMET-XXXXXXXX" (uppercase hex) to its suffix; generic iMet has none;
// others pass through unless blank. False = no network serial.
bool network_serial(SondeType type, const char* local, char* out, size_t cap);

// ---------------------------------------------------------------- output --

// Byte sink. Implementations track their own overflow/failure.
class Sink {
public:
    virtual void write(const char* data, size_t n) = 0;
    void put(const char* s);
    void put_char(char c) { write(&c, 1); }

protected:
    ~Sink() = default;
};

// Writes into a caller buffer, always NUL-terminated; overflow() once
// anything was dropped.
class BufferSink final : public Sink {
public:
    BufferSink(char* buf, size_t cap);
    void write(const char* data, size_t n) override;
    size_t size() const { return len_; }
    bool overflow() const { return overflow_; }
    const char* c_str() const { return buf_; }
    void clear();

private:
    char* buf_;
    size_t cap_;
    size_t len_ = 0;
    bool overflow_ = false;
};

// Counts bytes only (sizing a payload before sending it).
class CountingSink final : public Sink {
public:
    void write(const char*, size_t n) override { count_ += n; }
    size_t count() const { return count_; }

private:
    size_t count_ = 0;
};

constexpr size_t kFmt7Max = 340;   // Double.MAX_VALUE renders as 309 digits
constexpr size_t kIsoMax = 32;
constexpr size_t kHttpDateMax = 40;

// fmt(): Java %.7f (HALF_UP on the shortest round-trip digits), trailing
// zeros and a bare '.' trimmed; non-finite -> "0". Returns the length.
size_t fmt7(double v, char* out, size_t cap);
// kotlin Instant.toString(): 2025-06-27T04:53:20Z, ".mmm" only when the
// millisecond is not zero, '+' and 5+ digits beyond year 9999.
size_t iso_utc(int64_t ms, char* out, size_t cap);
// RFC 1123 Date header value: "Thu, 08 Oct 2026 12:00:00 GMT".
size_t http_date(int64_t ms, char* out, size_t cap);
// A JSON string literal with quotes (see the deviation note above).
void json_string(Sink& out, const char* s);

// buildTelemetryEntry (uploader_radio and uploader_antenna from
// entry_radio() / entry_antenna() for f.receiver; the Kotlin's own strings
// for Receiver::Station). rx_pos3 = the receiver's [lat, lon, alt] to embed
// as uploader_position (pass nullptr to omit; it is also omitted when
// invalid). now_ms is used only when rx_utc_ms is unset (diagnostic
// payloads). An Amateur type gets the Amateur schema (payload_callsign,
// modulation, no manufacturer / type / serial; fields separated by ", " as
// the Kotlin prints them) and belongs in a request to the Amateur endpoint:
// see telemetry_endpoint(). Always returns true.
bool build_telemetry_entry(const Identity& id, const Station& s, const Frame& f,
                           const double* rx_pos3, int64_t now_ms, Sink& out);

// buildListenerEntry. Requires a valid position and a finite altitude
// (returns false, writing nothing, otherwise).
bool build_listener_entry(const Identity& id, const Station& s, double lat, double lon,
                          double alt, bool mobile, Sink& out);

// SondeHubClient.uploadListenerPosition's pre-socket gate (endpoint
// clearance is always granted, as CHASE_CAR_UPLOAD_VALIDATED): a toggle on,
// callsign set, valid position, finite altitude, recent observation.
bool listener_upload_allowed(const Station& s, double lat, double lon, double alt,
                             int64_t observed_ms, int64_t now_ms);

}  // namespace sonde_app::sondehub

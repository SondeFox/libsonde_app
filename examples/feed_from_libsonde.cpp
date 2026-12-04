// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// feed_from_libsonde: the glue between the two libraries. One record decoded
// by libsonde (sonde_telemetry, from its event callback) becomes one Frame of
// the upload core and is offered to the queue, which decides whether it may
// be uploaded. This file is compiled with the library so that it keeps
// building against both headers; docs/guides/uploading-responsibly.md shows
// it.

#include <sonde.h>

#include "sonde_app/sondehub.h"
#include "sonde_app/sondehub_queue.h"

using namespace sonde_app::sondehub;

// now_ms: the host's UTC clock when the frame was decoded. off_the_air: false
// for anything that did not come from the radio just now (a recording, a
// replay tool, a signal generator, a test).
Decision feed(UploadSync& queue, const Station& station, const sonde_telemetry& t,
              int64_t now_ms, bool off_the_air) {
    Frame f;
    f.type = type_from_libsonde(static_cast<uint8_t>(t.type));
    set_text(f.serial, t.serial);
    set_text(f.subtype, t.subtype);
    f.crc_ok = t.crc_ok;
    f.serial_confirmed = t.serial_confirmed;
    f.position_epoch_complete = t.position_epoch_complete;
    f.sonde_utc_ms = t.timestamp_utc_ms;
    f.rx_utc_ms = now_ms;
    f.synthetic = !off_the_air;      // a replayed or generated frame is not an observation
    f.lat_deg = t.latitude_deg;  f.lon_deg = t.longitude_deg;  f.alt_m = t.altitude_meters;
    f.speed_mps = t.speed_mps;  f.heading_deg = t.heading_deg;  f.climb_mps = t.climb_rate_mps;
    f.temp_c = t.temperature_c;  f.humidity_pct = t.humidity_pct;
    f.pressure_hpa = t.pressure_hpa;  f.battery_v = t.battery_v;
    f.sats = t.sats;  f.frame_counter = t.frame_counter;  f.snr_db = t.snr_db;
    f.freq_hz = static_cast<int64_t>(t.frequency_hz);
    if (is_amateur(f.type)) {
        set_amateur_fields(&f, t.payload_callsign, t.payload_id, t.baud_rate, t.raw_frame_hex);
    }
    return queue.on_telemetry(station, f, now_ms);   // reason == nullptr: queued
}

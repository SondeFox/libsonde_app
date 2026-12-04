#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Clive Blackledge
#
# Provenance: an independent, standard-library checker of SondeHub upload
# documents (telemetry entries and listener documents). It shares no code
# with the C++ builder of this repository or with the SondeFox apps' Kotlin
# client.
"""Validate SondeHub telemetry entries and listener documents.

Needs Python 3.7 or newer; standard library only.

Two strengths of check:

* structural (any entry the builder can produce, gated or not): strict JSON
  (no NaN/Infinity), an object, no null anywhere, the always-present keys,
  no `dev` key, `sats` >= 4 when present, numbers where numbers belong;
* upload (an entry that was actually sent): every required key, enums,
  ranges, (0,0) rejected, sonde time within [-25 s, +30 s] of the receive
  time, a valid uploader_position, and a software_name: any non-blank string
  unless the caller names the ones to accept (--vectors holds the golden
  vectors to the two names they were made with).

Amateur entries (Horus Binary, openSTRATOkit RTTY; PUT /amateur/telemetry)
have their own schema: no manufacturer / type / serial, a `modulation` and,
once sent, a `payload_callsign`. check_entry() tells the two apart by the
`modulation` key; a request must hold one kind only, at the matching path.

CLI:
  sondehub_check.py --vectors DIR      Kotlin vectors: payload.tsv and
                                       amateur.tsv rows (structural), sync.tsv
                                       and sync_amateur.tsv requests (upload)
  sondehub_check.py --jsonl FILE       one entry per line (structural)
  sondehub_check.py --gunzip A.gz ... --expect FILE
                                       every .gz inflates to FILE's bytes
Exit status 0 when everything passes.
"""
import argparse
import datetime as _dt
import gzip
import json
import math
import os
import sys

MANUFACTURERS = {
    "Vaisala", "Graw", "Meteomodem", "Intermet Systems", "Lockheed Martin",
    "Meteo-Radiy", "Meteosis",
}
TYPES = {"RS41", "DFM", "M10", "M20", "iMet-1", "iMet-4", "iMet-54", "LMS6-400", "MRZ", "MTS01"}
ALWAYS_KEYS = ("software_name", "software_version", "uploader_callsign", "time_received",
               "manufacturer", "type", "datetime", "lat", "lon", "alt")
UPLOAD_KEYS = ALWAYS_KEYS + ("serial", "frame")
NUMBER_KEYS = ("lat", "lon", "alt", "vel_h", "vel_v", "heading", "temp", "humidity", "pressure",
               "batt", "frequency", "snr")
STRING_KEYS = ("software_name", "software_version", "uploader_callsign", "time_received",
               "manufacturer", "type", "datetime", "serial", "subtype", "uploader_radio",
               "uploader_antenna")
LISTENER_KEYS = ("software_name", "software_version", "uploader_callsign", "uploader_position",
                 "mobile", "uploader_contact_email")
# The software names in the golden vectors, which is what --vectors holds
# them to. The checks themselves take `software_names=None` for "any name that
# is a non-blank string", or a set of the names to accept.
SOFTWARE_NAMES = {"SondeFox-P4", "SondeFox"}


def _reject_constant(name):
    raise ValueError("non-finite JSON number literal %s" % name)


def _finite_float(text):
    v = float(text)
    if not math.isfinite(v):
        raise ValueError("number %s is beyond the range of a double" % text[:24])
    return v


def parse_json(text):
    """Strict JSON: NaN/Infinity literals are errors, and so is a number too
    large for a double (1e400 would become an infinity, which no JSON writer
    can put back)."""
    return json.loads(text, parse_constant=_reject_constant, parse_float=_finite_float)


def _is_number(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def _finite(v):
    return _is_number(v) and (isinstance(v, int) or math.isfinite(v))


def _contains_null(v):
    if v is None:
        return True
    if isinstance(v, dict):
        return any(_contains_null(x) for x in v.values())
    if isinstance(v, list):
        return any(_contains_null(x) for x in v)
    return False


def parse_iso_utc(s):
    """2025-06-27T04:53:20Z or ...20.500Z -> epoch ms (None if malformed)."""
    if not isinstance(s, str) or not s.endswith("Z"):
        return None
    body = s[:-1]
    frac_ms = 0
    if "." in body:
        body, frac = body.split(".", 1)
        if not frac.isdigit() or len(frac) > 9:
            return None
        frac_ms = int((frac + "000")[:3])
    try:
        t = _dt.datetime.strptime(body, "%Y-%m-%dT%H:%M:%S").replace(tzinfo=_dt.timezone.utc)
    except ValueError:
        return None
    return int(t.timestamp()) * 1000 + frac_ms


def _one_of(value, allowed):
    """A string that is in `allowed`. (A JSON object or array in the place of
    a name cannot be looked up in a set at all.)"""
    return isinstance(value, str) and value in allowed


def _software_name_problem(value, software_names):
    if software_names is None:
        if isinstance(value, str) and value.strip():
            return None
        return "software_name is missing, blank or not a string"
    if _one_of(value, software_names):
        return None
    return "unexpected software_name %r" % (value,)


def _position_ok(lat, lon):
    return (_finite(lat) and _finite(lon)
            and -90 <= lat <= 90 and -180 <= lon <= 180 and not (lat == 0 and lon == 0))


def check_telemetry(entry, upload=False, software_names=None):
    """Return a list of problems (empty = valid)."""
    errs = []
    if not isinstance(entry, dict):
        return ["entry is not a JSON object"]
    if _contains_null(entry):
        errs.append("null value present")
    if "dev" in entry:
        errs.append("dev key present (marks a test payload; production must never send it)")
    if "rssi" in entry or "xdata" in entry:
        errs.append("rssi/xdata are never sent")
    for k in (UPLOAD_KEYS if upload else ALWAYS_KEYS):
        if k not in entry:
            errs.append("missing required key %s" % k)
    for k in NUMBER_KEYS:
        if k in entry and not _finite(entry[k]):
            errs.append("%s is not a finite number" % k)
    for k in STRING_KEYS:
        if k in entry and not isinstance(entry[k], str):
            errs.append("%s is not a string" % k)
    if "frame" in entry and not (isinstance(entry["frame"], int) and not isinstance(entry["frame"], bool)):
        errs.append("frame is not an integer")
    if "sats" in entry:
        s = entry["sats"]
        if not (isinstance(s, int) and not isinstance(s, bool)) or s < 4:
            errs.append("sats must be an integer >= 4 when present (the server drops the frame)")
    if "burst_timer" in entry and not (isinstance(entry["burst_timer"], int)
                                       and not isinstance(entry["burst_timer"], bool)):
        errs.append("burst_timer is not an integer")
    if "uploader_position" in entry:
        p = entry["uploader_position"]
        if not (isinstance(p, list) and len(p) == 3 and all(_finite(x) for x in p)):
            errs.append("uploader_position is not [lat, lon, alt] of finite numbers")
        elif upload and not _position_ok(p[0], p[1]):
            # Structurally a builder may print a valid fix within 5 cm of
            # (0,0) as [0,0,...] (7-decimal rounding); only a sent entry is
            # held to the server's rule.
            errs.append("uploader_position is not a valid position")
    for k in ("time_received", "datetime"):
        if k in entry and parse_iso_utc(entry[k]) is None:
            errs.append("%s is not ISO-8601 UTC" % k)
    if not upload:
        return errs
    name_problem = _software_name_problem(entry.get("software_name"), software_names)
    if name_problem:
        errs.append(name_problem)
    if not str(entry.get("software_version", "")).strip():
        errs.append("blank software_version")
    if not str(entry.get("uploader_callsign", "")).strip():
        errs.append("blank uploader_callsign")
    if not _one_of(entry.get("manufacturer"), MANUFACTURERS):
        errs.append("manufacturer %r is not uploadable" % (entry.get("manufacturer"),))
    if not _one_of(entry.get("type"), TYPES):
        errs.append("type %r is not uploadable" % (entry.get("type"),))
    if not _position_ok(entry.get("lat"), entry.get("lon")):
        errs.append("lat/lon is not a valid position")
    if not str(entry.get("serial", "")).strip():
        errs.append("blank serial")
    if "heading" in entry and _is_number(entry["heading"]) and not 0 <= entry["heading"] <= 360:
        errs.append("heading outside [0, 360]")
    rx = parse_iso_utc(entry.get("time_received"))
    ts = parse_iso_utc(entry.get("datetime"))
    if rx is not None and ts is not None and not -25000 <= rx - ts <= 30000:
        errs.append("datetime is %+d ms from time_received (allowed [-25 s, +30 s])" % (ts - rx))
    if entry.get("type") == "DFM" and "subtype" in entry and entry["subtype"] not in ("DFM06", "DFM09", "DFM17"):
        errs.append("DFM subtype %r is a guess" % entry["subtype"])
    return errs


AMATEUR_PATH = "/amateur/telemetry"
SONDES_PATH = "/sondes/telemetry"
AMATEUR_MODULATIONS = {"Horus Binary": 100, "RTTY": 300}
AMATEUR_ALWAYS_KEYS = ("software_name", "software_version", "uploader_callsign", "time_received",
                       "frame", "modulation")
AMATEUR_UPLOAD_KEYS = AMATEUR_ALWAYS_KEYS + ("payload_callsign", "datetime", "lat", "lon", "alt")
AMATEUR_NUMBER_KEYS = ("lat", "lon", "alt", "vel_h", "vel_v", "temp", "ext_temperature",
                       "ext_humidity", "ext_pressure", "batt", "frequency", "snr")
AMATEUR_STRING_KEYS = ("software_name", "software_version", "uploader_callsign", "time_received",
                       "datetime", "modulation", "payload_callsign", "uploader_radio",
                       "uploader_antenna")
AMATEUR_FORBIDDEN_KEYS = ("manufacturer", "type", "serial", "subtype", "heading", "humidity",
                          "pressure", "burst_timer", "dev", "rssi", "xdata")
_CALLSIGN_CHARS = set("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-/_")


def is_amateur_entry(entry):
    return isinstance(entry, dict) and "modulation" in entry


def check_amateur(entry, upload=False, software_names=None):
    """An Amateur entry. Return a list of problems (empty = valid)."""
    errs = []
    if not isinstance(entry, dict):
        return ["entry is not a JSON object"]
    if _contains_null(entry):
        errs.append("null value present")
    for k in AMATEUR_FORBIDDEN_KEYS:
        if k in entry:
            errs.append("%s is not part of an Amateur entry" % k)
    for k in (AMATEUR_UPLOAD_KEYS if upload else AMATEUR_ALWAYS_KEYS):
        if k not in entry:
            errs.append("missing required key %s" % k)
    for k in AMATEUR_NUMBER_KEYS:
        if k in entry and not _finite(entry[k]):
            errs.append("%s is not a finite number" % k)
    for k in AMATEUR_STRING_KEYS:
        if k in entry and not isinstance(entry[k], str):
            errs.append("%s is not a string" % k)
    modulation = entry.get("modulation")
    if not _one_of(modulation, AMATEUR_MODULATIONS):
        errs.append("modulation %r is not one this uploader sends" % (modulation,))
    for k in ("frame", "sats", "baud_rate"):
        if k in entry and not (isinstance(entry[k], int) and not isinstance(entry[k], bool)):
            errs.append("%s is not an integer" % k)
    if isinstance(entry.get("sats"), int) and entry["sats"] < 0:
        errs.append("sats is negative")
    if "baud_rate" in entry and isinstance(entry["baud_rate"], int) and not isinstance(entry["baud_rate"], bool):
        if entry["baud_rate"] <= 0:
            errs.append("baud_rate must be positive when present")
    if modulation == "RTTY" and entry.get("baud_rate") != 300:
        errs.append("an openSTRATOkit RTTY entry states baud_rate 300")
    call = entry.get("payload_callsign")
    if call is not None and isinstance(call, str):
        if not 1 <= len(call) <= 64 or not set(call) <= _CALLSIGN_CHARS:
            errs.append("payload_callsign %r is not 1..64 of [A-Za-z0-9-/_]" % call)
    if "uploader_position" in entry:
        p = entry["uploader_position"]
        if not (isinstance(p, list) and len(p) == 3 and all(_finite(x) for x in p)):
            errs.append("uploader_position is not [lat, lon, alt] of finite numbers")
        elif not _position_ok(p[0], p[1]):
            errs.append("uploader_position is not a valid position")
    for k in ("time_received", "datetime"):
        if k in entry and parse_iso_utc(entry[k]) is None:
            errs.append("%s is not ISO-8601 UTC" % k)
    if ("lat" in entry) != ("lon" in entry):
        errs.append("lat and lon must come together")
    if "lat" in entry and "lon" in entry and not _position_ok(entry["lat"], entry["lon"]):
        errs.append("lat/lon is not a valid position")
    if not upload:
        return errs
    name_problem = _software_name_problem(entry.get("software_name"), software_names)
    if name_problem:
        errs.append(name_problem)
    if not str(entry.get("software_version", "")).strip():
        errs.append("blank software_version")
    if not str(entry.get("uploader_callsign", "")).strip():
        errs.append("blank uploader_callsign")
    if isinstance(call, str) and modulation == "RTTY" and call.upper() == "N0CALL":
        errs.append("the payload firmware's default callsign N0CALL identifies nobody")
    if modulation == "Horus Binary" and entry.get("baud_rate") != 100:
        errs.append("a Horus Binary entry from these decoders states baud_rate 100")
    if modulation == "RTTY" and isinstance(entry.get("sats"), int) and entry["sats"] < 4:
        errs.append("an RTTY entry needs a 3D fix (sats >= 4) to be sent")
    rx = parse_iso_utc(entry.get("time_received"))
    ts = parse_iso_utc(entry.get("datetime"))
    if rx is not None and ts is not None and not -25000 <= rx - ts <= 30000:
        errs.append("datetime is %+d ms from time_received (allowed [-25 s, +30 s])" % (ts - rx))
    return errs


def check_entry(entry, upload=False, software_names=None):
    """A telemetry entry of either schema."""
    if is_amateur_entry(entry):
        return check_amateur(entry, upload, software_names)
    return check_telemetry(entry, upload, software_names)


def check_request(path, body, software_names=None):
    """One sent request: a non-empty array of one schema at its own path.
    Returns (problems, entries)."""
    if not isinstance(body, list) or not body:
        return ["request body is not a non-empty array"], 0
    errs = []
    want_amateur = path == AMATEUR_PATH
    if path not in (AMATEUR_PATH, SONDES_PATH):
        errs.append("unknown telemetry path %s" % path)
    for i, entry in enumerate(body):
        if is_amateur_entry(entry) != want_amateur:
            errs.append("entry %d: %s entry sent to %s" % (
                i, "an Amateur" if is_amateur_entry(entry) else "a radiosonde", path))
            continue
        checker = check_amateur if want_amateur else check_telemetry
        errs.extend("entry %d: %s" % (i, e) for e in checker(entry, True, software_names))
    return errs, len(body)


def check_listener(doc, software_names=None):
    errs = []
    if not isinstance(doc, dict):
        return ["listener document is not a JSON object"]
    if _contains_null(doc):
        errs.append("null value present")
    for k in LISTENER_KEYS:
        if k not in doc:
            errs.append("missing required key %s" % k)
    name_problem = _software_name_problem(doc.get("software_name"), software_names)
    if name_problem:
        errs.append(name_problem)
    if not str(doc.get("uploader_callsign", "")).strip():
        errs.append("blank uploader_callsign")
    if not isinstance(doc.get("mobile"), bool):
        errs.append("mobile is not a boolean")
    p = doc.get("uploader_position")
    if not (isinstance(p, list) and len(p) == 3 and all(_is_number(x) for x in p)
            and _position_ok(p[0], p[1]) and _finite(p[2])):
        errs.append("uploader_position is not a valid [lat, lon, alt]")
    for k in ("uploader_radio", "uploader_antenna", "uploader_contact_email"):
        if k in doc and not isinstance(doc[k], str):
            errs.append("%s is not a string" % k)
    return errs


def _pct(v):
    if v == "~":
        return ""
    out = bytearray()
    i = 0
    raw = v.encode("utf-8")
    while i < len(raw):
        if raw[i:i + 1] == b"%" and i + 2 < len(raw):
            out.append(int(raw[i + 1:i + 3], 16))
            i += 3
        else:
            out.append(raw[i])
            i += 1
    return out.decode("utf-8", errors="replace")


def check_vectors(directory):
    problems = 0
    counts = {"payload": 0, "listener": 0, "requests": 0, "entries": 0, "listener_docs": 0,
              "amateur_payload": 0, "amateur_requests": 0, "amateur_entries": 0, "two_request_flushes": 0}
    with open(os.path.join(directory, "payload.tsv"), encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            if line.startswith("#"):
                continue
            c = line.rstrip("\n").split("\t")
            if c[0] == "P":
                entry = parse_json(_pct(c[-1]))
                for e in check_telemetry(entry):
                    problems += 1
                    print("payload.tsv:%d: %s" % (n, e))
                counts["payload"] += 1
            elif c[0] == "L":
                for e in check_listener(parse_json(_pct(c[-1])), SOFTWARE_NAMES):
                    problems += 1
                    print("payload.tsv:%d: %s" % (n, e))
                counts["listener"] += 1
    # Amateur vectors (optional: older vector sets have none).
    amateur = os.path.join(directory, "amateur.tsv")
    if os.path.exists(amateur):
        with open(amateur, encoding="utf-8") as f:
            for n, line in enumerate(f, 1):
                c = line.rstrip("\n").split("\t")
                if c[0] != "P":
                    continue
                entry = parse_json(_pct(c[-1]))
                # The frame's type column decides the schema the Kotlin used.
                frame_type = c[1 + 11 + 5]
                is_amateur_type = frame_type.startswith("HORUS_") or frame_type == "OPENSTRATOKIT"
                if is_amateur_entry(entry) != is_amateur_type:
                    problems += 1
                    print("amateur.tsv:%d: %s frame built with the other schema" % (n, frame_type))
                for e in check_entry(entry):
                    problems += 1
                    print("amateur.tsv:%d: %s" % (n, e))
                counts["amateur_payload"] += 1
    for name in ("sync.tsv", "sync_amateur.tsv"):
        path = os.path.join(directory, name)
        if not os.path.exists(path):
            continue
        in_flush = 0
        with open(path, encoding="utf-8") as f:
            for n, line in enumerate(f, 1):
                c = line.rstrip("\n").split("\t")
                if c[0] == "F":
                    in_flush = 0
                if c[0] != "Q":
                    continue
                in_flush += 1
                if in_flush == 2:
                    counts["two_request_flushes"] += 1
                if name == "sync.tsv" and c[1] != SONDES_PATH:
                    problems += 1
                    print("%s:%d: a radiosonde scenario addressed %s" % (name, n, c[1]))
                errs, entries = check_request(c[1], parse_json(_pct(c[5])), SOFTWARE_NAMES)
                for e in errs:
                    problems += 1
                    print("%s:%d: %s" % (name, n, e))
                if c[1] == AMATEUR_PATH:
                    counts["amateur_requests"] += 1
                    counts["amateur_entries"] += entries
                else:
                    counts["requests"] += 1
                    counts["entries"] += entries
    with open(os.path.join(directory, "listener.tsv"), encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            c = line.rstrip("\n").split("\t")
            if c[0] != "D" or c[-1] == "-":
                continue
            counts["listener_docs"] += 1
            for e in check_listener(parse_json(_pct(c[-1])), SOFTWARE_NAMES):
                problems += 1
                print("listener.tsv:%d: %s" % (n, e))
    print("checked %(payload)d payload rows, %(listener)d listener rows, %(requests)d radiosonde requests "
          "(%(entries)d sent entries), %(listener_docs)d listener PUT documents; Amateur: "
          "%(amateur_payload)d payload rows, %(amateur_requests)d requests (%(amateur_entries)d sent "
          "entries), %(two_request_flushes)d flushes with a request to each destination" % counts)
    return problems


def check_jsonl(path):
    problems = 0
    n = 0
    amateur = 0
    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            line = line.rstrip("\n")
            if not line:
                continue
            try:
                entry = parse_json(line)
            except ValueError as exc:
                problems += 1
                print("%s:%d: invalid JSON: %s" % (path, n, exc))
                continue
            amateur += 1 if is_amateur_entry(entry) else 0
            for e in check_entry(entry):
                problems += 1
                print("%s:%d: %s" % (path, n, e))
    print("checked %d entries (%d Amateur) in %s" % (n, amateur, os.path.basename(path)))
    return problems


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--vectors", help="directory with the unpacked SondeHub vectors")
    ap.add_argument("--jsonl", action="append", default=[], help="telemetry entries, one per line")
    ap.add_argument("--gunzip", nargs="+", default=[], help="gzip members to inflate")
    ap.add_argument("--expect", help="the bytes every --gunzip file must inflate to")
    args = ap.parse_args(argv)
    problems = 0
    if args.vectors:
        problems += check_vectors(args.vectors)
    for path in args.jsonl:
        problems += check_jsonl(path)
    if args.gunzip:
        if not args.expect:
            ap.error("--gunzip needs --expect")
        with open(args.expect, "rb") as f:
            want = f.read()
        for path in args.gunzip:
            with open(path, "rb") as f:
                got = gzip.decompress(f.read())
            ok = got == want
            print("%s: %s (%d -> %d bytes)" % (os.path.basename(path), "ok" if ok else "MISMATCH",
                                               os.path.getsize(path), len(got)))
            problems += 0 if ok else 1
    if not (args.vectors or args.jsonl or args.gunzip):
        ap.error("nothing to check")
    print("problems: %d" % problems)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Clive Blackledge
#
# Provenance: a local stand-in for the SondeHub upload API, for developing
# an uploader without touching the service. It takes the requests the upload
# core of this repository sends (PUT of a gzip JSON array of telemetry
# entries, PUT of one listener object) and answers with the response classes
# that core handles. Standard library only. The checks it applies are
# tools/sondehub_check.py.
"""A local stand-in for the SondeHub upload API, for developing an uploader.

Needs Python 3.7 or newer; standard library only.

Endpoints
  PUT /sondes/telemetry   gzip (or plain) JSON array of telemetry entries
  PUT /amateur/telemetry  the same for Amateur entries (Horus Binary,
                          openSTRATOkit RTTY); an entry of the other schema
                          at either path is an error
  PUT /listeners          one JSON listener object
  GET /_mock/stats        counters, queued faults and the software names
                          seen (this machine only)
  POST /_mock/faults      body "500,429:17,drop" appended to a fault queue;
                          ?target=telemetry|amateur|listeners, telemetry when
                          it is left out (this machine only)
  POST /_mock/script      body = JSON list of exact responses
                          [{"status":202,"retry_after":"17","body":"...","drop":false}]
                          used verbatim for the next requests (this machine only)
  POST /_mock/reset       empty the fault queues and the script, zero the
                          counters of /_mock/stats, forget the software
                          names seen and the records kept in memory; the
                          numbering of requests ("seq") goes on. Takes no body, and none need be announced
                          (this machine only)
"This machine only": loopback or the bound address, plus every address given
with --control-from (a receiver under test that queues its own faults over the
network path under test).
Any other GET, and a POST outside /_mock/, is answered 405, a PUT to another
path 404, and any other method (DELETE, HEAD, ...) 501: an uploader never
reads from SondeHub.

Every PUT to one of the three upload paths is validated
(sondehub_check.check_telemetry(upload=True) / check_listener) and logged as
one JSON line. Other requests (another path, a GET, the control endpoints)
are answered and not logged. A request may hold at most 5000 entries (more is
a malformed request), and the newest 20000 records are kept in memory for
/_mock/stats and the self-test; the log file keeps them all. A request is recorded before its
answer is sent, so a client that waits for each answer sees the records (and
the log lines) in its own request order; "seq" numbers requests by arrival. Entry-level problems answer 202
with {"errors":[{"error_message":..., "payload":...}], "warnings":[...]}, the
way SondeHub reports per-entry issues; a malformed request answers 400, with
the reason in {"message": ...}, and is logged like any other. A DFM
serial with fewer than 10 entries in one request while any is above 2500 m
gets SondeHub's "Not adding DB..." 202. (That is the rule as SondeHub
documents it: at least 10. The uploader this stand-in was written for holds
such a group until it has 11, kDfmMinFramesPerPut in sonde_app/sondehub.h,
because its authors found a group of 10 still refused by the service; the
header says more. So that uploader never meets this answer unless it is
broken, and a group of exactly 10 is accepted here although it might not be
there.)

software_name: any name that is a non-blank string is accepted, and each new
one is printed once. With --expect-software NAME (repeatable) only the names
given are accepted, and an entry with another gets a 202 "unexpected
software_name".

The log leaves out uploader_position (the receiver's exact location) and
uploader_contact_email unless --log-positions or --log-contact is given,
wherever in the document those keys stand (a body of the wrong shape is
logged too). The
uploader's callsign stays in it: replace it by hand before you show a log
line to someone else, if you mind.

Faults (queue tokens, applied to successive requests of the target):
  ok | <status 200..599> | 429[:<secs>|:none] | drop | slow[:<ms>] | stall[:<ms>]
(429 without an argument sends Retry-After: 30; slow waits 2000 ms and stall
30000 ms unless told otherwise, at most 600000 ms either. A fault or script
the stand-in could not apply is refused when it is set, with 400.)

Examples
  python3 tools/sondehub_mock.py                       # 127.0.0.1:8080
  python3 tools/sondehub_mock.py --port 18080 --log build/sondehub-mock/requests.jsonl
  python3 tools/sondehub_mock.py --faults 500,429:5,drop,ok
  python3 tools/sondehub_mock.py --bind <LAN IPv4 of this machine> --control-from <receiver IPv4> \
      --expect-software my-receiver --log build/sondehub-mock/run.jsonl
      (anything on that network can then send to it)
  curl -X POST --data '503,503' 'http://127.0.0.1:8080/_mock/faults?target=telemetry'
  curl -X POST http://127.0.0.1:8080/_mock/reset
"""
import argparse
import collections
import datetime as _dt
import email.utils
import gzip
import hashlib
import http.server
import json
import os
import socket
import socketserver
import ssl
import sys
import threading
import time
import urllib.parse
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sondehub_check  # noqa: E402  (same directory)

MAX_BODY = 4 * 1024 * 1024         # compressed request bytes
MAX_INFLATED = 32 * 1024 * 1024    # decompressed request bytes
SERVER_DATETIME_WINDOW_MS = 48 * 3600 * 1000
DFM_Z_CHECK_MIN = 10               # the documented rule; the uploader holds a group until it has 11 (docstring)
DFM_ALT_TRAP_M = 2500.0
MAX_NESTING = 32                   # JSON levels; no upload document needs more than 3
MAX_ENTRIES = 5000                 # entries in one telemetry request
MAX_RECORDS = 20000                # requests kept in memory (the log file keeps all)
MAX_WAIT_MS = 600000               # slow / stall
REDACTED = "[redacted]"
NOT_ADDING_DB = "Not adding DB to protect against double frequency usage"


def _now_ms():
    return int(time.time() * 1000)


def _iso(ms):
    return _dt.datetime.fromtimestamp(ms / 1000.0, _dt.timezone.utc).isoformat().replace("+00:00", "Z")


def parse_faults(spec):
    out = []
    for tok in (spec or "").split(","):
        tok = tok.strip()
        if not tok:
            continue
        kind, _, arg = tok.partition(":")
        if kind in ("ok", "drop"):
            out.append({"kind": kind})
        elif kind in ("slow", "stall"):
            text = arg or ("2000" if kind == "slow" else "30000")
            if not (text.isascii() and text.isdigit() and len(text) <= 9 and int(text) <= MAX_WAIT_MS):
                raise ValueError("%s takes 0 to %d ms, not %r" % (kind, MAX_WAIT_MS, arg))
            out.append({"kind": kind, "ms": int(text)})
        elif kind.isascii() and kind.isdigit() and len(kind) <= 9:
            # 1xx is no final answer: a client would go on waiting.
            if not 200 <= int(kind) <= 599:
                raise ValueError("fault status %s is not a final HTTP status (200..599)" % kind)
            f = {"kind": "status", "status": int(kind)}
            if kind == "429":
                if arg not in ("", "none") and not header_value_ok(arg):
                    raise ValueError("Retry-After %r cannot be sent as a header value" % arg)
                f["retry_after"] = None if arg == "none" else (arg or "30")
            out.append(f)
        else:
            raise ValueError("unknown fault token %r" % tok)
    return out


def header_value_ok(text):
    """Printable ASCII only: what can go into a response header as it is (no
    line break that would start another header, nothing the HTTP layer
    cannot encode)."""
    return isinstance(text, str) and 0 < len(text) <= 64 and all(" " <= c <= "~" for c in text)


def check_script(items):
    """The body of POST /_mock/script: a list of responses the handler can
    send as they are. Raises ValueError with the reason otherwise."""
    if not isinstance(items, list):
        raise ValueError("script must be a JSON list")
    for n, r in enumerate(items):
        if not isinstance(r, dict):
            raise ValueError("script item %d is not an object" % n)
        status = r.get("status", 200)
        if not isinstance(status, int) or isinstance(status, bool) or not 200 <= status <= 599:
            raise ValueError("script item %d: status must be an integer 200..599" % n)
        if not isinstance(r.get("body", ""), str):
            raise ValueError("script item %d: body must be a string" % n)
        if not isinstance(r.get("drop", False), bool):
            raise ValueError("script item %d: drop must be true or false" % n)
        ra = r.get("retry_after")
        if ra is not None and (isinstance(ra, bool) or not isinstance(ra, (str, int, float))
                               or not header_value_ok(str(ra))):
            raise ValueError("script item %d: retry_after must be a number or a short string of "
                             "printable ASCII" % n)
    return items


def nested_deeper_than(doc, limit):
    """True when a parsed JSON document has more than `limit` levels of
    arrays and objects. Iterative: the checks further on recurse."""
    stack = [(doc, 1)]
    while stack:
        v, depth = stack.pop()
        if isinstance(v, (list, dict)):
            if depth > limit:
                return True
            stack.extend((x, depth + 1) for x in (v.values() if isinstance(v, dict) else v))
    return False


class MockState:
    def __init__(self, log_path=None, log_positions=False, date_tolerance_ms=5000, strict_date=False,
                 time_checks=True, software_names=None, log_contact=False):
        """software_names: the names to accept, or None for any non-blank
        string (each new one is then printed once)."""
        self.lock = threading.Lock()
        self.faults = {"telemetry": collections.deque(), "amateur": collections.deque(),
                       "listeners": collections.deque()}
        self.script = collections.deque()
        self.log_path = log_path
        self.log_positions = log_positions
        self.log_contact = log_contact
        self.date_tolerance_ms = date_tolerance_ms
        self.strict_date = strict_date
        self.time_checks = time_checks
        self.software_names = set(software_names) if software_names else None
        self.seen_software = set()
        self.stats = collections.Counter()
        self.records = []
        self.seq = 0
        if log_path:
            os.makedirs(os.path.dirname(os.path.abspath(log_path)) or ".", exist_ok=True)

    def next_seq(self):
        with self.lock:
            self.seq += 1
            return self.seq

    def next_fault(self, target):
        with self.lock:
            if self.script:
                return {"kind": "script", "response": self.script.popleft()}
            q = self.faults[target]
            return q.popleft() if q else None

    def note_software(self, doc):
        """Print each software_name the first time it arrives."""
        entries = doc if isinstance(doc, list) else [doc]
        names = {e["software_name"] for e in entries
                 if isinstance(e, dict) and isinstance(e.get("software_name"), str)}
        with self.lock:
            new = sorted(names - self.seen_software)
            self.seen_software |= names
        for name in new:
            sys.stderr.write("mock: software_name %r\n" % name)

    def log(self, rec):
        with self.lock:
            self.records.append(rec)
            if len(self.records) > MAX_RECORDS:
                del self.records[:len(self.records) - MAX_RECORDS]
            self.stats["requests"] += 1
            self.stats["status_%s" % rec.get("status")] += 1
            if self.log_path:
                with open(self.log_path, "a", encoding="utf-8") as f:
                    f.write(json.dumps(rec, sort_keys=True) + "\n")


def _redact(doc, keep_positions, keep_contact=False):
    """The document as it goes into the log: without the receiver's position
    and without the contact address, unless they were asked for. By key,
    wherever the key stands: a body of the wrong shape (a listener inside an
    array, an entry inside another object) is logged as well, and is just
    what a half-working uploader sends."""
    hide = {k for k, keep in (("uploader_position", keep_positions),
                              ("uploader_contact_email", keep_contact)) if not keep}
    if not hide:
        return doc

    def walk(v):        # the nesting was bounded when the body was parsed
        if isinstance(v, dict):
            return {k: (REDACTED if k in hide else walk(x)) for k, x in v.items()}
        if isinstance(v, list):
            return [walk(x) for x in v]
        return v

    return walk(doc)


def _entry_hash(entry):
    return hashlib.sha256(json.dumps(entry, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def validate_batch(entries, now_ms, time_checks=True, software_names=None, amateur=False):
    """Per-entry (errors, warnings) the way the mock answers them. `amateur`:
    the request came to /amateur/telemetry."""
    errors, warnings = [], []
    dfm_groups = collections.defaultdict(list)
    names = set(software_names) if software_names else None
    for i, e in enumerate(entries):
        if sondehub_check.is_amateur_entry(e) != amateur:
            errors.append((i, "%s entry sent to the %s endpoint" % (
                "an Amateur" if sondehub_check.is_amateur_entry(e) else "a radiosonde",
                "Amateur" if amateur else "radiosonde")))
            continue
        checker = sondehub_check.check_amateur if amateur else sondehub_check.check_telemetry
        for msg in checker(e, upload=True, software_names=names):
            errors.append((i, msg))
        if not isinstance(e, dict):
            continue
        if time_checks:
            ts = sondehub_check.parse_iso_utc(e.get("datetime"))
            if ts is not None and abs(ts - now_ms) > SERVER_DATETIME_WINDOW_MS:
                errors.append((i, "datetime more than 48 h from the server clock"))
        if e.get("type") == "DFM":
            dfm_groups[str(e.get("serial"))].append(i)
    for serial, idx in dfm_groups.items():
        high = any(isinstance(entries[i].get("alt"), (int, float)) and entries[i]["alt"] > DFM_ALT_TRAP_M
                   for i in idx)
        if high and len(idx) < DFM_Z_CHECK_MIN:
            for i in idx:
                errors.append((i, NOT_ADDING_DB))
    return errors, warnings


class Handler(http.server.BaseHTTPRequestHandler):
    server_version = "SondeHubMock/1"
    protocol_version = "HTTP/1.1"

    # ------------------------------------------------------------ plumbing

    @property
    def state(self):
        return self.server.state

    def log_message(self, fmt, *args):  # quiet; the JSONL log is the record
        if self.server.verbose:
            sys.stderr.write("mock: " + (fmt % args) + "\n")

    def _loopback(self):
        """Control endpoints answer this machine only: loopback, or the
        address the mock is bound to (this machine talking to its own LAN IP
        while the receiver under test uses that IP too), or an address named
        with --control-from (the receiver under test queues its own scripted
        faults)."""
        host = self.client_address[0]
        if host in ("127.0.0.1", "::1") or host.startswith("127."):
            return True
        if host in self.server.control_from:
            return True
        bound = self.server.server_address[0]
        return bound not in ("0.0.0.0", "::", "") and host == bound

    def _read_body(self):
        n = self.headers.get("Content-Length")
        if n is None:
            return None, "missing Content-Length (chunked uploads are not supported)"
        try:
            n = int(n)
        except ValueError:
            return None, "bad Content-Length"
        if n > MAX_BODY:
            return None, "body too large"
        data = b""
        while len(data) < n:
            chunk = self.rfile.read(n - len(data))
            if not chunk:
                break
            data += chunk
        if len(data) != n:
            return None, "truncated body"
        return data, None

    def _send(self, status, body=b"", content_type="application/json", extra=None):
        if isinstance(body, str):
            body = body.encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        self.end_headers()
        if body:
            self.wfile.write(body)
        return status

    def _drop(self):
        try:
            self.connection.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.close_connection = True

    # --------------------------------------------------------------- verbs

    def do_GET(self):
        path = urllib.parse.urlparse(self.path).path
        if path == "/_mock/stats" and self._loopback():
            with self.state.lock:
                body = json.dumps({"stats": dict(self.state.stats),
                                   "faults": {k: list(v) for k, v in self.state.faults.items()},
                                   "script": len(self.state.script),
                                   "software_names": sorted(self.state.seen_software)})
            self._send(200, body)
            return
        # An uploader never reads from SondeHub.
        self._send(405, json.dumps({"message": "GET is not part of the upload API"}))

    def do_POST(self):
        parsed = urllib.parse.urlparse(self.path)
        if not parsed.path.startswith("/_mock/") or not self._loopback():
            self._send(405, json.dumps({"message": "method not allowed"}))
            return
        if parsed.path == "/_mock/reset" and self.headers.get("Content-Length") is None:
            # Reset takes no body, so a request that announces none (as
            # `curl -X POST` sends it) is complete. The other control
            # endpoints need their body and its length. Whatever such a
            # request did send (a chunked body) is not read, so the
            # connection is not used again.
            body, err = b"", None
            self.close_connection = True
        else:
            body, err = self._read_body()
        if err:
            self._send(400, json.dumps({"message": err}))
            return
        q = urllib.parse.parse_qs(parsed.query)
        try:
            if parsed.path == "/_mock/faults":
                target = (q.get("target") or ["telemetry"])[0]
                if target not in self.state.faults:
                    raise ValueError("target must be telemetry, amateur or listeners")
                faults = parse_faults(body.decode())
                with self.state.lock:
                    self.state.faults[target].extend(faults)
                self._send(200, json.dumps({"queued": len(faults)}))
            elif parsed.path == "/_mock/script":
                items = check_script(json.loads(body.decode()))
                with self.state.lock:
                    self.state.script.extend(items)
                self._send(200, json.dumps({"queued": len(items)}))
            elif parsed.path == "/_mock/reset":
                with self.state.lock:
                    for v in self.state.faults.values():
                        v.clear()
                    self.state.script.clear()
                    self.state.stats.clear()
                    self.state.seen_software.clear()
                    self.state.records.clear()
                self._send(200, "{}")
            else:
                self._send(404, json.dumps({"message": "unknown control endpoint"}))
        except (ValueError, UnicodeDecodeError, RecursionError) as exc:
            self._send(400, json.dumps({"message": str(exc) or type(exc).__name__}))

    def do_PUT(self):
        path = urllib.parse.urlparse(self.path).path
        if path == "/sondes/telemetry":
            self._handle(target="telemetry")
        elif path == "/amateur/telemetry":
            self._handle(target="amateur")
        elif path == "/listeners":
            self._handle(target="listeners")
        else:
            body, _ = self._read_body()
            self._send(404, json.dumps({"message": "unknown endpoint %s" % path}))

    # ---------------------------------------------------------- handlers

    def _respond(self, rec, doc, target, problems, warnings, err, status, body=b"",
                 content_type="application/json", extra=None):
        """Record the request, then answer it. Answering first would let a
        sequential client's next request be recorded before this one when
        the handler threads race."""
        rec["status"] = status
        self._record(rec, doc, target, problems, warnings, err)
        self._send(status, body, content_type=content_type, extra=extra)

    def _handle(self, target):
        now = _now_ms()
        rec = {
            "seq": self.state.next_seq(),
            "ts": _iso(now),
            "client": self.client_address[0],
            "method": "PUT",
            "path": urllib.parse.urlparse(self.path).path,
            "headers": {k: self.headers.get(k) for k in
                        ("User-Agent", "Date", "Content-Encoding", "Content-Type", "Content-Length")},
        }
        fault = self.state.next_fault(target)
        rec["fault"] = fault
        body, err = self._read_body()
        warnings, problems = [], []
        date = self.headers.get("Date")
        telemetry = target in ("telemetry", "amateur")
        if telemetry:
            if not date:
                warnings.append("missing Date header")
            else:
                try:
                    skew = int(email.utils.parsedate_to_datetime(date).timestamp() * 1000) - now
                    rec["date_skew_ms"] = skew
                    if abs(skew) > self.state.date_tolerance_ms:
                        warnings.append("Date header %+d ms from the server clock" % skew)
                except (TypeError, ValueError, OverflowError):
                    problems.append("unparseable Date header %r" % date[:64])
        if (self.headers.get("Content-Type") or "").split(";")[0].strip() != "application/json":
            warnings.append("Content-Type is not application/json")
        doc = None
        if err is None:
            enc = (self.headers.get("Content-Encoding") or "").lower()
            raw = body
            try:
                if enc == "gzip":
                    d = zlib.decompressobj(16 + zlib.MAX_WBITS)
                    raw = d.decompress(body, MAX_INFLATED)
                    if d.unconsumed_tail or not d.eof:
                        raise ValueError("gzip body truncated or too large")
                    if d.unused_data:
                        raise ValueError("trailing bytes after the gzip member")
                elif enc:
                    raise ValueError("unsupported Content-Encoding %s" % enc)
                elif telemetry:
                    warnings.append("telemetry not gzipped (SondeHub asks for gzip bundles)")
                if target == "listeners" and enc:
                    warnings.append("listener document is normally sent uncompressed")
                rec["body_sha256"] = hashlib.sha256(raw).hexdigest()
                rec["body_bytes"] = len(body)
                rec["inflated_bytes"] = len(raw)
                doc = sondehub_check.parse_json(raw.decode("utf-8"))
                if nested_deeper_than(doc, MAX_NESTING):
                    doc = None
                    raise ValueError("JSON nested more than %d levels deep" % MAX_NESTING)
                if telemetry and isinstance(doc, list) and len(doc) > MAX_ENTRIES:
                    count, doc = len(doc), None
                    raise ValueError("%d entries in one request (at most %d)" % (count, MAX_ENTRIES))
            except RecursionError:
                err = "malformed body: JSON nested too deeply to read"
            except (ValueError, zlib.error, UnicodeDecodeError, EOFError) as exc:
                err = "malformed body: %s" % exc
        if fault and fault["kind"] == "stall":
            time.sleep(fault["ms"] / 1000.0)
        if fault and fault["kind"] == "slow":
            time.sleep(fault["ms"] / 1000.0)
        if fault and fault["kind"] == "drop":
            rec["status"] = "drop"
            self._record(rec, doc, target, problems, warnings, err)
            self._drop()
            return
        if err:
            self._respond(rec, doc, target, problems, warnings, err, 400, json.dumps({"message": err}))
            return
        entry_errors, entry_warnings = [], []
        try:
            if telemetry:
                if not isinstance(doc, list) or not doc:
                    problems.append("telemetry body must be a non-empty JSON array")
                else:
                    entry_errors, entry_warnings = validate_batch(doc, now, self.state.time_checks,
                                                                  self.state.software_names,
                                                                  amateur=target == "amateur")
            else:
                problems.extend(sondehub_check.check_listener(doc, self.state.software_names))
        except Exception as exc:  # noqa: BLE001
            # A body the checks themselves cannot digest is still a request
            # to answer and to log: the client learns that it was refused,
            # and the log shows what was sent.
            err = "body could not be checked (%s: %s)" % (type(exc).__name__, exc)
            self._respond(rec, doc, target, problems, warnings, err, 400, json.dumps({"message": err}))
            return
        self.state.note_software(doc)
        if self.state.strict_date and warnings:
            problems.extend(warnings)
        rec["entry_errors"] = [{"index": i, "message": m} for i, m in entry_errors]
        rec["warnings"] = warnings + [m for _, m in entry_warnings]
        rec["problems"] = problems
        # Response: an exact script, a forced status, or the validation verdict.
        if fault and fault["kind"] == "script":
            r = fault["response"]
            if r.get("drop"):
                rec["status"] = "drop"
                self._record(rec, doc, target, problems, warnings, err)
                self._drop()
                return
            extra = {}
            if r.get("retry_after") is not None:
                extra["Retry-After"] = str(r["retry_after"])
            self._respond(rec, doc, target, problems, warnings, err, int(r.get("status", 200)),
                          r.get("body", ""), content_type="application/json", extra=extra)
        elif fault and fault["kind"] == "status":
            st = fault["status"]
            extra = {}
            if st == 429 and fault.get("retry_after") is not None:
                extra["Retry-After"] = str(fault["retry_after"])
            if st == 202:
                body = json.dumps({"errors": [{"error_message": "mock: forced 202",
                                               "payload": doc[0] if isinstance(doc, list) and doc else doc}]})
            else:
                body = json.dumps({"message": "mock: forced %d" % st})
            self._respond(rec, doc, target, problems, warnings, err, st, body, extra=extra)
        elif problems:
            self._respond(rec, doc, target, problems, warnings, err, 400,
                          json.dumps({"message": "; ".join(problems)}))
        elif entry_errors or entry_warnings:
            errs = [{"error_message": m, "payload": doc[i]} for i, m in entry_errors]
            warns = [{"warning_message": m, "payload": doc[i]} for i, m in entry_warnings]
            self._respond(rec, doc, target, problems, warnings, err, 202,
                          json.dumps({"errors": errs, "warnings": warns}))
        else:
            self._respond(rec, doc, target, problems, warnings, err, 200,
                          "^v^ telm logged" if telemetry else "^v^ listener logged",
                          content_type="text/plain")

    def _record(self, rec, doc, target, problems, warnings, err):
        rec.setdefault("problems", problems)
        rec.setdefault("warnings", warnings)
        if err:
            rec["error"] = err
        keep, contact = self.state.log_positions, self.state.log_contact
        if target in ("telemetry", "amateur") and isinstance(doc, list):
            rec["entries"] = len(doc)
            rec["entry_sha256"] = [_entry_hash(e) for e in doc]
            rec["body"] = _redact(doc, keep, contact)
        elif doc is not None:
            rec["body"] = _redact(doc, keep, contact)
        self.state.log(rec)


class MockServer(http.server.ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self, addr, state, verbose=False, control_from=()):
        super().__init__(addr, Handler)
        self.state = state
        self.verbose = verbose
        self.control_from = frozenset(control_from)

    def server_bind(self):
        # HTTPServer.server_bind resolves socket.getfqdn(host), a reverse DNS
        # lookup that can stall for tens of seconds on an offline host.
        socketserver.TCPServer.server_bind(self)
        host, port = self.server_address[:2]
        self.server_name = host
        self.server_port = port


def make_server(bind="127.0.0.1", port=8080, state=None, tls_cert=None, tls_key=None, verbose=False,
                control_from=()):
    srv = MockServer((bind, port), state or MockState(), verbose=verbose, control_from=control_from)
    if tls_cert:
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.minimum_version = ssl.TLSVersion.TLSv1_2
        ctx.load_cert_chain(tls_cert, tls_key)
        srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
    return srv


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--bind", default="127.0.0.1",
                    help="address to bind (default 127.0.0.1, this machine only; give this machine's LAN "
                         "address to test a receiver on another device)")
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--log", help="append one JSON line per request to this file")
    ap.add_argument("--log-positions", action="store_true",
                    help="keep uploader_position in the log (it is the receiver's exact location)")
    ap.add_argument("--log-contact", action="store_true",
                    help="keep uploader_contact_email in the log")
    ap.add_argument("--faults", default="", help="fault queue for PUT /sondes/telemetry")
    ap.add_argument("--amateur-faults", default="", help="fault queue for PUT /amateur/telemetry")
    ap.add_argument("--listener-faults", default="", help="fault queue for PUT /listeners")
    ap.add_argument("--date-tolerance-ms", type=int, default=5000)
    ap.add_argument("--strict-date", action="store_true", help="answer 400 on Date problems")
    ap.add_argument("--no-time-checks", action="store_true", help="skip the 48 h datetime window")
    ap.add_argument("--expect-software", action="append", default=[],
                    help="accept only this software_name (repeatable). Default: any non-blank name, "
                         "each printed the first time it arrives")
    ap.add_argument("--control-from", action="append", default=[], metavar="IPV4",
                    help="also accept the /_mock/ control endpoints from this address (repeatable), for a "
                         "receiver under test that queues its own faults")
    ap.add_argument("--tls-cert", help="serve HTTPS with this certificate (PEM)")
    ap.add_argument("--tls-key", help="private key for --tls-cert")
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args(argv)
    state = MockState(args.log, args.log_positions, args.date_tolerance_ms, args.strict_date,
                      not args.no_time_checks, args.expect_software or None, args.log_contact)
    try:
        state.faults["telemetry"].extend(parse_faults(args.faults))
        state.faults["amateur"].extend(parse_faults(args.amateur_faults))
        state.faults["listeners"].extend(parse_faults(args.listener_faults))
    except ValueError as exc:
        ap.error(str(exc))
    srv = make_server(args.bind, args.port, state, args.tls_cert, args.tls_key, args.verbose,
                      control_from=args.control_from)
    scheme = "https" if args.tls_cert else "http"
    host, port = srv.server_address[:2]
    if args.bind not in ("127.0.0.1", "::1", "localhost"):
        sys.stderr.write("mock: listening beyond this machine on %s: anything that can reach that "
                         "address can send to it\n" % args.bind)
    sys.stderr.write("mock SondeHub on %s://%s:%d (log: %s)\n" % (scheme, host, port, args.log or "none"))
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        srv.server_close()
    return 0


if __name__ == "__main__":
    sys.exit(main())

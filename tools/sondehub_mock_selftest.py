#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Clive Blackledge
#
# Provenance: self-test of tools/sondehub_mock.py, driven by the C++ host
# driver (tools/sondehub_host_driver.cpp). Loopback only.
"""Run the C++ host driver against the local mock SondeHub and check both.

  sondehub_mock_selftest.py --driver BUILD/sondehub_host_driver --workdir DIR
                            [--vectors DIR/sync.tsv]

Needs Python 3.7 or newer; standard library only. --workdir is a scratch
directory of this script's own: it is deleted and made again at every run.
To keep that from hitting a directory of yours, the script deletes only a
directory that is empty or holds the file .sondehub_mock_selftest, which it
writes into the directories it makes. Any other existing directory is
refused with exit status 2, whatever its contents are called.

Stages: live (clean run), faults (500, drop, 429, 400, 202), stall (client
timeout), replay (every Kotlin sync.tsv request over HTTP, byte-identical
bodies), order (a sequential client's requests are recorded in its order, even
when recording the first one is slow), reset (POST /_mock/reset without a
body), malformed (requests the stand-in must answer, with 400 or with a 202
that names the entry, and log, instead of dropping the connection; faults
and scripts it could not apply are refused when they are set), names (any software name by default, the listed
ones with --expect-software; the contact address kept out of the log), and a
GET that must be refused. Exit 0 when every check passes.
"""
import argparse
import gzip
import hashlib
import json
import os
import shutil
import subprocess
import sys
import threading
import time
import http.client

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sondehub_check  # noqa: E402
import sondehub_mock  # noqa: E402

FAILURES = []


def check(cond, what):
    print(("  ok   " if cond else "  FAIL ") + what)
    if not cond:
        FAILURES.append(what)


MARKER = ".sondehub_mock_selftest"


def start_mock(log, faults="", time_checks=True, software_names=sondehub_check.SOFTWARE_NAMES):
    # The driver sends the names of the golden vectors, and these stages hold
    # it to them; the stand-in's own default is any non-blank name.
    state = sondehub_mock.MockState(log_path=log, date_tolerance_ms=10 ** 12, time_checks=time_checks,
                                    software_names=software_names)
    state.faults["telemetry"].extend(sondehub_mock.parse_faults(faults))
    srv = sondehub_mock.make_server("127.0.0.1", 0, state)
    th = threading.Thread(target=srv.serve_forever, daemon=True)
    th.start()
    return srv, state, "http://127.0.0.1:%d" % srv.server_address[1]


def run_driver(driver, args, timeout=90):
    p = subprocess.run([driver] + args, capture_output=True, text=True, timeout=timeout)
    if p.returncode != 0:
        print(p.stdout)
        print(p.stderr)
    return p.returncode, (json.loads(p.stdout.strip().splitlines()[-1]) if p.stdout.strip() else {})


def read_jsonl(path):
    if not os.path.exists(path):
        return []
    with open(path, encoding="utf-8") as f:
        return [json.loads(line) for line in f if line.strip()]


def telemetry_records(state):
    return [r for r in state.records if r.get("path") == "/sondes/telemetry"]


def entries_fresh(rec):
    """Every entry's time_received is inside [Date - 120 s, Date + 5 s]."""
    import email.utils
    date_ms = int(email.utils.parsedate_to_datetime(rec["headers"]["Date"]).timestamp() * 1000)
    for e in rec.get("body") or []:
        rx = sondehub_check.parse_iso_utc(e.get("time_received"))
        if rx is None or rx < date_ms - 120000 - 999 or rx > date_ms + 5000:
            return False
    return True


def dfm_groups_safe(rec):
    groups = {}
    for e in rec.get("body") or []:
        if e.get("type") == "DFM":
            groups.setdefault(e.get("serial"), []).append(e)
    for frames in groups.values():
        if any(f.get("alt", 0) > 2500 for f in frames) and len(frames) < 11:
            return False
    return True


def stage_live(driver, work):
    print("live: clean run")
    d = os.path.join(work, "live")
    os.makedirs(d, exist_ok=True)
    srv, state, url = start_mock(os.path.join(d, "mock.jsonl"))
    try:
        rc, s = run_driver(driver, ["--base-url", url, "--scenario", "live", "--seconds", "240", "--out", d])
    finally:
        srv.shutdown()
        srv.server_close()
    check(rc == 0, "driver exit status 0")
    tel = telemetry_records(state)
    sent = [r for r in read_jsonl(os.path.join(d, "requests.jsonl")) if r["path"] == "/sondes/telemetry"]
    check(len(tel) == s.get("requests") and len(tel) >= 10, "mock saw every telemetry request (%d)" % len(tel))
    check(all(r["status"] == 200 for r in tel), "every bundle answered 200")
    check(all(not r.get("entry_errors") and not r.get("problems") for r in tel), "no entry failed validation")
    check(all(r["headers"].get("Content-Encoding") == "gzip" for r in tel), "every bundle gzipped")
    check(all(r["headers"].get("User-Agent", "").startswith("SondeFox-P4/0.1.0 (") for r in tel),
          "User-Agent names SondeFox-P4")
    check([r.get("body_sha256") for r in tel] ==
          [hashlib.sha256(x["json"].encode("utf-8")).hexdigest() for x in sent],
          "inflated bodies are byte-identical to what the C++ encoder wrote")
    total = sum(r.get("entries", 0) for r in tel)
    check(total == s.get("uploaded"), "entries received %d == uploaded %s" % (total, s.get("uploaded")))
    check(all(entries_fresh(r) for r in tel), "no entry older than 120 s at its Date")
    check(all(dfm_groups_safe(r) for r in tel), "no DFM group below 11 frames above 2500 m")
    body = [e for r in tel for e in r.get("body") or []]
    check(all(e.get("software_name") == "SondeFox-P4" for e in body), "software_name SondeFox-P4")
    check(all(e.get("uploader_position") == "[redacted]" for e in body), "receiver position redacted in the log")
    check(not any(e.get("type") == "M20" and "sats" in e for e in body), "sats < 4 omitted (M20)")
    check(any(e.get("type") == "DFM" for e in body) and any(e.get("type") == "RS41" for e in body),
          "RS41 and DFM both uploaded")
    lis = [r for r in state.records if r.get("path") == "/listeners"]
    check(len(lis) >= 1 and all(r["status"] == 200 for r in lis), "listener PUT accepted (%d)" % len(lis))
    check(all(isinstance(r.get("body"), dict) and r["body"].get("mobile") is False for r in lis),
          "listener document is a fixed station")
    return s


def stage_faults(driver, work):
    print("faults: 500, drop, 429:20, ok, 400, 202")
    d = os.path.join(work, "faults")
    os.makedirs(d, exist_ok=True)
    srv, state, url = start_mock(os.path.join(d, "mock.jsonl"), faults="500,drop,429:20,ok,400,202,ok")
    try:
        rc, s = run_driver(driver, ["--base-url", url, "--scenario", "live", "--seconds", "300", "--out", d])
    finally:
        srv.shutdown()
        srv.server_close()
    check(rc == 0, "driver exit status 0")
    tel = telemetry_records(state)
    statuses = [r["status"] for r in tel]
    check(statuses[:7] == [500, "drop", 429, 200, 400, 202, 200], "mock answered %s" % statuses[:7])
    import email.utils
    dates = [int(email.utils.parsedate_to_datetime(r["headers"]["Date"]).timestamp()) for r in tel]
    check(dates[1] - dates[0] >= 15, "first retry waited the 15 s backoff (%d s)" % (dates[1] - dates[0]))
    check(dates[2] - dates[1] >= 30, "second retry waited 30 s (%d s)" % (dates[2] - dates[1]))
    check(dates[3] - dates[2] >= 20, "429 Retry-After 20 s honoured (%d s)" % (dates[3] - dates[2]))
    check(s.get("transport_errors", 0) >= 1, "the dropped connection surfaced as a transport error")
    check(s.get("rejected", 0) >= 1, "the 400 batch was dropped, not retried (%s frames)" % s.get("rejected"))
    check(s.get("accepted_with_issues") == 1, "the 202 was terminal")
    check(all(entries_fresh(r) for r in tel), "no entry older than 120 s at its Date, even after retries")
    sent = [r for r in read_jsonl(os.path.join(d, "requests.jsonl")) if r["path"] == "/sondes/telemetry"]
    # The batch the 400 rejected must not be sent again.
    if len(sent) > 5:
        rejected = set(json.dumps(e, sort_keys=True) for e in json.loads(sent[4]["json"]))
        later = set(json.dumps(e, sort_keys=True) for x in sent[5:] for e in json.loads(x["json"]))
        check(not (rejected & later), "no frame of the 400 batch was resent")


def stage_stall(driver, work):
    print("stall: the mock stalls 2.5 s, the client times out after 1 s")
    d = os.path.join(work, "stall")
    os.makedirs(d, exist_ok=True)
    srv, state, url = start_mock(os.path.join(d, "mock.jsonl"), faults="stall:2500")
    try:
        rc, s = run_driver(driver, ["--base-url", url, "--scenario", "live", "--seconds", "120",
                                    "--timeout-ms", "1000", "--out", d])
    finally:
        srv.shutdown()
        srv.server_close()
    check(rc == 0, "driver exit status 0")
    sent = [r for r in read_jsonl(os.path.join(d, "requests.jsonl")) if r["path"] == "/sondes/telemetry"]
    check(len(sent) >= 2 and sent[0]["status"] == 0 and sent[0]["outcome"] == "error",
          "the stalled request timed out as a transport error")
    check(any(x["status"] == 200 for x in sent[1:]), "the retry after the timeout succeeded")


def stage_replay(driver, work, vectors, name="replay"):
    print("%s: Kotlin %s requests over HTTP" % (name, os.path.basename(vectors)))
    d = os.path.join(work, name)
    os.makedirs(d, exist_ok=True)
    srv, state, url = start_mock(os.path.join(d, "mock.jsonl"), time_checks=False)
    try:
        rc, s = run_driver(driver, ["--base-url", url, "--scenario", "replay", "--vectors", vectors, "--out", d])
    finally:
        srv.shutdown()
        srv.server_close()
    check(rc == 0, "driver replay exit 0 (bodies and statuses match the vector)")
    want = []
    with open(vectors, encoding="utf-8") as f:
        for line in f:
            c = line.rstrip("\n").split("\t")
            if c[0] == "Q":
                want.append((c[1], hashlib.sha256(sondehub_check._pct(c[5]).encode("utf-8")).hexdigest()))
    # Both telemetry destinations, in the order the mock saw them.
    tel = [r for r in state.records if r.get("path") in ("/sondes/telemetry", "/amateur/telemetry")]
    check(len(tel) == len(want) == s.get("requests"), "%d requests, as in the vector" % len(tel))
    check([(r.get("path"), r.get("body_sha256")) for r in tel] == want,
          "every request reached the path the Kotlin used, with the Kotlin request body")
    return tel


def stage_replay_amateur(driver, work, vectors):
    """sync_amateur.tsv: two destinations, up to two requests per flush."""
    tel = stage_replay(driver, work, vectors, name="replay_amateur")
    amateur = [r for r in tel if r.get("path") == "/amateur/telemetry"]
    sondes = [r for r in tel if r.get("path") == "/sondes/telemetry"]
    check(len(amateur) > 20 and len(sondes) > 20, "%d Amateur and %d radiosonde requests" % (len(amateur), len(sondes)))
    mixed = 0
    for r in tel:
        want_amateur = r.get("path") == "/amateur/telemetry"
        body = r.get("body")
        if isinstance(body, list) and any(sondehub_check.is_amateur_entry(e) != want_amateur for e in body):
            mixed += 1
    check(mixed == 0, "no request mixes the two schemas or reaches the other destination")
    # Whatever the scripted status was, the mock's own verdict on every
    # Amateur entry it received is clean.
    bad = sum(1 for r in amateur if r.get("entry_errors"))
    check(bad == 0, "the mock found no schema problem in any Amateur entry (%d requests with one)" % bad)


def stage_record_order(work):
    """A server that answered before it recorded would let a sequential
    client's next request (a new connection, a new handler thread) be
    recorded first. Recording the first request is made slow here; the
    records must still follow the request order."""
    print("order: records follow a sequential client's request order")

    class SlowFirst(sondehub_mock.MockState):
        def log(self, rec):
            body = rec.get("body")
            if isinstance(body, dict) and body.get("uploader_callsign") == "ORDER-0":
                time.sleep(0.3)
            super().log(rec)

    state = SlowFirst(log_path=os.path.join(work, "order.jsonl"), date_tolerance_ms=10 ** 12)
    srv = sondehub_mock.make_server("127.0.0.1", 0, state)
    th = threading.Thread(target=srv.serve_forever, daemon=True)
    th.start()
    try:
        for i in range(4):
            doc = json.dumps({"software_name": "SondeFox-P4", "software_version": "0.1.0",
                              "uploader_callsign": "ORDER-%d" % i, "uploader_position": [48.0, 7.0, 200.0],
                              "uploader_antenna": "test", "uploader_radio": "test", "mobile": False})
            conn = http.client.HTTPConnection("127.0.0.1", srv.server_address[1], timeout=5)
            conn.request("PUT", "/listeners", body=doc,
                         headers={"Content-Type": "application/json", "Connection": "close"})
            conn.getresponse().read()
            conn.close()
    finally:
        srv.shutdown()
        srv.server_close()
    got = [(r.get("body") or {}).get("uploader_callsign") for r in state.records]
    check(got == ["ORDER-%d" % i for i in range(4)], "records in request order %r" % got)
    check([r.get("seq") for r in state.records] == [1, 2, 3, 4], "arrival numbers 1..4")


def stage_control_from():
    """--control-from lets the receiver under test queue its own
    faults; everyone else still gets 405 on /_mock/ (checked on the access
    rule itself: this host has no second address to connect from)."""
    print("control: /_mock/ endpoints answer loopback, the bound address and --control-from only")

    class Fake:
        pass

    def allowed(client, bound, control_from):
        h = Fake()
        h.client_address = (client, 40000)
        h.server = Fake()
        h.server.server_address = (bound, 8080)
        h.server.control_from = frozenset(control_from)
        return sondehub_mock.Handler._loopback(h)

    check(allowed("127.0.0.1", "0.0.0.0", ()), "loopback allowed")
    check(not allowed("192.0.2.7", "0.0.0.0", ()), "a LAN client refused by default")
    check(allowed("192.0.2.7", "0.0.0.0", ["192.0.2.7"]), "the --control-from address allowed")
    check(not allowed("192.0.2.8", "0.0.0.0", ["192.0.2.7"]), "another LAN client still refused")
    check(allowed("192.0.2.1", "192.0.2.1", ()), "the bound address allowed")


def stage_reset_without_body(work):
    print("reset: POST /_mock/reset needs no body and no Content-Length")
    srv, state, url = start_mock(os.path.join(work, "reset.jsonl"))
    codes = []
    try:
        with state.lock:
            state.faults["telemetry"].extend(sondehub_mock.parse_faults("500,500"))
        # Three ways to send nothing: no Content-Length at all (what
        # `curl -X POST` does), Content-Length: 0, and an empty JSON object.
        for body in (None, b"", b"{}"):
            conn = http.client.HTTPConnection("127.0.0.1", srv.server_address[1], timeout=5)
            conn.putrequest("POST", "/_mock/reset")
            if body is not None:
                conn.putheader("Content-Length", str(len(body)))
            conn.putheader("Connection", "close")
            conn.endheaders(body if body else None)
            resp = conn.getresponse()
            codes.append(resp.status)
            resp.read()
            conn.close()
            if body is None:
                with state.lock:
                    left = len(state.faults["telemetry"])
                check(left == 0, "the queued faults are gone after a reset without a body")
        # The endpoints that do take a body still insist on its length.
        conn = http.client.HTTPConnection("127.0.0.1", srv.server_address[1], timeout=5)
        conn.putrequest("POST", "/_mock/faults")
        conn.putheader("Connection", "close")
        conn.endheaders()
        resp = conn.getresponse()
        codes.append(resp.status)
        resp.read()
        conn.close()
    finally:
        srv.shutdown()
        srv.server_close()
    check(codes[:3] == [200, 200, 200], "reset answered 200 three times %r" % codes[:3])
    check(codes[3:] == [400], "a faults request without Content-Length answered 400")


def _request(port, method, path, body=None, headers=None):
    """One request on loopback. Returns (status, body text), or (None, "")
    when the server closed the connection without an answer."""
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
    if isinstance(body, str):
        body = body.encode("utf-8")
    try:
        conn.request(method, path, body=body, headers=dict(headers or {}, Connection="close"))
        resp = conn.getresponse()
        return resp.status, resp.read().decode("utf-8", errors="replace")
    except (http.client.HTTPException, OSError):
        return None, ""
    finally:
        conn.close()


# A contact address for the listener documents below, on the domain reserved
# for examples. Put together here so that no line of this file is an address.
CONTACT = "@".join(("someone", "example.org"))


def _listener(**changes):
    doc = {"software_name": "my-receiver", "software_version": "1.0", "uploader_callsign": "N0CALL-1",
           "uploader_position": [48.0, 7.0, 200.0], "uploader_antenna": "test", "uploader_radio": "test",
           "uploader_contact_email": CONTACT, "mobile": False}
    doc.update(changes)
    return doc


def stage_malformed(work):
    print("malformed: a request the stand-in cannot use is answered (400, or 202 per entry) and logged")
    srv, state, url = start_mock(os.path.join(work, "malformed.jsonl"), software_names=None)
    port = srv.server_address[1]
    js = {"Content-Type": "application/json"}
    try:
        cases = [
            ("an Amateur entry whose modulation is an object", "/amateur/telemetry",
             json.dumps([{"modulation": {"x": 1}, "software_name": "my-receiver"}]), (202,)),
            ("a telemetry entry whose software_name is an array", "/sondes/telemetry",
             json.dumps([{"software_name": []}]), (202,)),
            ("a telemetry entry whose manufacturer and type are objects", "/sondes/telemetry",
             json.dumps([{"software_name": "x", "manufacturer": {}, "type": []}]), (202,)),
            ("a number too large for a double", "/sondes/telemetry",
             '[{"software_name": "x", "alt": 1e400}]', (400,)),
            ("more entries than a request may hold", "/sondes/telemetry",
             "[" + ",".join(["0"] * (sondehub_mock.MAX_ENTRIES + 1)) + "]", (400,)),
            ("a listener whose software_name is an array", "/listeners",
             json.dumps(_listener(software_name=[])), (400,)),
            ("a body nested 100000 arrays deep", "/sondes/telemetry", "[" * 100000, (400,)),
            ("a body nested 40 arrays deep", "/sondes/telemetry", "[" * 40 + "]" * 40, (400,)),
        ]
        for what, path, body, want in cases:
            before = len(state.records)
            status, text = _request(port, "PUT", path, body, js)
            check(status in want, "%s: answered %s" % (what, status))
            check(len(state.records) == before + 1, "%s: logged" % what)
        # A Date header that no clock can hold.
        before = len(state.records)
        status, text = _request(port, "PUT", "/sondes/telemetry", json.dumps([{"software_name": "x"}]),
                                dict(js, Date="1 Jan 99999999999999 00:00:00 GMT"))
        check(status == 400 and len(state.records) == before + 1,
              "a Date header with a year beyond any clock: answered %s and logged" % status)
        # A document of the wrong shape is logged too, without the position
        # and the contact address wherever they stand in it.
        for what, path, body in (
                ("a listener inside an array", "/listeners", [_listener()]),
                ("a listener inside another object", "/listeners", {"wrapped": _listener()}),
                ("an array of arrays", "/sondes/telemetry", [[_listener()]])):
            before = len(state.records)
            status, text = _request(port, "PUT", path, json.dumps(body), js)
            logged = json.dumps(state.records[-1].get("body"))
            check(status in (202, 400) and len(state.records) == before + 1
                  and CONTACT not in logged and "48.0" not in logged and sondehub_mock.REDACTED in logged,
                  "%s: answered %s, logged without position and address" % (what, status))
        # The control side: a script or a fault the handler could not send is
        # refused when it is posted, not when the next upload meets it.
        for what, path, body in [
                ("a script item that is not an object", "/_mock/script", "[1]"),
                ("a script status that is not a number", "/_mock/script", '[{"status": "abc"}]'),
                ("a script body that is not a string", "/_mock/script", '[{"body": 5}]'),
                ("a script that is not JSON", "/_mock/script", "{"),
                ("a fault status of 99", "/_mock/faults", "99"),
                ("a fault status of 100, which is no final answer", "/_mock/faults", "100"),
                ("a negative slow", "/_mock/faults", "slow:-5"),
                ("a stall beyond any wait", "/_mock/faults", "stall:99999999999999999999999"),
                ("a Retry-After that is not ASCII", "/_mock/faults", "429:\u20ac".encode("utf-8")),
                ("a script Retry-After that is not ASCII", "/_mock/script", '[{"retry_after": "\u20ac"}]'),
                ("a script Retry-After with a line break", "/_mock/script",
                 '[{"retry_after": "5\\r\\nX-Injected: 1"}]'),
                ("a fault status of 1000", "/_mock/faults", "1000"),
                ("a fault status of 0", "/_mock/faults", "0")]:
            status, text = _request(port, "POST", path, body)
            check(status == 400, "%s: refused with 400 (%s)" % (what, status))
        status, text = _request(port, "PUT", "/listeners", json.dumps(_listener()), js)
        check(status == 200, "after all of that a good listener document is answered 200 (%s)" % status)
        status, text = _request(port, "POST", "/_mock/script", '[{"status": 503, "body": "busy"}]')
        check(status == 200, "a well-formed script is accepted")
        status, text = _request(port, "PUT", "/listeners", json.dumps(_listener()), js)
        check(status == 503 and text == "busy", "and used for the next request (%s)" % status)
    finally:
        srv.shutdown()
        srv.server_close()
    logged = read_jsonl(os.path.join(work, "malformed.jsonl"))
    check(len(logged) == len(state.records) and len(logged) == 14, "every request is in the log file (%d)" % len(logged))


def stage_names(work):
    print("names: any software name by default, the listed ones with --expect-software")
    srv, state, url = start_mock(os.path.join(work, "names.jsonl"), software_names=None)
    port = srv.server_address[1]
    js = {"Content-Type": "application/json"}
    try:
        status, _ = _request(port, "PUT", "/listeners", json.dumps(_listener()), js)
        check(status == 200, "a name of the uploader's own is accepted (%s)" % status)
        status, _ = _request(port, "PUT", "/listeners", json.dumps(_listener(software_name="  ")), js)
        check(status == 400, "a blank name is not (%s)" % status)
        status, text = _request(port, "GET", "/_mock/stats")
        check(status == 200 and json.loads(text).get("software_names") == ["  ", "my-receiver"],
              "/_mock/stats lists the names seen")
    finally:
        srv.shutdown()
        srv.server_close()
    body = state.records[0].get("body") or {}
    check(body.get("uploader_contact_email") == sondehub_mock.REDACTED
          and body.get("uploader_position") == sondehub_mock.REDACTED,
          "contact address and position are kept out of the log")
    check(body.get("uploader_callsign") == "N0CALL-1", "the callsign stays in it")
    with open(os.path.join(work, "names.jsonl"), encoding="utf-8") as f:
        check("example.org" not in f.read(), "the address is not in the log file either")
    srv, state, url = start_mock(os.path.join(work, "names2.jsonl"), software_names=["my-receiver"])
    port = srv.server_address[1]
    state.log_contact = True
    try:
        status, _ = _request(port, "PUT", "/listeners", json.dumps(_listener()), js)
        check(status == 200, "with a list, a listed name is accepted (%s)" % status)
        status, _ = _request(port, "PUT", "/listeners", json.dumps(_listener(software_name="other")), js)
        check(status == 400, "and another is refused (%s)" % status)
    finally:
        srv.shutdown()
        srv.server_close()
    check((state.records[0].get("body") or {}).get("uploader_contact_email") == CONTACT,
          "--log-contact keeps the address")


def prepare_workdir(path):
    """Make `path` an empty directory of this script's own. Returns a reason
    when it will not. An existing directory is deleted only when it is empty
    or holds the marker file this script wrote when it made the directory;
    the names of its entries prove nothing and are not looked at."""
    if not path or not path.strip():
        return "--workdir needs the name of a directory (an empty name would be the current one)"
    path = os.path.abspath(path)
    if path == os.path.abspath(os.getcwd()) or path == os.path.abspath(os.sep):
        return "%s is the current or the root directory: name a directory of its own" % path
    if os.path.lexists(path):
        if not os.path.isdir(path) or os.path.islink(path):
            return "%s exists and is not a directory" % path
        entries = os.listdir(path)
        marker = os.path.join(path, MARKER)
        if entries and not (os.path.isfile(marker) and not os.path.islink(marker)):
            return ("%s is not empty and was not made by this script (no %s in it): "
                    "it would be deleted. Name a directory that does not exist yet." % (path, MARKER))
        shutil.rmtree(path)
    os.makedirs(path)
    with open(os.path.join(path, MARKER), "w", encoding="utf-8") as f:
        f.write("scratch directory of sondehub_mock_selftest.py; deleted at its next run\n")
    return None


def stage_workdir_guard(work):
    print("workdir: a directory this script did not make is not deleted")
    own = os.path.join(work, "guard-own")
    check(prepare_workdir(own) is None and os.path.exists(os.path.join(own, MARKER)), "a new directory is made and marked")
    with open(os.path.join(own, "left-over"), "w") as f:
        f.write("x")
    check(prepare_workdir(own) is None and not os.path.exists(os.path.join(own, "left-over")),
          "a marked directory is emptied")
    foreign = os.path.join(work, "guard-foreign")
    os.makedirs(foreign)
    with open(os.path.join(foreign, "notes.txt"), "w") as f:
        f.write("mine")
    reason = prepare_workdir(foreign)
    check(reason is not None and os.path.exists(os.path.join(foreign, "notes.txt")),
          "a directory with someone's file in it is refused and left alone")
    empty = os.path.join(work, "guard-empty")
    os.makedirs(empty)
    check(prepare_workdir(empty) is None, "an empty directory is taken")
    # Entries with the names this script uses prove nothing: without the
    # marker such a directory is someone's, and stays.
    lookalike = os.path.join(work, "guard-lookalike")
    os.makedirs(os.path.join(lookalike, "live", "deep"))
    with open(os.path.join(lookalike, "live", "deep", "data.txt"), "w") as f:
        f.write("mine")
    with open(os.path.join(lookalike, "order.jsonl"), "w") as f:
        f.write("{}\n")
    check(prepare_workdir(lookalike) is not None
          and os.path.exists(os.path.join(lookalike, "live", "deep", "data.txt")),
          "a directory whose entries only have this script's names is refused and left alone")
    check(prepare_workdir("") is not None and prepare_workdir("  ") is not None,
          "an empty name is refused")
    check(prepare_workdir(".") is not None and prepare_workdir(os.getcwd()) is not None,
          "the current directory is refused")


def stage_get_refused(work):
    print("get: the upload API is never read")
    srv, state, url = start_mock(os.path.join(work, "get.jsonl"))
    try:
        # http.client directly: no proxy discovery, loopback only.
        conn = http.client.HTTPConnection("127.0.0.1", srv.server_address[1], timeout=5)
        conn.request("GET", "/sondes/telemetry?duration=1h", headers={"Connection": "close"})
        resp = conn.getresponse()
        code = resp.status
        resp.read()
        conn.close()
    finally:
        srv.shutdown()
        srv.server_close()
    check(code == 405, "GET answered 405")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--driver", required=True, help="the built sondehub_host_driver")
    ap.add_argument("--workdir", required=True,
                    help="scratch directory; deleted and made again at every run (refused when it is "
                         "not empty and not this script's own)")
    ap.add_argument("--vectors", help="unpacked sync.tsv for the replay stage")
    args = ap.parse_args()
    reason = prepare_workdir(args.workdir)
    if reason:
        print("selftest: " + reason, file=sys.stderr)
        return 2
    stage_live(args.driver, args.workdir)
    stage_faults(args.driver, args.workdir)
    stage_stall(args.driver, args.workdir)
    if args.vectors:
        stage_replay(args.driver, args.workdir, args.vectors)
        amateur_vectors = os.path.join(os.path.dirname(args.vectors), "sync_amateur.tsv")
        if os.path.exists(amateur_vectors):
            stage_replay_amateur(args.driver, args.workdir, amateur_vectors)
    stage_record_order(args.workdir)
    stage_control_from()
    stage_reset_without_body(args.workdir)
    stage_malformed(args.workdir)
    stage_names(args.workdir)
    stage_workdir_guard(args.workdir)
    stage_get_refused(args.workdir)
    print("selftest: %s (%d failure(s))" % ("PASS" if not FAILURES else "FAIL", len(FAILURES)))
    return 1 if FAILURES else 0


if __name__ == "__main__":
    sys.exit(main())

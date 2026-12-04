# Tools reference

The files in `tools/`: what each does, its command line, its exit status
and the CTest entry that runs it. It is for someone running the tests by
hand or wiring the tools into another build. The Python tools need Python 3
and its standard library only. Their own help says 3.7 or newer; here they
were run with Python 3.11 and 3.12 only. The stand-in server is `sondehub_mock.py`:
file names and test names say "mock".

| File | Purpose | CTest entries |
|---|---|---|
| `gunzip.py` | unpack one test vector into the build tree | `app_sondehub_unpack_<name>` (nine) |
| `gen_geo_vectors.py` | write the geodesy reference values | none; `app_geo` reads its output |
| `sondehub_check.py` | independent checker of upload documents | `app_sondehub_check`, `app_gzip_python` |
| `sondehub_mock.py` | local stand-in for the SondeHub upload API | none directly; `app_sondehub_mock` imports it |
| `sondehub_mock_selftest.py` | run the host driver against the stand-in and check both | `app_sondehub_mock` |
| `sondehub_host_driver.cpp` | the upload core over real sockets, as a device would drive it | `app_sondehub_mock` (target `sondehub_host_driver`) |
| `check_docs.py` | checks the links and the markers of the documents and, with `--run`, runs the shell blocks they show | none; the CI's `documents` job |
| `doxygen_filter.py` | input filter of `docs/Doxyfile` | none; the `docs` workflow |

The block below unpacks the vectors, checks them and runs the self-test, all
on `127.0.0.1`:

<!-- verify: run; expect 1 lines /^selftest: PASS/ -->
```sh
work=$(mktemp -d)
for v in format payload gates drive response sync listener amateur sync_amateur; do
    python3 tools/gunzip.py "testdata/golden/sondehub/$v.tsv.gz" "$work/$v.tsv"
done
python3 tools/sondehub_check.py --vectors "$work"
python3 tools/sondehub_mock_selftest.py --driver build/sondehub_host_driver \
    --workdir "$work/selftest" --vectors "$work/sync.tsv"
```

## `gunzip.py`

```text
gunzip.py <in.gz> <out>
```

Decompresses `<in.gz>` to `<out>`. Exit status 0; an uncaught Python
exception (status 1) when an argument is missing or a file cannot be read or
written.

## `gen_geo_vectors.py`

```text
python3 gen_geo_vectors.py > testdata/golden/app/geo_vectors.csv
```

No arguments. Writes the CSV described in
[vector-formats.md](vector-formats.md) to standard output; exit status 0.
`python3 tools/gen_geo_vectors.py | cmp - testdata/golden/app/geo_vectors.csv`
reported no difference with Python 3.11.5 on macOS; other platforms were not
compared.

## `sondehub_check.py`

```text
sondehub_check.py --vectors DIR
sondehub_check.py --jsonl FILE [--jsonl FILE ...]
sondehub_check.py --gunzip A.gz [B.gz ...] --expect FILE
```

| Option | Check |
|---|---|
| `--vectors DIR` | the unpacked vectors in `DIR`: the entries of `payload.tsv` and `amateur.tsv` structurally, the listener documents of `payload.tsv` and `listener.tsv`, and every request of `sync.tsv` and `sync_amateur.tsv` as a sent request (one schema per request, at its own path) |
| `--jsonl FILE` | one telemetry entry per line, structurally (repeatable) |
| `--gunzip ... --expect FILE` | every named gzip file inflates to the bytes of `FILE` |

The options combine. Each problem is printed with its file and line, then
`problems: N`. Exit status 0 when `N` is 0, 1 otherwise, 2 for a usage error
(no option given, `--gunzip` without `--expect`). `app_sondehub_check` runs
`--vectors` with `--jsonl` on the payloads `app_sondehub_payload_dump`
wrote; `app_gzip_python` runs `--gunzip` and exists only when CMake found
zlib.

## `sondehub_mock.py`

```text
sondehub_mock.py [--bind ADDR] [--port N] [--log FILE] [--log-positions]
                 [--log-contact]
                 [--faults LIST] [--amateur-faults LIST] [--listener-faults LIST]
                 [--date-tolerance-ms N] [--strict-date] [--no-time-checks]
                 [--expect-software NAME] [--control-from IPV4]
                 [--tls-cert PEM --tls-key PEM] [--verbose]
```

| Option | Default | Effect |
|---|---|---|
| `--bind`, `--port` | `127.0.0.1`, 8080 | listening address; port 0 lets the system choose; the URL is printed on standard error |
| `--log FILE` | none | append one JSON line per upload request |
| `--log-positions` | off | keep `uploader_position` in the log instead of `"[redacted]"`, wherever in the document the key stands |
| `--log-contact` | off | keep `uploader_contact_email` in the log; the uploader's callsign is always kept |
| `--faults`, `--amateur-faults`, `--listener-faults` | empty | fault queue for `/sondes/telemetry`, `/amateur/telemetry`, `/listeners`: comma list of `ok`, a status 200..599, `429[:<secs>\|:none]` (30 s when left out), `drop`, `slow[:<ms>]` (2000), `stall[:<ms>]` (30000); a wait is at most 600000 ms |
| `--date-tolerance-ms` | 5000 | `Date` skew that is logged as a warning |
| `--strict-date` | off | warnings become faults of the request (400) |
| `--no-time-checks` | off | skip the check that `datetime` is within 48 h of the server clock |
| `--expect-software NAME` | any non-blank name | accept only this `software_name` (repeatable); an entry with another gets a 202 "unexpected software_name". Without it each new name is printed once |
| `--control-from IPV4` | none | also answer the `/_mock/` endpoints to this address (repeatable) |
| `--tls-cert`, `--tls-key` | none | serve HTTPS (TLS 1.2 or newer) with this certificate |
| `--verbose` | off | print each request line on standard error |

It accepts `PUT` on the three upload paths and the control endpoints listed
in [the stand-in server guide](../guides/stand-in-server.md). A request body
may hold at most 4 MiB, 32 MiB inflated, and at most 5000 entries; the
newest 20000 records are kept in memory, the log file keeps them all.
Answers: 200 for a valid request, 202 with an `errors` list for entry-level
problems, 400 with the reason for a malformed request (which is logged like
any other), 404 for another `PUT` path, 405 for any other `GET` and for a
`POST` outside `/_mock/`, 501 for any other method. A fault or script it
could not apply is refused with 400 when it is set. It runs until interrupted and returns 0 after a keyboard
interrupt; a usage error gives status 2.

## `sondehub_mock_selftest.py`

```text
sondehub_mock_selftest.py --driver BUILD/sondehub_host_driver --workdir DIR
                          [--vectors DIR/sync.tsv]
```

`--workdir` is a scratch directory of the script's own: it is deleted and
made again at every run. The script deletes only a directory that is empty
or holds the marker file it writes into the directories it makes; any other
existing directory is refused with exit status 2. Without `--vectors` the replay
stages are left out; `sync_amateur.tsv` is replayed too when it lies beside
`sync.tsv`. One line per check (`ok` or `FAIL`), then `selftest: PASS` or
`selftest: FAIL`. Exit status 0 when every check passed, 1 otherwise. CTest
gives `app_sondehub_mock` a timeout of 120 s.

## `sondehub_host_driver.cpp`

Built as `sondehub_host_driver` when the tests are on and the platform is
UNIX. With zlib found at configure time it deflates through zlib, otherwise
through `StaticStoredDeflater`.

```text
sondehub_host_driver --base-url http://127.0.0.1:PORT [--scenario live]
    [--seconds 240] [--policy api|parity] [--timeout-ms 3000] [--out DIR] [--stored]
sondehub_host_driver --base-url http://127.0.0.1:PORT --scenario replay
    --vectors DIR/sync.tsv [--timeout-ms 3000] [--out DIR] [--stored]
sondehub_host_driver --help
```

| Option | Effect |
|---|---|
| `--base-url` | checked with `check_base_url()` and `insecure_host` = `127.0.0.1`; `https://` is refused |
| `--scenario live` | three synthetic sondes on a virtual clock for `--seconds`; a flush every 15 s, a listener tick every 10 s |
| `--scenario replay` | re-runs the scenarios of `--vectors` (`sync.tsv` or `sync_amateur.tsv`) in `PhoneParity`, scripting each answer through `/_mock/script` |
| `--policy` | `api` (`RetryPolicy::SondeHubApi`, the default) or `parity`; `live` only |
| `--timeout-ms` | connect, send and receive timeout |
| `--out DIR` | write every request to `DIR/requests.jsonl` (`live`) or `DIR/replay.jsonl` (`replay`); `DIR` must exist |
| `--stored` | use stored blocks although zlib is linked |

Standard output is one JSON summary line. Exit status: 0; 1 when a replayed
body, path or outcome differs from the vector; 2 for an unknown argument, a
refused base URL, an unknown scenario or an unreadable vector file. `live`
returns 0 whatever the server answered.

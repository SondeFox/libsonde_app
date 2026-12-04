## What this changes

<!-- For a receiver that uses the library: what is different after this
     change, and does anything it sends to SondeHub change? -->

## How it was checked

- [ ] Builds and passes the tests beside libsonde's main branch (`ctest --test-dir build`)
- [ ] The sanitizer build passes
- [ ] If what is sent to SondeHub changes: the golden vectors and `tools/sondehub_check.py` agree, and the description says what changes on the wire
- [ ] `python3 tools/check_docs.py` passes; the documents say what the code now does
- [ ] `CHANGELOG.md` has a line, if a user would notice the change

## Where the facts and the data come from

<!-- New behaviour taken from the service's documents: say where from
     (PROVENANCE.md has the rules). No real station position, callsign or
     contact address in a test vector, log or example. Nothing in a test or
     a document may contact a host other than 127.0.0.1. -->

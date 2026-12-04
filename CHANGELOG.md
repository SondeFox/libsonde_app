# Changelog

What changed for a user of the library, newest first. A release is tagged
`v` and the version of `project()` in `CMakeLists.txt`. Before 1.0 a new
minor version may change the API.

## Unreleased

Nothing yet.

## 0.1.0

The first public version. The release date is added to this heading when the
tag is made.

- **Upload core:** the per-frame admission gate, the JSON builders for
  telemetry entries and the listener document, the upload queue with
  de-duplication, batching, rate-limit holds and retries, the mapping from
  an HTTP response to an outcome, the plausibility filter, and the station
  position schedule. Radiosondes and Amateur payloads (Horus Binary,
  openSTRATOkit RTTY).
- **Support code:** a gzip writer over an injected deflater, CRC-32, an
  NMEA 0183 parser, geodesy.
- **Tools:** a stand-in server for the SondeHub upload API, an independent
  checker of upload documents, and a host driver that runs the upload core
  against the stand-in over sockets.
- **Goes with** libsonde 0.4.0.

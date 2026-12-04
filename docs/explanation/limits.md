# Limits and known issues

What the library does not do or does not promise. Read it before you build
an uploader on it. [How it is tested](testing.md) has the reasons for the
testing gaps.

- **It does not talk to the network.** No socket, no TLS, no DNS, no clock.
  The host provides all four and is responsible for them.
- **It has never been checked against the SondeHub service by this
  repository.** Every test uses exported vectors or the stand-in server.
  Whether the service accepts what a receiver sends is established by that
  receiver's developer with SondeHub's operators
  ([uploading responsibly](../guides/uploading-responsibly.md)).
- **The stand-in server is not SondeHub.** It applies the checks written in
  `tools/sondehub_check.py`. A request it accepts can still be refused by
  the service, and the other way round.
- **The golden vectors cannot be regenerated from this repository.** They
  are exported by test code of the SondeFox apps. A change that makes the
  library differ from them has to be argued, not regenerated.
- **Live data only.** Nothing older than the live window is sent; there is
  no backlog upload of a stored flight.
- **No install target, no package file.** Build it from source inside your
  project, beside libsonde.
- **ESP-IDF**: the component file is written for it, and the SondeFox
  receivers build it that way, but no ESP-IDF build runs in this
  repository's CI.
- **Windows / MSVC untested.** The host driver needs POSIX sockets.
- **No compatibility promise before 1.0**, and a version of this library
  goes with the libsonde version it was released with.

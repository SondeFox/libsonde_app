# Contributing

## Licence of contributions

libsonde_app is licensed under the Apache License 2.0. By submitting a
contribution (a pull request, a patch, test data) you agree that it is
licensed under the same terms, as section 5 of the licence provides: inbound
is outbound, and there is no separate contributor agreement. Only contribute
what you have the right to license this way.

## Where code and facts may come from

- Do not copy or adapt code from GPL- or LGPL-licensed uploaders or decoders,
  or from any source whose licence is not compatible with Apache-2.0.
- Facts about the SondeHub service may come from its published documentation
  and API description. Say where each new fact comes from, in the comment
  next to it or in `PROVENANCE.md`.

## Tests

- CI builds against the default branch of libsonde under the same account;
  a change that needs both repositories goes into libsonde first.
- Every change needs to pass the test suite, built beside a libsonde
  checkout:

  <!-- verify: run -->
  ```sh
  cmake -S . -B build && cmake --build build -j 4 && ctest --test-dir build -j 4
  ```

- The golden vectors under `testdata/golden/sondehub` come from the SondeFox
  apps' uploader. A change that makes this library's requests differ from
  them changes what a receiver sends to SondeHub: it needs to say so and why.
- Never run tests against the SondeHub service. Use the stand-in server in
  `tools/` ([guide](docs/guides/stand-in-server.md)).
- New test data must not contain a station's callsign or position. A value
  taken from a real flight or a real payload may only be added with the
  permission of whoever it came from, and `PROVENANCE.md` must list it.

## Documents

- A change to behaviour changes the page that describes it, in the same pull
  request, and `CHANGELOG.md` when a user would notice it.
- The documents are checked: `python3 tools/check_docs.py` follows the links
  and checks the markers on shell blocks; `python3 tools/check_docs.py --run`
  also runs the commands the documents show, after building into `build/`.
  The top of that file explains the markers.
- No command in a document or a test may name a host other than
  `127.0.0.1`.
- Say what is true of the tree now. No history, no plans, and no number
  that was not measured.

## Style

C++17, no dependencies beyond the standard library, no exceptions, no RTTI,
no allocation after construction. Match the code around your change.
`.editorconfig` has the whitespace rules.

## Pull requests

- One subject per pull request, with a description of what changes for a
  receiver that uses the library, and for what it sends.
- The CI must pass: GCC and Clang, the sanitizer build, warnings as errors,
  the document check.
- By taking part you accept the [code of conduct](CODE_OF_CONDUCT.md).

## For maintainers

### Repository settings, once

These are settings of the repository on GitHub, not files, so nothing in the
tree can switch them on:

1. **Private vulnerability reporting** (Settings, Code security): enable it.
   `SECURITY.md` sends reporters to the button it adds. Until it is on, the
   "Private contact" issue form is the only route.
2. **Actions** (Settings, Actions, General): workflow permissions read-only;
   approval required for workflows from first-time contributors.
3. **Rules** for `main` and for tags `v*`: no force pushes, no deletion, and
   the `ci` checks required on `main`.
4. **API pages**, if wanted: Settings, Pages, source "GitHub Actions"; then
   the repository variable `PUBLISH_API_DOCS` = `true`. Without the variable
   the `docs` workflow only builds the pages and keeps them as an artifact.
5. The issue forms use only labels GitHub creates by default (`bug`,
   `question`, `enhancement`).
6. **libsonde first.** The `ci`, `codeql` and `release` workflows here check
   out libsonde (`docs` does not):
   by default the repository `libsonde` under the same account, at its
   default branch, read with the workflow's own token. That token cannot
   read another private repository. So publish libsonde first, as a public
   repository, and this one after it; while libsonde is missing or private,
   every run of those three fails at that checkout.

### Releasing

1. Move the notes under `## Unreleased` in `CHANGELOG.md` to a new heading
   `## X.Y.Z`, and leave `## Unreleased` empty above it. (The `release`
   workflow looks for exactly that heading; a date after it, as in
   `## X.Y.Z - YYYY-MM-DD`, is accepted too.) Keep
   the line "**Goes with** libsonde X.Y.Z." in that section true: the
   release is tested beside exactly that libsonde tag.
2. The version stands in `project(... VERSION)` in `CMakeLists.txt` and in
   the changelog heading; `SONDE_APP_LIBSONDE_API` in `CMakeLists.txt` is
   the major.minor of the libsonde it goes with.
3. The libsonde release it names must exist first. Then merge to `main`,
   tag that commit `vX.Y.Z` and push the tag. The `release` workflow checks
   out that libsonde tag beside it, tests, and publishes the source archives
   with their SHA-256 sums.

The release archives unpack into `libsonde-X.Y.Z/` and
`libsonde_app-X.Y.Z/`. The build looks for a directory named `libsonde`
beside it: rename the two to `libsonde` and `libsonde_app`, or pass
`-DLIBSONDE_DIR=`.

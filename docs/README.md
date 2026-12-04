# libsonde_app documentation

Each page has one job. Start with the tutorial; come back to the guides when
you have a task, to the reference when you need a fact, and to the
explanations when you want to know why.

## Tutorial

- [Getting started](getting-started.md): build it beside libsonde, run the
  tests, send a first upload to the stand-in server and read what arrived.

## Guides

- [Upload to SondeHub responsibly](guides/uploading-responsibly.md)
- [Use the stand-in server](guides/stand-in-server.md)
- [The side-by-side checkout](guides/side-by-side.md)

## Reference

- [The API, by header](reference/api.md)
- [Build options](reference/cmake-options.md)
- [The tools](reference/tools.md)
- [Vector file formats](reference/vector-formats.md)
- The API generated from the comments of the headers:
  `mkdir -p build && doxygen docs/Doxyfile` writes it to `build/api/html`;
  the `docs` workflow builds it on every push to `main`.

## Explanation

- [Why the gates exist](explanation/gates.md)
- [How it is tested, and what is not](explanation/testing.md)
- [Limits and known issues](explanation/limits.md)

## Around the library

- [Who uses it](consumers.md)
- [`CHANGELOG.md`](../CHANGELOG.md), [`CONTRIBUTING.md`](../CONTRIBUTING.md),
  [`SECURITY.md`](../SECURITY.md), [`PROVENANCE.md`](../PROVENANCE.md).

## How these pages are kept true

`tools/check_docs.py` runs in the repository's CI. It executes the commands
the pages show, compares the output where a page prints it, and follows
every relative link. A command that needs something the CI does not have is
marked as not run, with the reason, in the page's source. Nothing in these
pages, and no test, contacts SondeHub: every network command names
`127.0.0.1`.

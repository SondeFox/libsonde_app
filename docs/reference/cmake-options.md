# Build options

Reference for the CMake options of libsonde_app and the three ways its one
`CMakeLists.txt` is used. For the layout it expects see
[the side-by-side checkout](../guides/side-by-side.md).

## Three kinds of build

| Build | How it is selected | What is built |
|---|---|---|
| Top-level host build | `cmake -S . -B build` in this repository | the library, its tests, the host driver |
| Part of another project | `add_subdirectory()` | the library only, unless `SONDE_APP_BUILD_TESTS` is set |
| ESP-IDF component | the directory is in `EXTRA_COMPONENT_DIRS` | the library; none of the options below exist except `LIBSONDE_DIR` and `SONDE_APP_ALLOW_LIBSONDE_MISMATCH` |

## Options

| Option | Default | Effect |
|---|---|---|
| `LIBSONDE_DIR` | `../libsonde` | where the libsonde checkout is. A CMake variable or an environment variable; a relative `-DLIBSONDE_DIR` is taken from the directory cmake was run in, a relative value in the environment from this directory |
| `SONDE_APP_BUILD_TESTS` | on when top-level | the tests, the host driver, and the CTest entries that use the tools |
| `SONDE_APP_SANITIZE` | `OFF` | AddressSanitizer and UndefinedBehaviorSanitizer, with `float-cast-overflow`, on the library and its tests; Clang or GCC only |
| `SONDE_APP_ALLOW_LIBSONDE_MISMATCH` | `OFF` | configure with a libsonde whose API version is not the one this library goes with (a warning instead of the error) |
| `SONDE_APP_REQUIRE_ZLIB` | `OFF` | fail the configure step when the system zlib is missing, instead of leaving out the tests that round-trip through it |

## Targets

| Target | What it is |
|---|---|
| `sonde_app`, alias `sonde::app` | the library, static. Carries its include directory and C++17. Built without exceptions and RTTI |
| `test_app_<name>` | one test executable per file in `tests/` |
| `example_feed_from_libsonde` | an object library of `examples/feed_from_libsonde.cpp`, built with the tests so that the example keeps compiling against both libraries' headers; nothing links it |
| `sondehub_host_driver` | the host program of `tools/sondehub_host_driver.cpp` (Unix-like systems only) |

There is no install target and no package configuration file.

## Requirements

CMake 3.16 or newer; `ctest --test-dir` needs 3.20. A C++17 compiler: GCC
and Clang are built and tested, MSVC is untested. Python 3 for the tests
(they unpack their vectors with it and run the checker and the stand-in
server). The system zlib is used by the tests when CMake finds it; the
library does not link it. POSIX sockets for the host driver.

# Build beside a libsonde checkout

How libsonde_app finds the libsonde checkout it needs, as a standalone host
build, from a parent CMake project and as an ESP-IDF component. It is for
anyone setting up a build; the facts are those of
[`CMakeLists.txt`](../../CMakeLists.txt).

## What is taken from libsonde

| From the libsonde checkout | Who reads it |
|---|---|
| `src/amateur_packets.h`, the header-only Horus v3 / openSTRATOkit packet codec the decoder uses too | `src/sondehub.cpp` and `src/sondehub_format.cpp`; `<libsonde>/src` is a private include directory of the library |
| `tests/test_harness.h`, the header-only test harness | the tests only, when `SONDE_APP_BUILD_TESTS` is on |
| `include/sonde.h` | the configure step, which reads `SONDE_API_VERSION_MAJOR` and `SONDE_API_VERSION_MINOR` from it; and, when `SONDE_APP_BUILD_TESTS` is on, `examples/feed_from_libsonde.cpp`, which is compiled to keep it building and linked into nothing |

Nothing else. libsonde is not built and not linked, and no header under
`include/sonde_app/` includes a libsonde header. The configure step stops
when `src/amateur_packets.h` is missing, when `include/sonde.h` is missing
or its API version is not 0.4 (`-DSONDE_APP_ALLOW_LIBSONDE_MISMATCH=ON`
turns that into a warning), and, with the tests on, when
`tests/test_harness.h` is missing.

## Put the two checkouts side by side

Clone <https://github.com/SondeFox/libsonde> next to this repository:

```text
somewhere/libsonde
somewhere/libsonde_app
```

With no other setting, `../libsonde` relative to this directory is taken.
The README build does that:

<!-- verify: run -->
```sh
cmake -S . -B build
cmake --build build -j 4
```

## Point at a checkout somewhere else

There are three ways to name the checkout, tried in this order:

1. the CMake variable, `-DLIBSONDE_DIR=<path>`;
2. the environment variable `LIBSONDE_DIR`, when the CMake variable is not
   set;
3. the sibling directory `../libsonde`.

A relative `-DLIBSONDE_DIR` is taken from the directory `cmake` was run in;
a relative value in the environment is taken from this directory. Give an
absolute path when in doubt: the typed form `-DLIBSONDE_DIR:PATH=<relative>`
is taken from this directory too. Both of
the following resolve to the sibling checkout when run from the repository
root:

<!-- verify: run; expect 2 lines /LIBSONDE_DIR:PATH=/ -->
```sh
tmp=$(mktemp -d)
cmake -S . -B "$tmp/by-option" -DLIBSONDE_DIR=../libsonde -DSONDE_APP_BUILD_TESTS=OFF
LIBSONDE_DIR=../libsonde cmake -S . -B "$tmp/by-env" -DSONDE_APP_BUILD_TESTS=OFF
grep LIBSONDE_DIR "$tmp/by-option/CMakeCache.txt" "$tmp/by-env/CMakeCache.txt"
```

A value given in either way is stored in the CMake cache, so a later
re-configure of the same build directory does not need the environment
variable again. The sibling default is not stored. When no checkout is found
the configure step ends with:

```text
libsonde_app needs a libsonde checkout: none at /nonexistent/libsonde.  Put
one beside this directory or pass -DLIBSONDE_DIR=/path/to/libsonde.
```

## Use it from a parent CMake project

Add the directory and link the alias target `sonde::app`. The include
directory and the C++17 requirement come with the target. The tests are off
in this case unless the parent sets `SONDE_APP_BUILD_TESTS`.

```cmake
add_subdirectory(third_party/libsonde_app)   # looks for third_party/libsonde
add_executable(my_receiver main.cpp)
target_link_libraries(my_receiver PRIVATE sonde::app)
```

The same three ways of finding libsonde apply; the sibling is the directory
beside `libsonde_app`, wherever the parent project keeps it. There is no
install target and no package configuration file, so `find_package()` does
not find this library.

## Use it as an ESP-IDF component

Add this directory and libsonde to `EXTRA_COMPONENT_DIRS`. ESP-IDF names a
component after its directory, so keep the directory name `libsonde_app`.
The component registers the sources of the library with `include/` as its
public include directory and `<libsonde>/src` as a private one, and compiles
them with `-fno-exceptions -fno-rtti`. The options of the host build
(`SONDE_APP_BUILD_TESTS`, `SONDE_APP_SANITIZE`, `SONDE_APP_REQUIRE_ZLIB`) do
not exist in this case, and no tests are built.

ESP-IDF reads every component twice. The first pass is a separate
`cmake -P` run that only collects the components' requirements; it sees
neither the cache nor a `-D` value. `CMakeLists.txt` therefore looks nothing
up in that pass: it assumes `../libsonde` and checks nothing. The lookup
described above, with its error message, happens in the second pass, the
configure step proper, where `-DLIBSONDE_DIR` and the environment variable
are honoured.

No ESP-IDF build is part of this repository's tests or of its CI workflow.
Windows and MSVC are untested.

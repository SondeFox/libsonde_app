// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: small portable helpers. strnlen() is POSIX, not ISO C++17, and
// newlib hides it under -std=c++17.
#pragma once

#include <stddef.h>

namespace sonde_app::detail {

// Length of `s`, scanning at most `max` bytes.
inline size_t bounded_strlen(const char* s, size_t max) {
    size_t n = 0;
    while (n < max && s[n] != '\0') ++n;
    return n;
}

}  // namespace sonde_app::detail

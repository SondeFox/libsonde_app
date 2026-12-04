// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Clive Blackledge
//
// Provenance: the IEEE 802.3 CRC-32 (reflected polynomial 0xEDB88320, init and
// final XOR 0xFFFFFFFF), the same function as zlib's crc32(), written from the
// polynomial definition.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace sonde_app {

// One-shot CRC-32 of `len` bytes.
uint32_t crc32_ieee(const void* data, size_t len);
// Incremental form: start with crc = 0, feed chunks, the result equals the
// one-shot value over the concatenation.
uint32_t crc32_ieee_update(uint32_t crc, const void* data, size_t len);

}  // namespace sonde_app

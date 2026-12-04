#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 Clive Blackledge
#
# Provenance: decompress a fixture into the build tree so a C++ test can read
# it without a zlib dependency.
#
# Usage: gunzip.py <in.gz> <out>
import gzip
import shutil
import sys

with gzip.open(sys.argv[1], "rb") as src, open(sys.argv[2], "wb") as dst:
    shutil.copyfileobj(src, dst)

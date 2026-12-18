#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p build-g6
docker run --rm --network none -v "$PWD/source:/src:ro" -v "$PWD/build-g6:/out" -w /out \
    "${G6_IMAGE:-g6-overlay-tc:1}" bash /src/g6/build.sh

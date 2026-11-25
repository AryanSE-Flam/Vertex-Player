#!/bin/sh
# Builds and runs the host test for the platform-independent C code.
# Usage: vertex-player/host-test/run.sh [path/to/test.vrt]
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$HERE/../src/main/cpp"
VRT="${1:-$HERE/../../app/src/main/assets/test.vrt}"
OUT="${TMPDIR:-/tmp}/vrt_host_test"
cc -std=c11 -Wall -Wextra -Wno-unused-parameter -fsanitize=address,undefined -g \
    -I"$SRC" "$HERE/vrt_host_test.c" "$SRC/vrt.c" "$SRC/json.c" "$SRC/annexb.c" "$SRC/ivf.c" -lm -o "$OUT"
"$OUT" "$VRT"

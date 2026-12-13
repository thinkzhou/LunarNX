#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/borealis/core"
touch "$tmp/borealis.hpp" "$tmp/borealis/core/cache_helper.hpp" "$tmp/switch.h" "$tmp/borealis/core/thread.hpp"
extra=""
if [[ $# -gt 0 ]]; then
    git show "$1:src/ui/poster_loader.cpp" > "$tmp/poster_loader.cpp"
    if ! grep -q 'decodePoster(' "$tmp/poster_loader.cpp"; then
        extra="-DBASELINE"
    fi
    if ! grep -q 'PosterTextureCache' "$tmp/poster_loader.cpp"; then
        extra+=" -DSERIAL_POSTERS"
    fi
fi
stb="${STB_DIR:-lib/borealis/library/include/borealis/extern/nanovg}"
if [[ ! -f "$stb/stb_image.h" ]]; then
    echo "Run scripts/setup_dependencies.sh or set STB_DIR to Borealis's pinned NanoVG include directory" >&2
    exit 1
fi
# Generate known pixel patterns and malformed data, no accounts or external assets.
python3 - "$tmp" <<'PY'
from pathlib import Path
import struct, sys, zlib
root = Path(sys.argv[1])
def chunk(tag, b):
    return struct.pack(">I", len(b)) + tag + b + struct.pack(">I", zlib.crc32(tag+b))
def png(name, w, h, inflated=None):
    header = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    row = b"\x00" + bytes((x % 256 for x in range(w*3)))
    body = zlib.compress(row*h if inflated is None else bytes(inflated))
    (root/name).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR",header) +
                            chunk(b"IDAT", body) + chunk(b"IEND",b""))
# 240 x 360 RGB JPEG fixture. A solid color, encoded once using
# Pillow Image.new("RGB", (240, 360), (50, 120, 180)), optimize=True.
import base64
(root / "jpeg").write_bytes(zlib.decompress(base64.b64decode(
    "eJz7f+P/AwYBLzdPNwZGRgYGRiBk+H+bwZmBg42NnY2Vg52dnZOTg4tHhJeHm5tHUkiYX0RWSl5OV"
    "kpGRkFFT11BSUdZRkbDXFPHwNDExERe3dLWwshGz9jECGQIIycnJw83jwQvr4SRooyiEcng/wEGQ"
    "Q7GDIYPzIxKDEyCjMyCjP+PMIiCnYoCWIHCIgLoogwgxYwYitlAigUxFd9i4GFmBFrDLMhgzzCJa"
    "aoZuopRMPLA/5sABg0r2g==")))
png("normal", 240, 360)
png("large", 480, 720)
png("oversize", 1025, 1024)
png("bomb", 1, 1, 16*1024*1024)
PY
${CXX:-c++} -std=c++17 $extra -D__SWITCH__ -DSTBI_NO_THREAD_LOCALS -O2 -pthread \
    -I"$tmp" -I"$stb" -Isrc/ui tests/xcloud_poster_test.cpp src/ui/poster_decode.cpp -o "$tmp/test"
(cd "$tmp" && ./test "$@")

#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/borealis/core"
touch "$tmp/borealis.hpp" "$tmp/switch.h" "$tmp/borealis/core/thread.hpp"
extra=""
if [[ $# -gt 0 ]]; then
    extra="-DBASELINE"
    git show "$1:src/ui/poster_loader.cpp" > "$tmp/poster_loader.cpp"
fi
${CXX:-c++} -std=c++17 $extra -D__SWITCH__ -O2 -pthread -I"$tmp" -Isrc/ui \
    tests/xcloud_poster_test.cpp -o "$tmp/test"
(cd "$tmp" && ./test "$@")

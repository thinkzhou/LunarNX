#!/usr/bin/env bash
# Desktop-only. Pass an optional pre-optimization PR commit (e.g. 027ede9).
# Requires C/C++17, libcurl development files, Python 3, OpenSSL CLI and vendored cJSON.
set -euo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
json="${CJSON_DIR:-lib}"
cc -O2 -c "$json/cJSON.c" -o "$work/json.o"
flags=(-std=c++17 -O2 -I"$json" -pthread)
run_cloud_measurements() {
    local tree=$1
    echo "Catalog and view-model timings for $2"
    c++ "${flags[@]}" "$tree/tests/xcloud_catalog_benchmark.cpp" \
        "$tree/src/api/xbox_api_client.cpp" "$work/json.o" -o "$work/catalog"
    c++ "${flags[@]}" "$tree/tests/cloud_library_benchmark.cpp" \
        "$tree/src/ui/cloud_library_model.cpp" -o "$work/model"
    "$work/catalog"
    "$work/model"
}
if [[ $# == 1 ]]; then
    mkdir -p "$work/old/tests"
    git archive "$1" src/api src/common.h src/diagnostics.h \
        src/ui/cloud_library_model.cpp src/ui/cloud_library_model.h | tar -xf - -C "$work/old"
    cp tests/{xcloud_catalog_benchmark,cloud_library_benchmark}.cpp "$work/old/tests/"
    run_cloud_measurements "$work/old" "$1"
    bash tests/xcloud_poster_test.sh "$1"
fi
run_cloud_measurements . "working tree"
c++ "${flags[@]}" tests/xcloud_page_metadata_test.cpp src/api/xbox_api_client.cpp \
    "$work/json.o" -o "$work/page"
c++ "${flags[@]}" tests/cloud_library_model_test.cpp src/ui/cloud_library_model.cpp -o "$work/views"
"$work/page"
"$work/views"
c++ "${flags[@]}" tests/xcloud_metadata_store_test.cpp -o "$work/store"
"$work/store"
bash tests/xcloud_poster_test.sh
python3 tests/xcloud_poster_latency_test.py
python3 tests/xcloud_tls_test.py
python3 tests/xcloud_latency_test.py
python3 tests/xcloud_http_reuse_test.py
python3 tests/xcloud_library_ux_test.py
python3 tests/xcloud_game_language_test.py
python3 tests/ui_lifecycle_shutdown_test.py

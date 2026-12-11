#!/usr/bin/env python3
"""Loopback xCloud request test. Optional argument: previous serial commit 81b1c37."""
import json
import os
import statistics
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def encode(value):
    return json.dumps(value, separators=(",", ":")).encode()


games = [dict(titleId=f"LAUNCH-{i}", details=dict(productId=f"SKU-{i}",
          supportedInputTypes=["controller"])) for i in range(1000000, 1003000)]


def store_response(items):
    return {g["details"]["productId"]: {"ProductTitle": "Title " + g["titleId"][7:],
            "PublisherName": "Studio", "Image_Poster": {"URL": "//cdn.invalid/a.jpg"}}
            for g in items}


products = store_response(games[-25:] + games[-60:-25] + games[:20])
without_new = store_response(games[-25:] + games[:55])
responses = {
    "/v2/titles": encode({"results": games}),
    "/v2/titles/mru": encode(games[-25:]),
    "/sigls/v2": encode([{"id": g["details"]["productId"]} for g in games[-60:-25]]),
    "/v3/products": b"",
}


class Library(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    disable_nagle_algorithm = True

    def log_message(self, *args):
        pass

    def do_GET(self):
        route = self.path.partition("?")[0]
        server = self.server
        auth = "Bearer loopback-test" if route.startswith("/v2/") else None
        valid = (route in responses and self.headers.get("Authorization") == auth and
                 self.headers.get("Accept-Language") == "zh-CN")
        if self.command == "POST":
            payload = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            valid &= route == "/v3/products" and payload["Products"] == list(server.expected)
        else:
            valid &= route != "/v3/products"
        with server.lock:
            server.calls.append(route if valid else "invalid request: " + route)
            server.active += 1
            server.peak = max(server.active, server.peak)
        if server.scenario == "cancel":
            server.signal.touch()
        delay = 0 if server.scenario == "local" else 80
        if server.scenario == "slow_mru":
            delay = 240 if route == "/v2/titles/mru" else 20
        if server.scenario == "slow_sigl":
            delay = 20
        time.sleep(delay / 1000)
        with server.lock:
            server.active -= 1
        failure = server.scenario == "cached_504" and route == "/v2/titles"
        body = b"{}" if failure else responses.get(route, b"{}")
        if route == "/v3/products":
            body = encode({"Products": server.expected})
        try:
            self.send_response(504 if failure else 200)
            # Keep curl's progress callback active with legal JSON whitespace.
            # The optional feed gets a 4.5 second delay in this scenario.
            trickle = 45 if route == "/sigls/v2" and server.scenario == "slow_sigl" else 0
            if server.scenario == "cancel" or trickle:
                self.send_header("Connection", "close")
            self.send_header("Content-Length", str(len(body) + trickle))
            self.send_header("Content-Type", "application/json")
            self.end_headers()
            for _ in range(trickle):
                time.sleep(0.1)
                self.wfile.write(b" ")
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            self.close_connection = True
            if server.scenario not in ("cancel", "slow_sigl"):
                raise

    do_POST = do_GET


def run(binary, scenario, mode):
    with ThreadingHTTPServer(("127.0.0.1", 0), Library) as server:
        server.daemon_threads = False
        server.scenario, server.signal = scenario, binary.parent / "cancel"
        if server.signal.exists():
            server.signal.unlink()
        skip_new = mode == "parallel" and scenario == "slow_sigl"
        server.expected = without_new if skip_new else products
        server.lock, server.calls = threading.Lock(), []
        server.active = server.peak = 0
        thread = threading.Thread(target=server.serve_forever, args=(0.01,))
        thread.start()
        try:
            elapsed = subprocess.check_output(
                [binary, f"http://127.0.0.1:{server.server_port}", scenario, mode, server.signal],
                text=True, timeout=8, stderr=subprocess.PIPE,
                env=dict(os.environ, NO_PROXY="127.0.0.1", no_proxy="127.0.0.1",
                         http_proxy="http://127.0.0.1:1", https_proxy="http://127.0.0.1:1"))
        except subprocess.CalledProcessError as error:
            raise AssertionError((scenario, mode, server.calls, error.stderr)) from error
        finally:
            server.shutdown()
            thread.join()
    if scenario == "cached_504":
        assert server.calls == ["/v2/titles"], server.calls
    elif scenario == "cancel":
        assert server.calls and set(server.calls) <= responses.keys() - {"/v3/products"}, server.calls
    else:
        assert sorted(server.calls) == sorted(responses), server.calls
        assert server.calls[-1] == "/v3/products", server.calls
    return float(elapsed), server.peak


def build(work, lib, baseline=None):
    source = ROOT / "src"
    if baseline:
        source = work / "src"
        for filename in ("common.h", "diagnostics.h", "api/api_constants.h", "api/http_client.cpp",
                         "api/http_client.h", "api/xbox_api_client.cpp", "api/xbox_api_client.h"):
            out = source / filename
            out.parent.mkdir(parents=True, exist_ok=True)
            out.write_bytes(subprocess.check_output(["git", "show", f"{baseline}:src/{filename}"], cwd=ROOT))
    api = source / "api"
    binary = work / ("old" if baseline else "current")
    flags = ["-DXCLOUD_SERIAL_BASELINE"] if baseline else []
    # Exercise the Switch job management path on Linux by default. The
    # desktop-only std::async path can be selected with XCLOUD_ASYNC=1.
    if not baseline and os.getenv("XCLOUD_ASYNC") != "1":
        flags.extend(["-DLUNARNX_TEST_CLOUD_WORKERS", source / "platform/network_worker.cpp"])
    subprocess.run(["c++", "-O2", "-std=c++17", "-pthread", *flags, "-I", api, "-I", lib,
                    "tests/xcloud_latency_test.cpp", api / "http_client.cpp", api / "xbox_api_client.cpp",
                    work / "json.o", "-lcurl", "-o", binary], cwd=ROOT, check=True)
    return binary


def main():
    with tempfile.TemporaryDirectory() as temp:
        work = Path(temp)
        lib = Path(os.environ.get("CJSON_DIR", ROOT / "lib")).resolve()
        subprocess.run(["cc", "-O2", "-c", lib / "cJSON.c", "-o", work / "json.o"], check=True)
        current = build(work, lib)
        serial = build(work, lib, sys.argv[1]) if len(sys.argv) > 1 else current
        modes = [("serial", serial), ("parallel", current)]
        for scenario in ("local", "delay80", "slow_mru", "cached_504", "cancel", "slow_sigl"):
            samples = {mode: [] for mode, _ in modes}
            smoke = scenario in ("cached_504", "cancel", "slow_sigl")
            for i in range(1 if smoke else 10):
                for mode, binary in (modes if i % 2 == 0 else reversed(modes)):
                    ms, peak = run(binary, scenario, mode)
                    if smoke or i:  # discard one warm-up pair for median timings
                        samples[mode].append((ms, peak))
            for mode, records in samples.items():
                times, peaks = zip(*records)
                assert mode != "serial" or max(peaks) == 1
                if mode == "parallel" and scenario == "delay80":
                    assert max(peaks) >= 2, "independent GETs never overlapped"
                print(f"{scenario} {mode}: n={len(records)} median_ms={statistics.median(times):.3f} "
                      f"peak_requests={max(peaks)}", flush=True)


if __name__ == "__main__":
    main()

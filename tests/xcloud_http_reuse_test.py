#!/usr/bin/env python3
"""Offline libcurl test. Run python3 tests/xcloud_http_reuse_test.py from a desktop checkout."""
import gzip
import json
import os
import statistics
import subprocess
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class Catalog(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    disable_nagle_algorithm = True

    def setup(self):
        super().setup()
        self.server.connections += 1

    def log_message(self, *args):
        pass

    def do_GET(self):
        self.close_connection = True
        body = b"x" * (1024 * 1024 + (self.path != "/exact"))
        self.send_response(200)
        self.send_header("Connection", "close")
        if self.path == "/gzip":
            body = gzip.compress(body)
            self.send_header("Content-Encoding", "gzip")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body[:4096] if self.path == "/truncated" else body)

    def do_POST(self):
        if self.path == "/stalled":
            self.rfile.read(int(self.headers["Content-Length"]))
            time.sleep(0.5)
            self.send_response(200)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        ids = json.loads(self.rfile.read(int(self.headers["Content-Length"])))["Products"]
        self.server.pages.append(ids)
        if not self.path.startswith("/v3/products?") or "Authorization" in self.headers:
            self.send_error(400)
            return
        body = json.dumps({"Products": {
            sku: {"ProductTitle": "Game " + sku, "Image_Poster": {"URL": "//cdn.invalid/" + sku}}
            for sku in ids}}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def measure(binary, mode, expected_connections):
    with HTTPServer(("127.0.0.1", 0), Catalog) as server:
        server.connections, server.pages = 0, []
        thread = threading.Thread(target=server.serve_forever, args=(0.02,))
        thread.start()
        try:
            ms = subprocess.check_output(
                [binary, f"http://127.0.0.1:{server.server_port}", mode],
                env=dict(os.environ, no_proxy="*", NO_PROXY="*"), timeout=15, text=True, stderr=subprocess.PIPE)
        finally:
            server.shutdown()
            thread.join()
        if mode == "limits":
            print("HTTP body limits, truncation and POST deadline tests passed")
            return
        expected = [[f"SKU{12 * p + i}" for i in range(12)] for p in range(10)]
        if mode == "restore":
            expected = []
        if server.pages != expected or server.connections != expected_connections:
            raise AssertionError(f"{mode}: unexpected page batches or connection count")
        return float(ms)


def main():
    with tempfile.TemporaryDirectory() as work:
        binary, obj = Path(work) / "client", Path(work) / "cJSON.o"
        lib = Path(os.environ.get("CJSON_DIR", ROOT / "lib")).resolve()
        subprocess.run(["cc", "-O2", "-c", lib / "cJSON.c", "-o", obj], check=True)
        subprocess.run(["c++", "-std=c++17", "-O2", "-pthread", "-I", lib,
                        "tests/xcloud_http_reuse_test.cpp", "src/api/http_client.cpp",
                        "src/api/xbox_api_client.cpp", obj, "-lcurl", "-o", binary],
                       cwd=ROOT, check=True)
        measure(binary, "limits", None)
        # Separate client processes and servers, sharing only the journal.
        measure(binary, "persist", 1)
        measure(binary, "restore", 0)
        print("Cold to restarted client: 10 pages, 120 entries, product POSTs 10 -> 0")
        modes = [("fresh", 10), ("reuse", 1)]
        samples = {"fresh": [], "reuse": []}
        # Alternate order. Only counts and payloads gate the test, never elapsed time.
        for i in range(21):
            for mode, count in (modes if i % 2 == 0 else reversed(modes)):
                samples[mode].append(measure(binary, mode, count))
        for mode, count in modes:
            print(f"{mode}: 10 requests, TCP connections={count}, "
                  f"median of 21 loopback runs={statistics.median(samples[mode]):.3f} ms")


if __name__ == "__main__":
    main()

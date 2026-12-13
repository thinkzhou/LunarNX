#!/usr/bin/env python3
"""Loopback cover benchmark. Pass an optional reference revision, e.g. bd91bd3.

Requires Python 3, C++17, libcurl and the pinned Borealis stb_image.h.
Set STB_DIR if using an external NanoVG include directory. Each run starts
with empty caches. The server sends 240 x 360 PNGs padded to 16 KiB and
applies the selected delay to each response. Timing starts at beginBatch()
and ends at a simulated UI bind, excluding GPU latency and frame pacing.
"""
import os
from pathlib import Path
import statistics
import struct
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import zlib

ROOT = Path(__file__).resolve().parents[1]


def png(index):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    header = struct.pack(">IIBBBBB", 240, 360, 8, 2, 0, 0, 0)
    row = b"\x00" + b"".join(bytes((index, x, 90)) for x in range(240))
    image = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
             chunk(b"IDAT", zlib.compress(row * 360)) + chunk(b"IEND", b""))
    return image.ljust(16 * 1024, b"\x00")


covers = {f"/{i}": png(i) for i in range(1, 97)}


class Posters(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    disable_nagle_algorithm = True

    def log_message(self, *args):
        pass

    def do_GET(self):
        server = self.server
        with server.lock:
            server.calls.append(self.path if "Authorization" not in self.headers else "auth")
            server.active += 1
            server.peak = max(server.active, server.peak)
        cancelled = server.mode == "cancel" and self.path in first_page
        if cancelled:
            # A deliberately aborted transfer won't send another request.
            self.close_connection = True
            (server.work / "waiting").touch()
            deadline = time.monotonic() + 6
            while not (server.work / "resumed").exists():
                if time.monotonic() >= deadline:
                    server.calls.append("cancel timeout")
                    break
                time.sleep(0.002)
        elif server.mode == "delay80":
            time.sleep(0.080)
        elif server.mode == "slow":
            time.sleep(0.350 if self.path == "/1" else 0.020)
        elif server.mode == "backoff":
            time.sleep(0.020)
        with server.lock:
            server.active -= 1
        denied = server.mode == "backoff" and self.path == "/1"
        body = b"" if denied else covers[self.path]
        try:
            self.send_response(429 if denied else 200)
            self.send_header("Content-Type", "image/png")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            if not cancelled:
                raise


first_page = list(covers)[:12]


def run(binary, mode, cached):
    with tempfile.TemporaryDirectory() as temp, ThreadingHTTPServer(("127.0.0.1", 0), Posters) as server:
        server.mode, server.work = mode, Path(temp)
        server.daemon_threads = False
        server.lock, server.calls = threading.Lock(), []
        server.active = server.peak = 0
        thread = threading.Thread(target=server.serve_forever, args=(0.01,))
        thread.start()
        try:
            output = subprocess.check_output(
                [binary, f"http://127.0.0.1:{server.server_port}", mode], cwd=temp, text=True,
                env=dict(os.environ, NO_PROXY="127.0.0.1", no_proxy="127.0.0.1"), timeout=20)
        finally:
            server.shutdown()
            thread.join()
    limit = 2 if cached and mode != "backoff" else 1
    if mode == "cancel":
        dropped = [p for p in server.calls if p in first_page]
        assert 1 <= len(dropped) <= limit
        expected = dropped + list(covers)[12:24]
    else:
        assert server.peak <= limit
        count = {"local": 24, "delay80": 24, "slow": 12, "evict": 96,
                 "pinned": 36, "duplicates": 6, "backoff": 13}[mode]
        expected = list(covers)[:count]
    assert sorted(server.calls) == sorted(expected), server.calls
    rows = [list(map(float, line.split())) for line in output.splitlines()]
    return rows, server.peak


def build(work, baseline=None):
    source = ROOT / "src"
    if baseline:
        source = work / "old"

        def extract(f):
            path = source / f
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(subprocess.check_output(["git", "show", f"{baseline}:src/{f}"], cwd=ROOT))
            return path

        if "poster_texture_cache.h" in extract("ui/poster_loader.cpp").read_text():
            extract("ui/poster_texture_cache.h")
        for f in ("common.h", "diagnostics.h", "ui/poster_loader.h", "ui/poster_decode.cpp",
                  "ui/poster_decode.h", "api/http_client.cpp", "api/http_client.h",
                  "platform/network_worker.cpp", "platform/network_worker.h"):
            extract(f)
    stb = Path(os.environ.get("STB_DIR", ROOT / "lib/borealis/library/include/borealis/extern/nanovg")).resolve()
    if not (stb / "stb_image.h").is_file():
        sys.exit("Run scripts/setup_dependencies.sh or set STB_DIR to the Borealis NanoVG include directory")
    binary = work / ("baseline" if baseline else "current")
    cached = (source / "ui/poster_texture_cache.h").is_file()
    flags = ["-DPOSTER_CACHE"] if cached else []
    subprocess.run([os.environ.get("CXX", "c++"), "-O2", "-std=c++17", "-pthread",
                    "-I", work, "-I", stb, "-I", source / "ui", *flags,
                    "tests/xcloud_poster_latency_test.cpp", source / "ui/poster_decode.cpp",
                    source / "api/http_client.cpp", source / "platform/network_worker.cpp",
                    "-lcurl", "-o", binary], cwd=ROOT, check=True)
    return binary, cached


def main():
    with tempfile.TemporaryDirectory() as temp:
        work = Path(temp)
        (work / "borealis/core").mkdir(parents=True)
        for file in ("borealis.hpp", "borealis/core/thread.hpp", "borealis/core/cache_helper.hpp", "switch.h"):
            (work / file).touch()
        runners = [build(work)]
        if len(sys.argv) > 1:
            runners.insert(0, build(work, sys.argv[1]))
        if runners[-1][1]:
            for mode in ("pinned", "duplicates", "backoff"):
                run(runners[-1][0], mode, True)
                print(mode, "current passed", flush=True)
        for mode in ("local", "delay80", "slow", "cancel", "evict"):
            samples = {binary: [] for binary, _ in runners}
            smoke = mode in ("cancel", "evict")
            for i in range(1 if smoke else 10):
                for binary, cached in (runners if i % 2 == 0 else reversed(runners)):
                    row = run(binary, mode, cached)
                    if smoke or i:  # warm up each client once, then alternate nine rounds
                        samples[binary].append(row)
            for binary, cached in runners:
                rows, peaks = zip(*samples[binary])
                if mode == "delay80":
                    assert max(peaks) == (2 if cached else 1)
                if smoke:
                    print(mode, binary.name, "passed", flush=True)
                    continue

                def median(page, col):
                    return statistics.median(row[page][col] for row in rows)

                out = (f"{mode} {binary.name} n={len(rows)} peak={max(peaks)} "
                       f"first_ms={median(0, 0):.3f} sixth_ms={median(0, 1):.3f} "
                       f"all_ms={median(0, 2):.3f}")
                if mode != "slow":
                    out += (f" back_ms={median(2, 2):.3f} back_gets=0 "
                            f"back_decodes={median(2, 3):.0f} back_uploads={median(2, 4):.0f}")
                print(out, flush=True)


if __name__ == "__main__":
    main()

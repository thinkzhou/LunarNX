#!/usr/bin/env python3
"""Offline Xbox TLS test using temporary certificates, OpenSSL CLI and libcurl."""
import os
import ssl
import subprocess
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ROOTS = ROOT / "romfs/certs/cacert.pem"


class Server(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    disable_nagle_algorithm = True

    def log_message(self, *args):
        pass

    def handle(self):
        try:
            super().handle()
        except (BrokenPipeError, ConnectionResetError):
            # A rejected certificate may close the socket before an HTTP request.
            pass

    def do_GET(self):
        self.rfile.read(int(self.headers.get("Content-Length", 0)))
        self.server.received.append((self.command, self.path))
        self.server.clients.append(self.client_address)
        if self.path in ("/downgrade", "/redirect"):
            self.send_response(307)
            location = self.server.plain + "/forbidden" if self.path == "/downgrade" else "/ok"
            self.send_header("Location", location)
            body = b""
        else:
            self.send_response(200)
            body = self.command.encode()
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    do_POST = do_DELETE = do_GET


def fixture(work):
    def openssl(*args):
        subprocess.run(["openssl", *args], cwd=work, check=True, capture_output=True)

    # The server's only name is localhost. Connecting by IPv4 must fail.
    openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2",
            "-subj", "/CN=Temporary test CA", "-addext", "basicConstraints=critical,CA:TRUE",
            "-keyout", "ca.key", "-out", "ca.pem")
    openssl("req", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=localhost",
            "-keyout", "server.key", "-out", "server.csr")
    (work / "extensions").write_text("subjectAltName=DNS:localhost\nextendedKeyUsage=serverAuth\n")
    openssl("x509", "-req", "-in", "server.csr", "-CA", "ca.pem", "-CAkey", "ca.key",
            "-set_serial", "1", "-days", "2", "-extfile", "extensions", "-out", "server.pem")
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.load_cert_chain(work / "server.pem", work / "server.key")
    return tls


def compile_client(work):
    lib = Path(os.environ.get("CJSON_DIR", ROOT / "lib")).resolve()
    obj = work / "cJSON.o"
    subprocess.run(["cc", "-O2", "-c", lib / "cJSON.c", "-o", obj], check=True)
    subprocess.run(["c++", "-std=c++17", "-O2", "-pthread", "-I", lib,
                    "-DLUNARNX_CURL_VERIFY_SSL=0", '-DLUNARNX_XBOX_CA_BUNDLE="test-ca.pem"',
                    "tests/xcloud_tls_test.cpp", "src/api/http_client.cpp",
                    "src/api/xbox_api_client.cpp", obj, "-lcurl", "-o", work / "client"],
                   cwd=ROOT, check=True)


def run(work, plain, secure):
    store = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    store.load_verify_locations(cafile=ROOTS)
    pem_data = ROOTS.read_bytes()
    count = pem_data.count(b"-----BEGIN CERTIFICATE-----")
    if count < 100 or store.cert_store_stats()["x509_ca"] < count:
        raise AssertionError(f"Unexpected bundled trust store with {count} roots")

    for case, pem in (("missing", None), ("malformed", b"bad pem"),
                      ("untrusted", pem_data), ("trusted", (work / "ca.pem").read_bytes())):
        plain.received, secure.received = [], []
        plain.clients, secure.clients = [], []
        if pem is not None:
            (work / "test-ca.pem").write_bytes(pem)
        mode = "allow" if case == "trusted" else "reject"
        result = subprocess.run([work / "client", str(plain.server_port), str(secure.server_port), mode],
                                cwd=work, env=dict(os.environ, no_proxy="*", NO_PROXY="*"),
                                timeout=15, capture_output=True, text=True)
        if result.returncode or plain.received != [("GET", "/local")]:
            raise AssertionError(f"{case} failed {plain.received} {secure.received}\n{result.stderr}")
        expected = [("GET", "/"), ("POST", "/"), ("DELETE", "/"), ("GET", "/redirect"),
                    ("GET", "/ok"), ("POST", "/downgrade"), ("GET", "/recovered"),
                    ("GET", "/control")] if mode == "allow" else []
        if secure.received != expected:
            raise AssertionError(f"{case} received {secure.received}")
        # Reapplying verification after easy_reset should retain the pool.
        if mode == "allow" and len(set(secure.clients[:5])) != 1:
            raise AssertionError("Same-origin TLS connection was not reused")
    print(f"Xbox TLS passed with {count} packaged roots, trusted chain, bad host, "
          "missing/malformed/untrusted CA, redirect policy, local HTTP and 5 requests on 1 TLS connection")


def main():
    with tempfile.TemporaryDirectory() as tmp, \
            ThreadingHTTPServer(("127.0.0.1", 0), Server) as plain, \
            ThreadingHTTPServer(("127.0.0.1", 0), Server) as secure:
        work = Path(tmp)
        compile_client(work)
        secure.socket = fixture(work).wrap_socket(secure.socket, server_side=True)
        secure.plain = f"http://127.0.0.1:{plain.server_port}"
        servers = (plain, secure)
        threads = [threading.Thread(target=s.serve_forever, args=(0.02,)) for s in servers]
        for thread in threads:
            thread.start()
        try:
            run(work, plain, secure)
        finally:
            for server, thread in zip(servers, threads):
                server.shutdown()
                thread.join()


if __name__ == "__main__":
    main()

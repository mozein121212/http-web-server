#!/usr/bin/env python3
"""Exercise a fresh server and private document root on IPv4 loopback."""

from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from http.client import HTTPResponse
from pathlib import Path
import os
import resource
import shutil
import signal
import socket
import statistics
import struct
import subprocess
import sys
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[1]
GET = b"GET / HTTP/1.1\r\nHost: localhost\r\n\r\n"


def connect(port):
    return socket.create_connection(("127.0.0.1", port), timeout=8)


def response(client, method="GET"):
    with HTTPResponse(client, method=method) as reply:
        reply.begin()
        assert reply.getheader("Connection") == "close"
        assert reply.getheader("Content-Type")
        content_length = int(reply.getheader("Content-Length"))
        body = reply.read()
        if method != "HEAD":
            assert content_length == len(body)
        return reply.status, body, dict(reply.getheaders())


def request(port, data=GET, *, half_close=False, method="GET"):
    with connect(port) as client:
        client.sendall(data)
        if half_close:
            client.shutdown(socket.SHUT_WR)
        return response(client, method)


def get(port, target):
    return request(port, f"GET {target} HTTP/1.1\r\nHost: localhost\r\n\r\n".encode())


def until(condition, description, timeout=4):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if condition():
            return
        time.sleep(0.01)
    raise AssertionError(description)


class Server:
    def __init__(self, binary, root, log):
        self.binary = binary
        self.root = root
        self.log = log

    def __enter__(self):
        with socket.socket() as candidate:
            candidate.bind(("127.0.0.1", 0))
            self.port = candidate.getsockname()[1]

        self.output = tempfile.TemporaryFile(mode="w+", encoding="utf-8")
        try:
            self.process = subprocess.Popen(
                [self.binary, str(self.port)], cwd=self.root, stdout=self.output,
                stderr=subprocess.STDOUT
            )
        except BaseException:
            self.output.close()
            raise
        self.proc = Path(f"/proc/{self.process.pid}")
        try:
            until(self.listening, "server did not start")
            assert request(self.port)[0] == 200
            self.baseline = self.idle_counts()
        except BaseException:
            self.__exit__(*sys.exc_info())
            raise
        return self

    def listening(self):
        if self.process.poll() is not None:
            raise AssertionError(f"server exited during startup ({self.process.returncode})")
        try:
            with connect(self.port):
                return True
        except ConnectionRefusedError:
            return False

    def idle_counts(self):
        # Warm up the process before measuring its idle thread count. TSan
        # starts a persistent runtime helper when the first worker runs.
        counts = (0, 0)
        stable = 0

        def settled():
            nonlocal counts, stable
            current = self.counts()
            stable = stable + 1 if current == counts and current[0] == 5 else 0
            counts = current
            return stable == 5

        until(settled, "server did not settle after startup")
        return counts

    def counts(self):
        return (len(list((self.proc / "fd").iterdir())),
                len(list((self.proc / "task").iterdir())))

    def __exit__(self, *exc):
        try:
            if self.process.poll() is None:
                self.process.terminate()
            try:
                code = self.process.wait(timeout=9)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
                raise
            finally:
                self.output.seek(0)
                log = self.output.read()
                self.log.write_text(log, encoding="utf-8")
        finally:
            self.output.close()

        if exc[0] is not None:
            print(log[-6000:], file=sys.stderr)
        else:
            assert code == 0 and "Server stopped" in log, log[-6000:]
            assert "Sanitizer" not in log and "runtime error:" not in log, log[-6000:]


def functional(port, root):
    files = {
        "/": ("index.html", "text/html"),
        "/architecture.html": ("architecture.html", "text/html"),
        "/style.css": ("style.css", "text/css"),
        "/app.js": ("app.js", "text/javascript"),
        "/images/connections.png": ("images/connections.png", "image/png"),
        "/images/worker.png": ("images/worker.png", "image/png"),
        "/empty.bin": ("empty.bin", "application/octet-stream"),
        "/name%20with%20spaces.txt?demo=1": ("name with spaces.txt", "application/octet-stream"),
    }
    for url, (filename, mime) in files.items():
        status, body, headers = get(port, url)
        assert status == 200, (url, status)
        assert headers["Content-Type"].split(";")[0] == mime
        assert body == (root / "public" / filename).read_bytes()

    status, body, _ = get(port, "/missing.html")
    assert status == 404 and body == (root / "public" / "404.html").read_bytes()
    status, _, headers = request(port, b"POST / HTTP/1.1\r\nHost: localhost\r\nContent-Length: 3\r\n\r\na=b")
    assert status == 405 and headers["Allow"] == "GET"
    status, body, _ = request(port, b"HEAD / HTTP/1.1\r\nHost: localhost\r\n\r\n", method="HEAD")
    assert status == 405 and body == b""
    assert request(port, b"GET / HTTP/1.0\r\n\r\n")[0] == 200

    for malformed in (
        b"GET\r\n\r\n",
        b"GET / HTTP/1.1\r\n\r\n",
        b"GET / HTTP/1.1\r\nHost: localhost\r\nHost: another\r\n\r\n",
        b"GET / HTTP/1.1\r\nHost: localhost\r\nBroken header\r\n\r\n",
        b"GET / HTTP/1.1\r\nHost: localhost\r\nX-Test: a\0b\r\n\r\n",
        b"GET / HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1\r\n\r\n",
        b"GET / HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n",
        b"GET / HTTP/1.1\r\nHost: localhost\r\nX-Long: " + b"a" * 8192 + b"\r\n\r\n",
    ):
        assert request(port, malformed)[0] == 400
    assert request(port, GET[:-2], half_close=True)[0] == 400

    for denied in ("/../outside.txt", "/%2e%2e/outside.txt", "/%2foutside.txt",
                   "/public-link", "/linked-dir/outside.txt", "/images", "/unreadable.fifo"):
        status, body, _ = get(port, denied)
        assert status == 403 and b"outside fixture" not in body, (denied, status)

    with connect(port) as client:
        for part in (GET[:2], GET[2:17], GET[17:-1], GET[-1:]):
            client.sendall(part)
            time.sleep(0.015)
        assert response(client)[0] == 200
    print("PASS HTTP, static bytes, headers, 400/403/404/405, and split reads")


def benchmark(port, clients):
    gate = threading.Barrier(clients)

    def visit(_):
        try:
            gate.wait(timeout=8)
            start = time.perf_counter()
            status, _, _ = request(port)
            return status, 1000 * (time.perf_counter() - start), None
        except (OSError, AssertionError, threading.BrokenBarrierError) as error:
            return None, None, repr(error)

    with ThreadPoolExecutor(max_workers=clients) as workers:
        results = list(workers.map(visit, range(clients)))
    statuses = Counter(status for status, _, _ in results if status is not None)
    latencies = [latency for _, latency, _ in results if latency is not None]
    errors = [error for _, _, error in results if error is not None]
    mean = f"{statistics.mean(latencies):.2f} ms" if latencies else "unavailable"
    print(f"{clients} clients | success={statuses[200]} failures={clients - statuses[200]}"
          f" | status={dict(statuses)} | mean={mean} | errors={len(errors)}")
    assert statuses[200] == clients, errors[:5]


def overload(server, baseline):
    port = server.port
    with ExitStack() as held:
        for _ in range(128):
            client = held.enter_context(connect(port))
            client.sendall(GET[:4])
        # TSan may keep an internal helper thread after it sees its first worker.
        until(lambda: server.counts()[1] == baseline[1] + 128, "client cap was not reached", 2)
        with connect(port) as extra:
            extra.sendall(GET)
            assert response(extra)[0] == 503
    until(lambda: server.counts() == baseline, "workers did not release saturated connections")
    assert request(port)[0] == 200


def slow_and_closed_clients(server, baseline):
    port = server.port
    with connect(port) as slow:
        start = time.monotonic()
        slow.sendall(GET[:4])
        assert request(port)[0] == 200
        assert time.monotonic() - start < 2.5
        for _ in range(5):
            time.sleep(0.45)
            slow.sendall(b"x")
        assert response(slow)[0] == 400
        assert time.monotonic() - start < 4.5

    with socket.socket() as slow_reader:
        slow_reader.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
        slow_reader.settimeout(8)
        slow_reader.connect(("127.0.0.1", port))
        slow_reader.sendall(b"GET /large.bin HTTP/1.0\r\n\r\n")
        assert slow_reader.recv(1) == b"H"
        assert request(port)[0] == 200
        until(lambda: server.counts() == baseline, "write deadline did not release worker", 7)

    with connect(port) as gone:
        gone.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
        gone.sendall(b"GET /large.bin HTTP/1.0\r\n\r\n")
    assert request(port)[0] == 200
    until(lambda: server.counts() == baseline, "reset client leaked resources")


def internal_error(server, baseline):
    # Force a local file-open error after accepting a client, then restore the limit.
    with connect(server.port) as client:
        until(lambda: server.counts()[0] == baseline[0] + 1, "client was not accepted")
        original = resource.prlimit(server.process.pid, resource.RLIMIT_NOFILE)
        try:
            resource.prlimit(server.process.pid, resource.RLIMIT_NOFILE, (baseline[0] + 1, original[1]))
            client.sendall(GET)
            assert response(client)[0] == 500
        finally:
            resource.prlimit(server.process.pid, resource.RLIMIT_NOFILE, original)
    assert request(server.port)[0] == 200


def main():
    binary = Path(sys.argv[1]).resolve()
    log_dir = ROOT / "build"
    log_dir.mkdir(exist_ok=True)
    for invalid in ("0", "65536", "8080x"):
        launch = subprocess.run([binary, invalid], capture_output=True, timeout=8)
        assert launch.returncode == 1 and b"Usage:" in launch.stderr, launch.stderr

    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        public = root / "public"
        shutil.copytree(ROOT / "public", public)
        (root / "outside.txt").write_bytes(b"outside fixture")
        (public / "public-link").symlink_to(root / "outside.txt")
        (public / "linked-dir").symlink_to(root, target_is_directory=True)
        (public / "empty.bin").touch()
        (public / "name with spaces.txt").write_bytes(b"encoded name\n")
        os.mkfifo(public / "unreadable.fifo")
        with (public / "large.bin").open("wb") as large:
            large.truncate(16 * 1024 * 1024)

        with Server(binary, root, log_dir / f"{binary.name}-test.log") as server:
            baseline = server.baseline
            functional(server.port, root)
            for clients in (10, 50, 100):
                benchmark(server.port, clients)
            until(lambda: server.counts() == baseline, "benchmark leaked descriptors or threads")
            internal_error(server, baseline)
            overload(server, baseline)
            slow_and_closed_clients(server, baseline)
            for _ in range(150):
                assert request(server.port)[0] == 200
            until(lambda: server.counts() == baseline, "repeated requests leaked resources")
            print(f"PASS 500/503 and recovery, slow clients, reset, and 150 repeated requests "
                  f"({baseline[0]} idle FDs, {baseline[1]} idle threads)")

            with connect(server.port) as pending:
                pending.sendall(GET[:4])
                until(lambda: server.counts()[1] > baseline[1], "shutdown worker is missing")
                server.process.terminate()
                assert response(pending)[0] == 400
                assert server.process.wait(timeout=5) == 0

        with Server(binary, root, log_dir / f"{binary.name}-sigint.log") as server:
            server.process.send_signal(signal.SIGINT)
            assert server.process.wait(timeout=5) == 0
    print("PASS graceful SIGTERM with an active client and idle SIGINT")


if __name__ == "__main__":
    main()

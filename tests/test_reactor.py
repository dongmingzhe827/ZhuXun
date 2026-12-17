"""Linux loopback acceptance and latency checks. Run from the Guide project root."""
import argparse
import csv
import hashlib
import http.client
import json
import math
import os
import signal
import socket
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from pathlib import Path

HOST = "127.0.0.1"
PHOTO = "/data/photos/1.jpg"
HEALTH = "/api/health"
clock = time.monotonic


def check(ok, message):
    if not ok:
        raise RuntimeError(message)


def socket_ids(pid):
    """Track server-side descriptor numbers and the sockets behind them, not client ports."""
    result = {}
    for fd in Path(f"/proc/{pid}/fd").iterdir():
        try:
            target = os.readlink(fd)
        except FileNotFoundError:
            continue
        if target.startswith("socket:["):
            result[int(fd.name)] = target
    return result


def percentiles(samples):
    values = sorted(samples)
    return {"n": len(values), "p50_ms": values[math.ceil(.50 * len(values)) - 1],
            "p95_ms": values[math.ceil(.95 * len(values)) - 1], "max_ms": values[-1]}


def exercise(args, process, port, report, samples):
    expected = {"/": Path("web/index.html").read_bytes(), PHOTO: Path(PHOTO[1:]).read_bytes()}
    timeout = args.timeout_ms / 1000

    def connect():
        return socket.create_connection((HOST, port), timeout=5 + timeout)

    def header(path):
        return f"GET {path} HTTP/1.1\r\nHost: {HOST}:{port}\r\nConnection: close\r\n\r\n".encode()

    def receive(s, path, slow=False):
        with http.client.HTTPResponse(s) as response:
            response.begin()
            check(response.status == 200, f"{path}: HTTP {response.status}")
            if slow:
                parts = []
                while part := response.read(4096):
                    parts.append(part)
                    time.sleep(.003)
                body = b"".join(parts)
            else:
                body = response.read()
            end = clock()
            check(response.getheader("Content-Length") == str(len(body)), "bad Content-Length")
            check(json.loads(body).get("ok") is True if path == HEALTH else body == expected[path],
                  f"unexpected response for {path}")
            return end

    def get(path):
        start = clock()
        with connect() as s:
            s.sendall(header(path))
            return round(1000 * (receive(s, path) - start), 4)

    deadline = clock() + 120
    while True:
        check(process.poll() is None, f"server exited during startup, code {process.returncode}")
        try:
            get(HEALTH)
            break
        except ConnectionRefusedError:
            check(clock() < deadline, "server did not listen within 120 seconds")
            time.sleep(.05)

    get("/")
    get(PHOTO)
    with connect() as s:
        req = header("/")
        s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        for part in [req[:7], req[7:-1], req[-1:]]:
            s.sendall(part)
            time.sleep(.015)
        receive(s, "/")
    with connect() as s:
        s.sendall(header(PHOTO))
        s.shutdown(socket.SHUT_WR)
        receive(s, PHOTO)
    with connect() as s:
        s.sendall(header(PHOTO))
        time.sleep(.04)
        get(HEALTH)
        receive(s, PHOTO, slow=True)
    report["checks"] = ["health", "root", "photo", "fragmented_header", "half_close", "slow_reader"]
    report["photo_sha256"] = hashlib.sha256(expected[PHOTO]).hexdigest()
    report["photo_bytes"] = len(expected[PHOTO])

    def wait_eof(s, start):
        check(s.recv(1) == b"", "expected EOF on idle connection")
        elapsed = clock() - start
        check(.85 * timeout <= elapsed <= timeout + 1.5, f"unexpected EOF time {elapsed:.3f}s")
        return round(elapsed * 1000, 4)

    with connect() as idle, connect() as partial, ThreadPoolExecutor(2) as timers:
        start = clock()
        partial.sendall(header("/")[:-2])
        idle_eof = timers.submit(wait_eof, idle, start)
        partial_eof = timers.submit(wait_eof, partial, start)
        report["idle_eof_ms"] = idle_eof.result()
        report["partial_header_eof_ms"] = partial_eof.result()

    base = socket_ids(process.pid)

    def accepted(count):
        end = clock() + timeout
        while True:
            extra = {fd: ino for fd, ino in socket_ids(process.pid).items() if fd not in base}
            if len(extra) == count:
                return extra
            check(clock() < end, f"expected {count} accepted sockets, saw {len(extra)}")
            time.sleep(.002)

    # Force reuse of actual server descriptor numbers across two independent batches.
    batches = []
    for wave in range(2):
        with ExitStack() as stack:
            conns = [stack.enter_context(connect()) for _ in range(8)]
            batches.append(accepted(len(conns)))
            paths = [PHOTO, "/", HEALTH, "/"] * 2
            if wave:
                paths.reverse()
            for s, path in zip(conns, paths):
                s.sendall(header(path))
            for s, path in zip(conns, paths):
                receive(s, path)
        accepted(0)
    reused = [fd for fd, ino in batches[0].items() if fd in batches[1] and batches[1][fd] != ino]
    check(len(reused) >= 2, "could not observe descriptor reuse")
    report["fd_reuse"] = {"responses_verified": 16, "reused_descriptors": len(reused)}

    # Each sample uses a fresh TCP connection and includes the full response body.
    with ThreadPoolExecutor(max_workers=args.parallel) as pool:
        def run_batches(label):
            times = []
            for i in range(args.rounds):
                for j, ms in enumerate(pool.map(get, [PHOTO] * args.parallel)):
                    samples.append((label, i + 1, j + 1, ms))
                    times.append(ms)
            report[label] = percentiles(times)

        list(pool.map(get, [PHOTO] * args.parallel))  # excluded warm-up
        run_batches("baseline")
        accepted(0)
        with ExitStack() as stack:
            held = [stack.enter_context(connect()) for _ in range(args.idle)]
            before = accepted(args.idle)
            start = clock()
            run_batches("with_idle")
            after = socket_ids(process.pid)
            check(all(after.get(fd) == ino for fd, ino in before.items()),
                  "idle sockets expired during measurement; adjust --timeout-ms or --rounds")
            report["idle_sockets_held"] = len(held)
            report["load_window_ms"] = round(1000 * (clock() - start), 4)
            for s in held:
                check(s.recv(1) == b"", "idle pool did not reach EOF")
            report["idle_pool_eof"] = len(held)
        accepted(0)
    get(HEALTH)
    process.send_signal(signal.SIGTERM)
    report["sigterm_exit_code"] = process.wait(timeout=15)
    check(process.returncode == 0, f"SIGTERM returned {process.returncode}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=Path("build/Guide"))
    parser.add_argument("--out", type=Path, default=Path("evidence/reactor"))
    parser.add_argument("--timeout-ms", type=int, default=800)
    parser.add_argument("--idle", type=int, default=128)
    parser.add_argument("--parallel", type=int, default=8)
    parser.add_argument("--rounds", type=int, default=8)
    args = parser.parse_args()
    if not (args.timeout_ms >= 300 and args.rounds >= 2 and 1 <= args.parallel <= 32
            and 128 <= args.idle <= 448):
        parser.error("use timeout >=300 ms, >=2 rounds, parallel 1..32, idle 128..448")
    args.out.mkdir(parents=True, exist_ok=True)
    with socket.socket() as reservation:
        reservation.bind((HOST, 0))
        port = reservation.getsockname()[1]
    cmd = [str(args.exe.resolve()), "--port", str(port), "--no-browser",
           "--timeout-ms", str(args.timeout_ms), "--max-connections", "512"]
    report = dict(ok=False, kernel=os.uname().release, arch=os.uname().machine,
                  python=sys.version.split()[0], logical_cpus=os.cpu_count(),
                  binary_sha256=hashlib.sha256(args.exe.read_bytes()).hexdigest(),
                  flags=cmd[1:], rounds=args.rounds, parallel=args.parallel, path=PHOTO,
                  method="Loopback HTTP/1.1. Connect through last body byte. Exact content check. "
                         "One warm-up batch excluded. Nearest-rank percentiles. No inference.")
    samples = []
    with (args.out / "server.log").open("wb") as log:
        process = subprocess.Popen(cmd, stdout=log, stderr=log)
        try:
            exercise(args, process, port, report, samples)
            report["ok"] = True
        except Exception as exc:
            report["error"] = repr(exc)
            raise
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
            with (args.out / "samples.csv").open("w", newline="") as f:
                writer = csv.writer(f)
                writer.writerow(("phase", "round", "client", "ms"))
                writer.writerows(samples)
            data = json.dumps(report, indent=2, ensure_ascii=False)
            (args.out / "summary.json").write_text(data + "\n", encoding="utf-8")
            print(data, flush=True)


if __name__ == "__main__":
    main()

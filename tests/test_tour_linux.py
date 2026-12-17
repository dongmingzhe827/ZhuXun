"""One end-to-end Linux loopback tour, using the HuiJiMen gallery photograph."""
import argparse
import hashlib
import http.client
import json
import os
import socket
import subprocess
import time
from pathlib import Path
from urllib.parse import urlencode

HOST = "127.0.0.1"
HERE = Path(__file__).resolve().parent


def check(condition, message):
    if not condition:
        raise RuntimeError(message)


def exercise(port, process, result):
    def call(action, params=None, photo=None, status=200):
        path = "/api/" + action + ("?" + urlencode(params) if params else "")
        conn = http.client.HTTPConnection(HOST, port, timeout=600)
        try:
            if photo is None:
                conn.request("GET", path, headers={"Connection": "close"})
            else:
                conn.putrequest("POST", path)
                conn.putheader("Content-Type", "image/jpeg")
                conn.putheader("Content-Length", str(len(photo)))
                conn.putheader("Connection", "close")
                conn.putheader("Expect", "100-continue")
                conn.endheaders()
                # Do not start sending the upload until the interim status is received.
                conn.sock.settimeout(15)
                interim = bytearray()
                while not interim.endswith(b"\r\n\r\n"):
                    chunk = conn.sock.recv(1024)
                    check(chunk and len(interim) < 4096, "missing 100 Continue")
                    interim.extend(chunk)
                check(interim.startswith(b"HTTP/1.1 100 "), f"unexpected interim response {interim[:80]}")
                conn.sock.settimeout(600)
                upload = {"bytes": len(photo), "continue": 100, "writes": 0}
                if status == 200:
                    result["upload"] = upload
                for offset in range(0, len(photo), 8192):
                    conn.send(photo[offset:offset + 8192])
                    upload["writes"] += 1
                    time.sleep(.003)
            with conn.getresponse() as response:
                payload = response.read()
                check(response.status == status, f"{action}: HTTP {response.status} {payload[:160]}")
                obj = json.loads(payload)
                check(("error" in obj) == (status >= 400), f"{action}: {obj.get('error')}")
                return obj
        finally:
            conn.close()

    deadline = time.monotonic() + 600
    while True:
        check(process.poll() is None, f"startup failed, exit {process.returncode}")
        try:
            check(call("health").get("ok") is True, "health failed")
            break
        except ConnectionRefusedError:
            check(time.monotonic() < deadline, "startup timed out")
            time.sleep(.1)

    all_items=call("search")["items"]
    check(len(all_items)==16 and sum(bool(it["cover"]) for it in all_items)==4,
          "catalog or gallery size mismatch")
    check(call("search", {"q":"崇圣寺三塔"})["items"][0]["id"]==14,
          "text-only record not retrievable")
    target = 3
    name = "3.jpg"
    photo = (HERE.parent / "data" / "photos" / name).read_bytes()
    found = call("search", {"gps": 0}, photo)
    ids = [item["id"] for item in found["items"]]
    rank = ids.index(target) + 1 if target in ids else None
    result["search"] = dict(file=name, target=target, rank=rank, top3=ids[:3],
                            tags=[tag["label"] for tag in found["tags"]])
    check(rank == 1 and found["origin"] is None, f"unexpected photo result: {ids}")

    gps = {"lat": 25.8319906, "lon": 116.3531748, "radius": .05}
    area = call("search", gps)
    nearby = area["items"]
    check([item["id"] for item in nearby] == [target] and 0 <= nearby[0]["km"] <= .0505,
          "HuiJiMen 50 m filter failed")
    result["geo"] = dict(query=gps, ids=[target], km=nearby[0]["km"])

    detail = call("detail", {"id": target, "radius": 2})
    related = detail["related"]
    canonical = [5 if r["id"] == 6 else r["id"] for r in related]
    check(detail["item"]["id"] == target and related and target not in canonical
          and len(set(canonical)) == len(related)
          and all(0 <= r["km"] <= 2.0005 and r["reason"] for r in related),
          "detail or recommendation failed")
    result["detail"] = dict(name=detail["item"]["name"], related_ids=[r["id"] for r in related])

    question = "惠吉门是什么建筑风格？"
    qa = call("ask", {"id": target, "q": question})
    citations = [s for s in qa["sources"] if s in detail["facts"] and s["topic"] == "风格"
                 and s["text"] and s["source"] and s["url"].startswith(("http://", "https://"))]
    check(qa["mode"] in ("evidence", "rag") and citations and "砖木结构" in qa["answer"],
          "style answer or archive citation missing")
    result["qa"] = dict(question=question, mode=qa["mode"], answer=qa["answer"], citation=citations[0])

    question = "惠吉门今天的门票多少钱？"
    refusal = call("ask", {"id": target, "q": question})
    check(refusal["mode"] == "refused" and refusal["answer"] and not refusal["sources"],
          "unsubstantiated ticket-price question was not refused")
    result["negative"] = dict(question=question, mode=refusal["mode"], answer=refusal["answer"])
    mixed = call("ask", {"id": target, "q": "惠吉门的票价多少？有推荐吗？"})
    check(mixed["mode"] == "refused", "price request routed to recommendations")
    limit = "问" * 178 + "票价"
    check(call("ask", {"id": target, "q": limit})["mode"] == "refused", "180-character request failed")
    call("ask", {"id": target, "q": limit + "？"}, status=400)
    call("search", {"lat": 91, "lon": 10}, status=400)
    call("search", {"gps": 0}, b"not an image", status=400)
    check(call("health")["ok"], "server did not recover from invalid requests")
    result["validation"] = ["mixed_intent", "length_limit", "invalid_coordinates", "invalid_image"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, default=Path("build/Guide"))
    parser.add_argument("--out", type=Path, default=Path("evidence/tour-linux"))
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    with socket.socket() as reservation:
        reservation.bind((HOST, 0))
        port = reservation.getsockname()[1]
    cmd = [str(args.exe.resolve()), "--port", str(port), "--no-browser"]
    result = dict(ok=False, kernel=os.uname().release,
                  binary_sha256=hashlib.sha256(args.exe.read_bytes()).hexdigest())
    with (args.out / "server.log").open("wb") as log:
        process = subprocess.Popen(cmd, stdout=log, stderr=log)
        try:
            exercise(port, process, result)
            process.terminate()
            result["sigterm_exit_code"] = process.wait(timeout=30)
            check(process.returncode == 0, "unclean SIGTERM")
            result["ok"] = True
        except Exception as exc:
            result["error"] = repr(exc)
            raise
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=15)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
            report = json.dumps(result, indent=2, ensure_ascii=False)
            (args.out / "summary.json").write_text(report + "\n", encoding="utf-8")
            print(report, flush=True)


if __name__ == "__main__":
    main()

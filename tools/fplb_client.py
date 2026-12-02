"""Hand-test client for xplane-fpl-bridge: stands in for fix-gateway.

Connects, prints every message the plugin sends (heartbeats folded), and lets
you send requests from a prompt. Every line in both directions is also written
to a JSON-lines log, which is the evidence for FPLX3's bench check.

    python tools/fplb_client.py [--host 127.0.0.1] [--port 49820] [--log bench.jsonl]

Commands at the prompt:
    push FILE.fms [device]  push a plan (gen auto-increments; device 0 pilot, 1 copilot)
    rollback          roll back the latest push
    get [device]      ask for a snapshot
    hello             ask for hello again
    dest N [approach] set the active entry of the primary (or approach) plan
    direct N [approach]
    raw {json}        send a line as typed
    quit

Standard library only.
"""
import argparse
import json
import socket
import sys
import threading
import time

state = {"gen": 0}
lock = threading.Lock()


def log_line(fp, direction, text):
    with lock:
        fp.write(json.dumps({"t": round(time.time(), 3), "dir": direction, "line": text}) + "\n")
        fp.flush()


def summarize(msg):
    t = msg.get("type")
    if t in ("plan", "pushed", "rolled_back"):
        ent = msg.get("entries", {})
        prim = [e.get("id") for e in ent.get("primary", [])]
        appr = [e.get("id") for e in ent.get("approach", [])]
        extra = f" reason={msg['reason']}" if "reason" in msg else ""
        return (f"{t} gen={msg.get('gen')}{extra} dest={msg.get('dest')}\n"
                f"    primary  ({len(prim)}): {' '.join(prim)}\n"
                f"    approach ({len(appr)}): {' '.join(appr)}\n"
                f"    plan text {len(msg.get('plan', ''))} chars")
    return json.dumps(msg)


def reader(sock, fp):
    buf = b""
    hb = 0
    while True:
        try:
            data = sock.recv(65536)
        except OSError:
            break
        if not data:
            break
        buf += data
        while b"\n" in buf:
            raw, buf = buf.split(b"\n", 1)
            text = raw.decode("utf-8", "replace")
            log_line(fp, "in", text)
            try:
                msg = json.loads(text)
            except ValueError:
                print(f"\n<< (not JSON) {text}")
                continue
            if msg.get("type") == "hb":
                hb += 1
                continue
            if msg.get("gen") is not None:
                with lock:
                    state["gen"] = max(state["gen"], int(msg["gen"]))
            print(f"\n<< {summarize(msg)}  [hb {hb}]")
    print("\n-- connection closed")


def send(sock, fp, obj):
    text = json.dumps(obj)
    log_line(fp, "out", text)
    sock.sendall(text.encode() + b"\n")
    print(f">> {text if len(text) < 200 else text[:200] + '...'}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=49820)
    ap.add_argument("--log", default=f"fplb-{time.strftime('%Y%m%d-%H%M%S')}.jsonl")
    a = ap.parse_args()

    sock = socket.create_connection((a.host, a.port), timeout=10)
    sock.settimeout(None)
    fp = open(a.log, "a", encoding="utf-8")
    print(f"connected to {a.host}:{a.port}; logging to {a.log}")
    threading.Thread(target=reader, args=(sock, fp), daemon=True).start()

    for line in sys.stdin:
        parts = line.strip().split(maxsplit=1)
        if not parts:
            continue
        cmd, arg = parts[0], parts[1] if len(parts) > 1 else ""
        try:
            if cmd == "quit":
                break
            if cmd == "push":
                bits = arg.rsplit(maxsplit=1)
                device = 0
                if len(bits) == 2 and bits[1] in ("0", "1"):
                    arg, device = bits[0], int(bits[1])
                with open(arg, encoding="utf-8") as f:
                    text = f.read()
                with lock:
                    state["gen"] += 1
                    gen = state["gen"]
                send(sock, fp, {"op": "push", "gen": gen, "plan": text, "device": device})
            elif cmd == "rollback":
                send(sock, fp, {"op": "rollback", "gen": state["gen"]})
            elif cmd == "get":
                send(sock, fp, {"op": "get", "device": int(arg or 0)})
            elif cmd == "hello":
                send(sock, fp, {"op": "hello"})
            elif cmd in ("dest", "direct"):
                bits = arg.split()
                plan = bits[1] if len(bits) > 1 else "primary"
                op = "set_dest" if cmd == "dest" else "direct_to"
                send(sock, fp, {"op": op, "plan": plan, "index": int(bits[0])})
            elif cmd == "raw":
                log_line(fp, "out", arg)
                sock.sendall(arg.encode() + b"\n")
            else:
                print("commands: push FILE | rollback | get | hello | dest N [approach] | direct N [approach] | raw JSON | quit")
        except (OSError, ValueError, IndexError) as e:
            print(f"!! {e}")
    sock.close()


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Direct local UNIX-socket CLI controller for forkedjtxd (zero HTTP/WebSocket)."""
import argparse
import json
import socket
import struct
import sys

FRAME_JSON = 0x01
FRAME_SPECTRUM = 0x02


def recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("UNIX socket closed")
        buf.extend(chunk)
    return bytes(buf)


def send_rpc(sock: socket.socket, req_id: int, method: str, params: dict = None):
    payload = json.dumps({"jsonrpc": "2.0", "id": req_id, "method": method, "params": params or {}}).encode("utf-8")
    sock.sendall(struct.pack("<IB", len(payload), FRAME_JSON) + payload)


def read_frame(sock: socket.socket):
    length, ftype = struct.unpack("<IB", recv_exact(sock, 5))
    return ftype, recv_exact(sock, length)


def call_once(sock_path: str, method: str, params: dict = None):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(3.0)
    s.connect(sock_path)
    try:
        send_rpc(s, 1, "spectrum.subscribe", {"enable": False})
        send_rpc(s, 2, method, params)
        while True:
            ftype, payload = read_frame(s)
            if ftype == FRAME_JSON:
                msg = json.loads(payload.decode("utf-8"))
                if msg.get("id") == 2:
                    return msg
    finally:
        s.close()


def main():
    ap = argparse.ArgumentParser(description="Direct UNIX-socket CLI for forkedjtxd")
    ap.add_argument("-s", "--socket", default="/tmp/forkedjtxd.sock")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("status", help="Show engine and rig state")
    sub.add_parser("config", help="Show engine configuration")
    sub.add_parser("decodes", help="Show recent decodes")
    p_freq = sub.add_parser("freq", help="Set dial frequency in Hz")
    p_freq.add_argument("hz", type=int)
    p_mode = sub.add_parser("mode", help="Set mode (FT8, FT4, WSPR)")
    p_mode.add_argument("mode")
    p_depth = sub.add_parser("depth", help="Set decode depth (1-3)")
    p_depth.add_argument("depth", type=int)
    sub.add_parser("halt", help="Stop TX / drop PTT")
    p_watch = sub.add_parser("watch", help="Stream live decodes and rig events")
    p_watch.add_argument("--spectrum", action="store_true", help="Also log binary FJXS frame stats")

    args = ap.parse_args()
    if args.cmd == "status":
        print(json.dumps(call_once(args.socket, "get_state"), indent=2))
    elif args.cmd == "config":
        print(json.dumps(call_once(args.socket, "get_config"), indent=2))
    elif args.cmd == "decodes":
        print(json.dumps(call_once(args.socket, "get_decodes", {"limit": 50}), indent=2))
    elif args.cmd == "freq":
        print(json.dumps(call_once(args.socket, "rig.set_freq", {"freq_hz": args.hz}), indent=2))
    elif args.cmd == "mode":
        print(json.dumps(call_once(args.socket, "engine.set_mode", {"mode": args.mode}), indent=2))
    elif args.cmd == "depth":
        print(json.dumps(call_once(args.socket, "engine.set_depth", {"depth": args.depth}), indent=2))
    elif args.cmd == "halt":
        print(json.dumps(call_once(args.socket, "tx.halt"), indent=2))
    elif args.cmd == "watch":
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.connect(args.socket)
        send_rpc(s, 1, "spectrum.subscribe", {"enable": args.spectrum})
        wf_n = 0
        try:
            while True:
                ftype, payload = read_frame(s)
                if ftype == FRAME_JSON:
                    msg = json.loads(payload.decode("utf-8"))
                    m = msg.get("method", "")
                    if m and m != "event.rx_level":
                        print(f"[{m}] {json.dumps(msg.get('params', {}))}", flush=True)
                elif ftype == FRAME_SPECTRUM and args.spectrum:
                    wf_n += 1
                    if wf_n == 1 or wf_n % 10 == 0:
                        ver, nbins, df, mn, mx = struct.unpack("<HHfhh", payload[4:16])
                        bins = payload[16:]
                        print(f"[FJXS #{wf_n}] bins={nbins} df={df:.3f}Hz max={max(bins)}", flush=True)
        except KeyboardInterrupt:
            pass
        finally:
            s.close()


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Minimal zero-dependency RFC 6455 WebSocket JSON-RPC + binary spectrum probe for forkedjtxd."""
import argparse
import base64
import hashlib
import json
import os
import select
import socket
import struct
import sys
import time


class WSClient:
    def __init__(self, host: str, port: int, path: str = "/"):
        self.sock = socket.create_connection((host, port), timeout=5.0)
        key = base64.b64encode(os.urandom(16)).decode("ascii")
        req = (
            f"GET {path} HTTP/1.1\r\n"
            f"Host: {host}:{port}\r\n"
            f"Upgrade: websocket\r\n"
            f"Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\n"
            f"Sec-WebSocket-Version: 13\r\n\r\n"
        )
        self.sock.sendall(req.encode("ascii"))
        buf = b""
        while b"\r\n\r\n" not in buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise RuntimeError("EOF during WebSocket handshake")
            buf += chunk
        header, self.rx_buf = buf.split(b"\r\n\r\n", 1)
        if b"101 " not in header.split(b"\r\n", 1)[0]:
            raise RuntimeError(f"Handshake failed: {header!r}")
        expected = base64.b64encode(
            hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()
        ).decode("ascii")
        if expected.encode("ascii") not in header:
            raise RuntimeError("Invalid Sec-WebSocket-Accept")

    def _read_exact(self, n: int) -> bytes:
        while len(self.rx_buf) < n:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise EOFError("WebSocket closed")
            self.rx_buf += chunk
        out, self.rx_buf = self.rx_buf[:n], self.rx_buf[n:]
        return out

    def send_text(self, text: str) -> None:
        data = text.encode("utf-8")
        mask = os.urandom(4)
        header = bytearray([0x81])
        n = len(data)
        if n < 126:
            header.append(0x80 | n)
        elif n < 65536:
            header.append(0x80 | 126)
            header.extend(struct.pack("!H", n))
        else:
            header.append(0x80 | 127)
            header.extend(struct.pack("!Q", n))
        masked = bytes(b ^ mask[i % 4] for i, b in enumerate(data))
        self.sock.sendall(bytes(header) + mask + masked)

    def recv_frame(self, timeout: float = 1.0):
        if not self.rx_buf:
            r, _, _ = select.select([self.sock], [], [], timeout)
            if not r:
                return None, None
        b0, b1 = self._read_exact(2)
        opcode = b0 & 0x0F
        masked = bool(b1 & 0x80)
        length = b1 & 0x7F
        if length == 126:
            length = struct.unpack("!H", self._read_exact(2))[0]
        elif length == 127:
            length = struct.unpack("!Q", self._read_exact(8))[0]
        mask_key = self._read_exact(4) if masked else b""
        payload = self._read_exact(length)
        if masked:
            payload = bytes(b ^ mask_key[i % 4] for i, b in enumerate(payload))
        return opcode, payload

    def close(self) -> None:
        try:
            self.sock.sendall(b"\x88\x80\x00\x00\x00\x00")
        except OSError:
            pass
        self.sock.close()


def main():
    ap = argparse.ArgumentParser(description="Probe forkedjtxd WebSocket JSON-RPC & waterfall stream")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=7373)
    ap.add_argument("--duration", type=float, default=22.0)
    ap.add_argument("--restore-freq", type=int, default=0, help="Restore dial freq (Hz) before exiting")
    args = ap.parse_args()

    ws = WSClient(args.host, args.port)
    print(f"Connected to ws://{args.host}:{args.port}")

    for req_id, method, params in [
        (1, "ping", {}),
        (2, "get_state", {}),
        (3, "get_config", {}),
    ]:
        ws.send_text(json.dumps({"jsonrpc": "2.0", "id": req_id, "method": method, "params": params}))

    spectrum_frames = 0
    rx_levels = 0
    decodes = []
    rpc_results = {}
    t_end = time.monotonic() + args.duration

    while time.monotonic() < t_end:
        try:
            op, payload = ws.recv_frame(timeout=0.5)
        except EOFError:
            break
        if op is None:
            continue
        if op == 1:  # text
            msg = json.loads(payload.decode("utf-8"))
            if "id" in msg:
                rpc_results[msg["id"]] = msg.get("result") or msg.get("error")
                if msg["id"] == 1:
                    print("[rpc ping]", rpc_results[1])
                elif msg["id"] == 2:
                    print("[rpc get_state]", json.dumps(rpc_results[2]))
                elif msg["id"] == 3:
                    cfg = rpc_results[3]
                    print(f"[rpc get_config] rig={cfg.get('rig_name')} port={cfg.get('serial_port')} "
                          f"in={cfg.get('sound_in')} audio_inputs={len(cfg.get('audio_inputs', []))}")
            else:
                m = msg.get("method")
                p = msg.get("params", {})
                if m == "event.rx_level":
                    rx_levels += 1
                    if rx_levels == 1 or rx_levels % 15 == 0:
                        print(f"[event.rx_level] {p.get('db')} dB (count={rx_levels})")
                elif m == "event.decode":
                    decodes.append(p)
                    print(f"[event.decode] {p.get('utc')} {p.get('snr'):+3d} {p.get('dt'):+4.1f} "
                          f"{p.get('freq_hz'):4d} Hz  {p.get('message')}")
                elif m == "event.decode_finished":
                    print(f"[event.decode_finished] total_in_period={p.get('total_in_period')}")
                elif m == "event.rig_state":
                    print(f"[event.rig_state] online={p.get('online')} freq={p.get('freq_hz')} ptt={p.get('ptt')}")
                elif m in ("event.status", "event.error", "event.tx_state"):
                    print(f"[{m}] {p}")
        elif op == 2:  # binary FJXS waterfall frame
            if len(payload) >= 16 and payload[:4] == b"FJXS":
                ver, nbins, df_hz, min_x10, max_x10 = struct.unpack("<HHfhh", payload[4:16])
                bins = payload[16:]
                spectrum_frames += 1
                if spectrum_frames == 1 or spectrum_frames % 20 == 0:
                    print(f"[binary FJXS #{spectrum_frames}] ver={ver} bins={nbins} df={df_hz:.3f}Hz "
                          f"range=[{min_x10/10:.0f},{max_x10/10:.0f}]dB "
                          f"min={min(bins)} max={max(bins)} mean={sum(bins)/len(bins):.1f}")
        elif op == 8:
            break

    if args.restore_freq > 0:
        ws.send_text(json.dumps({
            "jsonrpc": "2.0", "id": 99, "method": "rig.set_freq",
            "params": {"freq_hz": args.restore_freq}
        }))
        deadline = time.monotonic() + 3.0
        while time.monotonic() < deadline:
            op, payload = ws.recv_frame(timeout=0.5)
            if op == 1:
                msg = json.loads(payload.decode("utf-8"))
                if msg.get("id") == 99:
                    print("[rpc rig.set_freq]", msg.get("result"))
                elif msg.get("method") == "event.rig_state" and msg.get("params", {}).get("freq_hz") == args.restore_freq:
                    print("[event.rig_state] restored:", msg.get("params"))
                    break

    ws.send_text(json.dumps({"jsonrpc": "2.0", "id": 100, "method": "get_decodes", "params": {"limit": 10}}))
    deadline = time.monotonic() + 2.0
    while time.monotonic() < deadline:
        op, payload = ws.recv_frame(timeout=0.5)
        if op == 1:
            msg = json.loads(payload.decode("utf-8"))
            if msg.get("id") == 100:
                print(f"[rpc get_decodes] cached={len(msg.get('result', {}).get('decodes', []))}")
                break

    ws.close()
    print(f"SUMMARY: rpc_ok={len(rpc_results)} spectrum_frames={spectrum_frames} rx_levels={rx_levels} decodes={len(decodes)}")
    sys.exit(0 if (len(rpc_results) >= 3 and spectrum_frames >= 5) else 1)


if __name__ == "__main__":
    main()

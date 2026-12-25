#!/usr/bin/env python3
"""Zero-dependency HTTP + RFC 6455 WebSocket <-> plain-text UNIX socket bridge for forkedjtxd.

Bridges forkedjtxd's suckless line-oriented UNIX socket (/tmp/forkedjtxd.sock)
to web/index.html (JSON-RPC 2.0 + binary FJXS waterfall frames) using Python 3 stdlib only.
"""
import argparse
import asyncio
import base64
from collections import deque
import hashlib
import json
import mimetypes
import os
import signal
import struct
import sys

WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


def encode_ws_frame(opcode: int, payload: bytes) -> bytes:
    n = len(payload)
    hdr = bytearray([0x80 | (opcode & 0x0F)])
    if n < 126:
        hdr.append(n)
    elif n < 65536:
        hdr.append(126)
        hdr.extend(struct.pack("!H", n))
    else:
        hdr.append(127)
        hdr.extend(struct.pack("!Q", n))
    return bytes(hdr) + payload


async def read_ws_frame(reader: asyncio.StreamReader):
    b0, b1 = await reader.readexactly(2)
    opcode = b0 & 0x0F
    masked = bool(b1 & 0x80)
    length = b1 & 0x7F
    if length == 126:
        (length,) = struct.unpack("!H", await reader.readexactly(2))
    elif length == 127:
        (length,) = struct.unpack("!Q", await reader.readexactly(8))
    mask = await reader.readexactly(4) if masked else b""
    payload = bytearray(await reader.readexactly(length))
    if masked:
        for i in range(length):
            payload[i] ^= mask[i & 3]
    return opcode, bytes(payload)


async def send_http(writer: asyncio.StreamWriter, status: int, reason: str,
                    ctype: str, body: bytes, head_only: bool = False):
    hdr = (
        f"HTTP/1.1 {status} {reason}\r\n"
        f"Content-Type: {ctype}\r\n"
        f"Content-Length: {len(body)}\r\n"
        f"Cache-Control: no-cache\r\n"
        f"Connection: close\r\n\r\n"
    ).encode("ascii")
    writer.write(hdr)
    if not head_only:
        writer.write(body)
    await writer.drain()


def parse_kv(tokens):
    d = {}
    for tok in tokens:
        if "=" in tok:
            k, v = tok.split("=", 1)
            d[k] = v
    return d


def parse_status_line(line: str) -> dict:
    kv = parse_kv(line.split()[1:])
    return {
        "running": kv.get("running") == "1",
        "mode": kv.get("mode", "FT8"),
        "decode_depth": int(kv.get("depth", "3")),
        "tr_period": float(kv.get("tr_period", "15")),
        "dial_freq_hz": int(kv.get("dial", "0")),
        "rx_freq_hz": int(kv.get("rx", "1500")),
        "tx_freq_hz": int(kv.get("tx", "1500")),
        "rx_level_db": float(kv.get("rx_db", "0")),
        "transmitting": kv.get("tx_active") == "1",
        "rig_online": kv.get("rig_online") == "1",
        "ptt": kv.get("ptt") == "1",
        "recent_decodes_count": int(kv.get("decodes", "0")),
        "clients": int(kv.get("clients", "0")),
        "spectrum_subscribed": kv.get("spectrum") == "1",
        "daemon": "forkedjtxd",
        "transport": "unix-text",
        "version": kv.get("version", "0.7.0"),
    }


def parse_config_line(line: str) -> dict:
    kv = parse_kv(line.split("\t")[1:])
    ins = [x for x in kv.get("audio_inputs", "").split("|") if x]
    outs = [x for x in kv.get("audio_outputs", "").split("|") if x]
    return {
        "my_callsign": kv.get("my_callsign", ""),
        "my_grid": kv.get("my_grid", ""),
        "rig_name": kv.get("rig_name", "None"),
        "serial_port": kv.get("serial_port", ""),
        "baud": int(kv.get("baud", "4800")),
        "ptt_method": kv.get("ptt_method", "VOX"),
        "split_mode": kv.get("split_mode", "None"),
        "poll_interval": int(kv.get("poll_interval", "1")),
        "sound_in": kv.get("sound_in", "default"),
        "sound_out": kv.get("sound_out", "default"),
        "audio_in_channel": kv.get("audio_in_channel", "Mono"),
        "audio_out_channel": kv.get("audio_out_channel", "Mono"),
        "rx_bandwidth": int(kv.get("rx_bandwidth", "2500")),
        "tx_delay": float(kv.get("tx_delay", "0.2")),
        "psk_reporter": kv.get("psk_reporter") == "1",
        "audio_inputs": ins,
        "audio_outputs": outs,
    }


def parse_decode_fields(fields) -> dict:
    # fields: [mode, utc, snr, dt, freq_hz, dial_hz, is_cq, message, raw, (wspr: rf_mhz, drift, call, grid, pwr)]
    if len(fields) < 9:
        return {}
    obj = {
        "mode": fields[0],
        "utc": fields[1],
        "snr": int(fields[2]),
        "dt": float(fields[3]),
        "freq_hz": int(fields[4]),
        "dial_freq_hz": int(fields[5]),
        "is_cq": fields[6] == "1",
        "message": fields[7],
        "raw": fields[8],
    }
    if fields[0] == "WSPR" and len(fields) >= 14:
        obj["rf_freq_mhz"] = float(fields[9])
        obj["drift"] = int(fields[10])
        obj["callsign"] = fields[11]
        obj["grid"] = fields[12]
        obj["power_dbm"] = int(fields[13])
    return obj



def parse_wspr_kv(tokens) -> dict:
    kv = parse_kv(tokens)
    return {
        "tx_enabled": kv.get("tx_enabled") == "1",
        "tx_next": kv.get("tx_next") == "1",
        "tx_pct": int(kv.get("tx_pct", "20")),
        "power_dbm": int(kv.get("power_dbm", "37")),
        "tx_freq_hz": int(kv.get("tx_freq_hz", "1500")),
        "tx_count": int(kv.get("tx_count", "0")),
        "is_compound": kv.get("is_compound") == "1",
        "wspr_call": kv.get("wspr_call", ""),
        "next_msg": kv.get("next_msg", ""),
        "last_msg": kv.get("last_msg", ""),
    }


def parse_qso_kv(tokens) -> dict:
    kv = parse_kv(tokens)
    return {
        "state": kv.get("state", "IDLE"),
        "tx_enabled": kv.get("tx_enabled") == "1",
        "auto_seq": kv.get("auto_seq") == "1",
        "tx_even": kv.get("tx_even") == "1",
        "hold_tx": kv.get("hold_tx") == "1",
        "active_tx": int(kv.get("active_tx", "6")),
        "tx_cycles": int(kv.get("tx_cycles", "0")),
        "logged": int(kv.get("logged", "0")),
        "dx_call": kv.get("dx_call", ""),
        "dx_grid": kv.get("dx_grid", ""),
        "rpt_sent": kv.get("rpt_sent", "-10"),
        "rpt_rcvd": kv.get("rpt_rcvd", ""),
        "active_msg": kv.get("active_msg", ""),
        "tx_msgs": [
            kv.get("tx1", ""), kv.get("tx2", ""), kv.get("tx3", ""),
            kv.get("tx4", ""), kv.get("tx5", ""), kv.get("tx6", ""),
        ],
    }

class BridgeServer:
    def __init__(self, socket_path: str, web_dir: str, stop_evt: asyncio.Event | None = None):
        self.socket_path = socket_path
        self.web_dir = os.path.realpath(web_dir)
        self.stop_evt = stop_evt or asyncio.Event()

    async def unix_oneshot(self, cmd: str) -> str:
        reader, writer = await asyncio.open_unix_connection(self.socket_path)
        try:
            writer.write((cmd + "\n").encode("utf-8"))
            await writer.drain()
            raw = await asyncio.wait_for(reader.readline(), timeout=3.0)
            return raw.decode("utf-8", "replace").rstrip("\r\n")
        finally:
            writer.close()
            try:
                await writer.wait_closed()
            except Exception:
                pass

    async def handle_client(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter):
        try:
            req_line = await asyncio.wait_for(reader.readline(), timeout=10.0)
            if not req_line:
                writer.close()
                return
            parts = req_line.decode("latin1").strip().split()
            if len(parts) < 2:
                await send_http(writer, 400, "Bad Request", "text/plain", b"Bad Request\n")
                writer.close()
                return
            method, target = parts[0], parts[1]
            headers = {}
            while True:
                line = await asyncio.wait_for(reader.readline(), timeout=10.0)
                if not line or line in (b"\r\n", b"\n"):
                    break
                s = line.decode("latin1").strip()
                if ":" in s:
                    k, v = s.split(":", 1)
                    headers[k.strip().lower()] = v.strip()

            if headers.get("upgrade", "").lower() == "websocket":
                await self.handle_ws(reader, writer, headers)
                return

            if method not in ("GET", "HEAD"):
                await send_http(writer, 405, "Method Not Allowed", "text/plain", b"Method Not Allowed\n")
                writer.close()
                return

            path = target.split("?", 1)[0]
            if path == "/api/status":
                try:
                    line = await self.unix_oneshot("status")
                    body = json.dumps(parse_status_line(line)).encode("utf-8")
                    await send_http(writer, 200, "OK", "application/json", body, method == "HEAD")
                except Exception as e:
                    body = json.dumps({"error": str(e)}).encode("utf-8")
                    await send_http(writer, 503, "Service Unavailable", "application/json", body, method == "HEAD")
                writer.close()
                return

            await self.serve_static(writer, path, method == "HEAD")
            writer.close()
        except Exception:
            try:
                writer.close()
            except Exception:
                pass

    async def serve_static(self, writer: asyncio.StreamWriter, path: str, head_only: bool):
        if path in ("/", ""):
            path = "/index.html"
        if ".." in path:
            await send_http(writer, 403, "Forbidden", "text/plain", b"Forbidden\n")
            return
        full = os.path.realpath(os.path.join(self.web_dir, path.lstrip("/")))
        if not full.startswith(self.web_dir + os.sep) and full != self.web_dir:
            await send_http(writer, 403, "Forbidden", "text/plain", b"Forbidden\n")
            return
        if not os.path.isfile(full):
            await send_http(writer, 404, "Not Found", "text/plain", b"Not Found\n")
            return
        ctype, _ = mimetypes.guess_type(full)
        if not ctype:
            ctype = "application/octet-stream"
        elif ctype.startswith("text/") or ctype in ("application/javascript", "application/json"):
            ctype += "; charset=utf-8"
        with open(full, "rb") as f:
            body = f.read()
        await send_http(writer, 200, "OK", ctype, body, head_only)

    async def handle_ws(self, ws_reader: asyncio.StreamReader, ws_writer: asyncio.StreamWriter, headers: dict):
        ws_key = headers.get("sec-websocket-key", "")
        if not ws_key:
            await send_http(ws_writer, 400, "Bad Request", "text/plain", b"Missing Sec-WebSocket-Key\n")
            ws_writer.close()
            return

        try:
            u_reader, u_writer = await asyncio.open_unix_connection(self.socket_path)
        except Exception as e:
            await send_http(ws_writer, 503, "Service Unavailable", "text/plain",
                            f"Cannot connect to {self.socket_path}: {e}\n".encode("utf-8"))
            ws_writer.close()
            return

        accept = base64.b64encode(hashlib.sha1((ws_key + WS_GUID).encode("ascii")).digest()).decode("ascii")
        handshake = (
            "HTTP/1.1 101 Switching Protocols\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            f"Sec-WebSocket-Accept: {accept}\r\n\r\n"
        ).encode("ascii")
        ws_writer.write(handshake)
        await ws_writer.drain()

        # Pending RPC queue: entries are (req_id, method, extra)
        pending = deque()
        # Subscribe WebSocket clients to events + spectrum by default
        pending.append((None, "_init", None))
        pending.append((None, "_init", None))
        u_writer.write(b"events on\nspectrum on\n")
        await u_writer.drain()

        def send_ws_json(obj: dict):
            ws_writer.write(encode_ws_frame(0x01, json.dumps(obj, separators=(",", ":")).encode("utf-8")))

        async def ws_to_unix():
            try:
                while True:
                    opcode, payload = await read_ws_frame(ws_reader)
                    if opcode == 0x01:
                        try:
                            req = json.loads(payload.decode("utf-8"))
                        except Exception as e:
                            send_ws_json({"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": str(e)}})
                            await ws_writer.drain()
                            continue
                        rid = req.get("id")
                        m = req.get("method", "")
                        p = req.get("params") or {}
                        cmds = []
                        if m == "ping":
                            cmds.append(("ping", rid, m, None))
                        elif m == "get_state":
                            cmds.append(("status", rid, m, None))
                        elif m == "get_config":
                            cmds.append(("config", rid, m, None))
                        elif m == "set_config":
                            for k, v in p.items():
                                if k == "save":
                                    continue
                                sv = "1" if v is True else ("0" if v is False else str(v))
                                cmds.append((f"set {k} {sv}", None, "_init", None))
                            if p.get("save"):
                                cmds.append(("save", None, "_init", None))
                            cmds.append(("config", rid, "get_config", None))
                        elif m == "get_decodes":
                            cmds.append((f"decodes {int(p.get('limit', 100))}", rid, m, None))
                        elif m == "engine.start":
                            cmds.append(("start", rid, m, None))
                        elif m == "engine.stop":
                            cmds.append(("stop", rid, m, None))
                        elif m == "engine.set_mode":
                            cmds.append((f"mode {p.get('mode', 'FT8')}", rid, m, None))
                        elif m == "engine.set_depth":
                            cmds.append((f"depth {int(p.get('depth', 3))}", rid, m, None))
                        elif m == "engine.set_rx_tx_freq":
                            rx = int(p.get("rx_hz", 1500))
                            tx = int(p.get("tx_hz", rx))
                            cmds.append((f"rxfreq {rx} {tx}", rid, m, (rx, tx)))
                        elif m == "rig.set_freq":
                            hz = int(round(float(p.get("freq_hz", 0))))
                            cmds.append((f"freq {hz}", rid, m, hz))
                        elif m == "rig.set_ptt":
                            on = bool(p.get("ptt", False))
                            cmds.append((f"ptt {1 if on else 0}", rid, m, on))
                        elif m == "tx.tune":
                            en = bool(p.get("enable", False))
                            hz = float(p.get("audio_hz", 1500.0))
                            cmds.append((f"tune {1 if en else 0} {hz:.1f}", rid, m, None))
                        elif m == "tx.halt":
                            cmds.append(("halt", rid, m, None))
                        elif m == "spectrum.subscribe":
                            en = bool(p.get("enable", True))
                            cmds.append((f"spectrum {1 if en else 0}", rid, m, en))
                        elif m == "qso.get":
                            cmds.append(("qso status", rid, "qso.get", None))
                        elif m == "qso.cq":
                            slot = "even" if p.get("tx_even", True) else "odd"
                            mod = str(p.get("modifier", "")).strip()
                            cmd_s = f"qso cq {slot} {mod}".strip()
                            cmds.append((cmd_s, rid, "qso.get", None))
                        elif m == "qso.call":
                            dx = str(p.get("dx_call", "")).strip()
                            grid = str(p.get("dx_grid", "")).strip() or "-"
                            snr = int(p.get("snr", -10))
                            slot = "even" if p.get("tx_even", True) else "odd"
                            rx_hz = int(p.get("rx_hz", -1))
                            cmds.append((f"qso call {dx} {grid} {snr} {slot} {rx_hz}", rid, "qso.get", None))
                        elif m == "qso.enable":
                            en = bool(p.get("enable", False))
                            cmds.append((f"qso enable {1 if en else 0}", rid, "qso.get", None))
                        elif m == "qso.set_options":
                            if "auto_seq" in p:
                                cmds.append((f"qso autoseq {1 if p['auto_seq'] else 0}", None, "_init", None))
                            if "tx_even" in p:
                                cmds.append((f"qso slot {'even' if p['tx_even'] else 'odd'}", None, "_init", None))
                            if "hold_tx" in p:
                                cmds.append((f"qso hold {1 if p['hold_tx'] else 0}", None, "_init", None))
                            cmds.append(("qso status", rid, "qso.get", None))
                        elif m == "qso.select_tx":
                            idx = int(p.get("tx_idx", 6))
                            cmds.append((f"qso tx {idx}", rid, "qso.get", None))
                        elif m == "qso.set_msg":
                            msg = str(p.get("msg", "")).strip()
                            cmds.append((f"qso msg {msg}", rid, "qso.get", None))
                        elif m == "qso.clear":
                            cmds.append(("qso clear", rid, "qso.get", None))
                        elif m == "wspr.get":
                            cmds.append(("wspr status", rid, "wspr.get", None))
                        elif m == "wspr.set":
                            if "tx_enabled" in p:
                                cmds.append((f"wspr enable {1 if p['tx_enabled'] else 0}", None, "_init", None))
                            if "tx_next" in p:
                                cmds.append((f"wspr next {1 if p['tx_next'] else 0}", None, "_init", None))
                            if "tx_pct" in p:
                                cmds.append((f"wspr pct {int(p['tx_pct'])}", None, "_init", None))
                            if "power_dbm" in p:
                                cmds.append((f"wspr power {int(p['power_dbm'])}", None, "_init", None))
                            if "tx_freq_hz" in p:
                                cmds.append((f"wspr freq {int(p['tx_freq_hz'])}", None, "_init", None))
                            cmds.append(("wspr status", rid, "wspr.get", None))
                        else:
                            send_ws_json({"jsonrpc": "2.0", "id": rid,
                                          "error": {"code": -32601, "message": f"Unknown method: {m}"}})
                            await ws_writer.drain()
                            continue

                        for cmd_str, c_id, c_m, c_ex in cmds:
                            pending.append((c_id, c_m, c_ex))
                            u_writer.write((cmd_str + "\n").encode("utf-8"))
                        await u_writer.drain()
                    elif opcode == 0x09:
                        ws_writer.write(encode_ws_frame(0x0A, payload))
                        await ws_writer.drain()
                    elif opcode == 0x08:
                        ws_writer.write(encode_ws_frame(0x08, b""))
                        await ws_writer.drain()
                        break
            except Exception:
                pass

        async def unix_to_ws():
            collecting_decodes = None  # (rid, list)
            try:
                while True:
                    raw = await u_reader.readline()
                    if not raw:
                        break
                    line = raw.decode("utf-8", "replace").rstrip("\r\n")
                    if not line:
                        continue

                    if line.startswith("event\t"):
                        parts = line.split("\t")
                        kind = parts[1] if len(parts) > 1 else ""
                        if kind == "spectrum" and len(parts) >= 6:
                            df_hz = float(parts[2])
                            min_db = float(parts[3])
                            max_db = float(parts[4])
                            bins = base64.b64decode(parts[5])
                            hdr = b"FJXS" + struct.pack("<HHfhh", 1, len(bins), df_hz,
                                                        int(round(min_db * 10)), int(round(max_db * 10)))
                            ws_writer.write(encode_ws_frame(0x02, hdr + bins))
                        elif kind == "rx_level" and len(parts) >= 3:
                            send_ws_json({"jsonrpc": "2.0", "method": "event.rx_level",
                                          "params": {"db": float(parts[2])}})
                        elif kind == "rig" and len(parts) >= 5:
                            kv = parse_kv(parts[2:])
                            send_ws_json({"jsonrpc": "2.0", "method": "event.rig_state", "params": {
                                "online": kv.get("online") == "1",
                                "freq_hz": int(kv.get("freq", "0")),
                                "ptt": kv.get("ptt") == "1",
                            }})
                        elif kind == "mode" and len(parts) >= 4:
                            send_ws_json({"jsonrpc": "2.0", "method": "event.mode_changed",
                                          "params": {"mode": parts[2], "tr_period": float(parts[3])}})
                        elif kind == "decode":
                            obj = parse_decode_fields(parts[2:])
                            if obj:
                                send_ws_json({"jsonrpc": "2.0", "method": "event.decode", "params": obj})
                        elif kind == "decode_finished" and len(parts) >= 3:
                            send_ws_json({"jsonrpc": "2.0", "method": "event.decode_finished",
                                          "params": {"total_in_period": int(parts[2])}})
                        elif kind == "tx" and len(parts) >= 3:
                            send_ws_json({"jsonrpc": "2.0", "method": "event.tx_state",
                                          "params": {"transmitting": parts[2] == "1"}})
                        elif kind == "status" and len(parts) >= 3:
                            send_ws_json({"jsonrpc": "2.0", "method": "event.status",
                                          "params": {"message": parts[2]}})
                        elif kind == "error" and len(parts) >= 3:
                            send_ws_json({"jsonrpc": "2.0", "method": "event.error",
                                          "params": {"message": parts[2]}})
                        elif kind == "qso":
                            send_ws_json({"jsonrpc": "2.0", "method": "event.qso_state",
                                          "params": parse_qso_kv(parts[2:])})
                        elif kind == "qso_logged" and len(parts) >= 9:
                            send_ws_json({"jsonrpc": "2.0", "method": "event.qso_logged", "params": {
                                "dx_call": parts[2], "dx_grid": parts[3],
                                "rpt_sent": parts[4], "rpt_rcvd": parts[5],
                                "freq_hz": int(parts[6]), "date_utc": parts[7], "time_utc": parts[8],
                            }})
                        elif kind == "wspr_tx":
                            send_ws_json({"jsonrpc": "2.0", "method": "event.wspr_tx",
                                          "params": parse_wspr_kv(parts[2:])})
                        await ws_writer.drain()
                        continue

                    if collecting_decodes is not None:
                        if line.startswith("decode\t"):
                            obj = parse_decode_fields(line.split("\t")[1:])
                            if obj:
                                collecting_decodes[1].append(obj)
                            continue
                        if line == "end":
                            rid, decs = collecting_decodes
                            collecting_decodes = None
                            send_ws_json({"jsonrpc": "2.0", "id": rid, "result": {"decodes": decs}})
                            await ws_writer.drain()
                            continue

                    if not pending:
                        continue
                    rid, m, extra = pending.popleft()
                    if m == "_init":
                        continue
                    if line.startswith("err"):
                        send_ws_json({"jsonrpc": "2.0", "id": rid,
                                      "error": {"code": -32000, "message": line[4:].strip()}})
                        await ws_writer.drain()
                        continue

                    if m == "get_decodes":
                        collecting_decodes = (rid, [])
                        continue

                    res = {}
                    if m == "ping":
                        toks = line.split()
                        res = {"pong": True, "utc_ms": int(toks[2]) if len(toks) > 2 else 0}
                    elif m == "get_state":
                        res = parse_status_line(line)
                    elif m == "get_config":
                        res = parse_config_line(line)
                    elif m in ("engine.start", "engine.stop"):
                        kv = parse_kv(line.split()[1:])
                        res = {"running": kv.get("running") == "1"}
                    elif m == "engine.set_mode":
                        kv = parse_kv(line.split()[1:])
                        res = {"mode": kv.get("mode", "FT8"), "tr_period": float(kv.get("tr_period", "15"))}
                    elif m == "engine.set_depth":
                        kv = parse_kv(line.split()[1:])
                        res = {"decode_depth": int(kv.get("depth", "3"))}
                    elif m == "engine.set_rx_tx_freq":
                        res = {"rx_freq_hz": extra[0], "tx_freq_hz": extra[1]}
                    elif m == "rig.set_freq":
                        res = {"freq_hz": extra}
                    elif m == "rig.set_ptt":
                        res = {"ptt": extra}
                    elif m in ("tx.tune", "tx.halt"):
                        kv = parse_kv(line.split()[1:])
                        res = {"transmitting": kv.get("tx_active") == "1"}
                    elif m == "spectrum.subscribe":
                        res = {"subscribed": extra}
                    elif m == "qso.get":
                        res = parse_qso_kv(line.split("\t")[1:])
                    elif m == "wspr.get":
                        res = parse_wspr_kv(line.split("\t")[1:])

                    send_ws_json({"jsonrpc": "2.0", "id": rid, "result": res})
                    await ws_writer.drain()
            except Exception:
                pass

        t1 = asyncio.create_task(ws_to_unix())
        t2 = asyncio.create_task(unix_to_ws())
        t3 = asyncio.create_task(self.stop_evt.wait())
        done, pending_tasks = await asyncio.wait([t1, t2, t3], return_when=asyncio.FIRST_COMPLETED)
        for t in pending_tasks:
            t.cancel()
        if self.stop_evt.is_set():
            try:
                ws_writer.write(encode_ws_frame(0x08, b""))
            except Exception:
                pass
        for w in (u_writer, ws_writer):
            try:
                w.close()
                await asyncio.wait_for(w.wait_closed(), timeout=0.5)
            except Exception:
                pass


async def run(args):
    stop_evt = asyncio.Event()
    bridge = BridgeServer(args.socket, args.web_dir, stop_evt)
    server = await asyncio.start_server(bridge.handle_client, args.bind, args.port)
    print(f"[ws_bridge] serving http://{args.bind}:{args.port} (web={bridge.web_dir}) <-> unix://{args.socket}",
          file=sys.stderr, flush=True)
    loop = asyncio.get_running_loop()
    for sig in (signal.SIGINT, signal.SIGTERM):
        loop.add_signal_handler(sig, stop_evt.set)
    await stop_evt.wait()
    server.close()
    if hasattr(server, "close_clients"):
        server.close_clients()
    try:
        await asyncio.wait_for(server.wait_closed(), timeout=1.0)
    except asyncio.TimeoutError:
        if hasattr(server, "abort_clients"):
            server.abort_clients()


def main():
    default_web = os.path.dirname(os.path.realpath(__file__))
    ap = argparse.ArgumentParser(description="HTTP + WebSocket bridge for forkedjtxd plain-text UNIX socket")
    ap.add_argument("-b", "--bind", default="127.0.0.1", help="Bind address (default: 127.0.0.1)")
    ap.add_argument("-p", "--port", type=int, default=7373, help="HTTP + WebSocket port (default: 7373)")
    ap.add_argument("-s", "--socket", default="/tmp/forkedjtxd.sock", help="forkedjtxd UNIX socket path")
    ap.add_argument("--web-dir", default=default_web, help="Static Web UI directory")
    args = ap.parse_args()
    asyncio.run(run(args))


if __name__ == "__main__":
    main()

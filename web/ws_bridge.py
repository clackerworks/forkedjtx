#!/usr/bin/env python3
"""Zero-dependency HTTP + RFC 6455 WebSocket <-> UNIX socket bridge for forkedjtxd.

Serves web/index.html + /api/status over HTTP and bridges /ws <-> /tmp/forkedjtxd.sock
using only Python 3 standard library (asyncio).
"""
import argparse
import asyncio
import base64
import hashlib
import json
import mimetypes
import os
import signal
import struct
import sys

WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
FRAME_JSON = 0x01
FRAME_SPECTRUM = 0x02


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
        length = struct.unpack("!H", await reader.readexactly(2))[0]
    elif length == 127:
        length = struct.unpack("!Q", await reader.readexactly(8))[0]
    if length > 1024 * 1024:
        raise ValueError("WebSocket frame too large")
    mask = await reader.readexactly(4) if masked else b""
    payload = await reader.readexactly(length)
    if masked:
        payload = bytes(b ^ mask[i & 3] for i, b in enumerate(payload))
    return opcode, payload


def encode_unix_frame(ftype: int, payload: bytes) -> bytes:
    return struct.pack("<IB", len(payload), ftype) + payload


async def read_unix_frame(reader: asyncio.StreamReader):
    hdr = await reader.readexactly(5)
    length, ftype = struct.unpack("<IB", hdr)
    if length > 1024 * 1024:
        raise ValueError("UNIX frame too large")
    payload = await reader.readexactly(length)
    return ftype, payload


async def send_http(writer: asyncio.StreamWriter, status: int, reason: str,
                    ctype: str, body: bytes, head_only: bool = False):
    resp = (
        f"HTTP/1.1 {status} {reason}\r\n"
        f"Content-Type: {ctype}\r\n"
        f"Content-Length: {len(body)}\r\n"
        f"Cache-Control: no-cache\r\n"
        f"Connection: close\r\n\r\n"
    ).encode("ascii")
    writer.write(resp)
    if not head_only:
        writer.write(body)
    await writer.drain()


async def unix_rpc_once(socket_path: str, method: str, params: dict = None, timeout: float = 2.0):
    reader, writer = await asyncio.wait_for(asyncio.open_unix_connection(socket_path), timeout=timeout)
    try:
        req = json.dumps({"jsonrpc": "2.0", "id": 1, "method": method, "params": params or {}}).encode("utf-8")
        writer.write(encode_unix_frame(FRAME_JSON, req))
        await writer.drain()
        deadline = asyncio.get_event_loop().time() + timeout
        while True:
            rem = deadline - asyncio.get_event_loop().time()
            if rem <= 0:
                raise asyncio.TimeoutError()
            ftype, payload = await asyncio.wait_for(read_unix_frame(reader), timeout=rem)
            if ftype == FRAME_JSON:
                msg = json.loads(payload.decode("utf-8"))
                if msg.get("id") == 1:
                    return msg.get("result")
    finally:
        writer.close()
        try:
            await writer.wait_closed()
        except Exception:
            pass


class BridgeServer:
    def __init__(self, socket_path: str, web_dir: str):
        self.socket_path = socket_path
        self.web_dir = os.path.realpath(web_dir)

    async def handle_client(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter):
        try:
            raw_hdr = await asyncio.wait_for(reader.readuntil(b"\r\n\r\n"), timeout=5.0)
        except Exception:
            writer.close()
            return

        lines = raw_hdr.decode("latin1").split("\r\n")
        parts = lines[0].split(" ")
        if len(parts) < 2:
            await send_http(writer, 400, "Bad Request", "text/plain", b"Bad Request\n")
            writer.close()
            return

        method, target = parts[0], parts[1]
        headers = {}
        for line in lines[1:]:
            if ":" in line:
                k, v = line.split(":", 1)
                headers[k.strip().lower()] = v.strip()

        if headers.get("upgrade", "").lower() == "websocket":
            await self.handle_ws(reader, writer, headers)
            return

        try:
            await self.handle_http(writer, method, target)
        finally:
            writer.close()
            try:
                await writer.wait_closed()
            except Exception:
                pass

    async def handle_http(self, writer: asyncio.StreamWriter, method: str, target: str):
        if method not in ("GET", "HEAD"):
            await send_http(writer, 405, "Method Not Allowed", "text/plain", b"Method Not Allowed\n")
            return
        path = target.split("?", 1)[0]
        head_only = (method == "HEAD")

        if path == "/api/status":
            try:
                st = await unix_rpc_once(self.socket_path, "get_state")
                body = json.dumps(st, separators=(",", ":")).encode("utf-8")
                await send_http(writer, 200, "OK", "application/json; charset=utf-8", body, head_only)
            except Exception as e:
                body = json.dumps({"error": f"forkedjtxd unavailable: {e}"}).encode("utf-8")
                await send_http(writer, 503, "Service Unavailable", "application/json; charset=utf-8", body, head_only)
            return

        if path in ("", "/"):
            path = "/index.html"
        if ".." in path or "\\" in path:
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

        async def ws_to_unix():
            try:
                while True:
                    opcode, payload = await read_ws_frame(ws_reader)
                    if opcode == 0x01:  # text -> JSON frame
                        u_writer.write(encode_unix_frame(FRAME_JSON, payload))
                        await u_writer.drain()
                    elif opcode == 0x09:  # ping -> pong
                        ws_writer.write(encode_ws_frame(0x0A, payload))
                        await ws_writer.drain()
                    elif opcode == 0x08:  # close
                        ws_writer.write(encode_ws_frame(0x08, b""))
                        await ws_writer.drain()
                        break
            except Exception:
                pass

        async def unix_to_ws():
            try:
                while True:
                    ftype, payload = await read_unix_frame(u_reader)
                    if ftype == FRAME_JSON:
                        ws_writer.write(encode_ws_frame(0x01, payload))
                    elif ftype == FRAME_SPECTRUM:
                        ws_writer.write(encode_ws_frame(0x02, payload))
                    await ws_writer.drain()
            except Exception:
                pass

        t1 = asyncio.create_task(ws_to_unix())
        t2 = asyncio.create_task(unix_to_ws())
        done, pending = await asyncio.wait([t1, t2], return_when=asyncio.FIRST_COMPLETED)
        for t in pending:
            t.cancel()
        for w in (u_writer, ws_writer):
            w.close()
            try:
                await w.wait_closed()
            except Exception:
                pass


async def run(args):
    bridge = BridgeServer(args.socket, args.web_dir)
    server = await asyncio.start_server(bridge.handle_client, args.bind, args.port)
    print(f"[ws_bridge] serving http://{args.bind}:{args.port} (web={bridge.web_dir}) <-> unix://{args.socket}",
          file=sys.stderr, flush=True)
    stop_evt = asyncio.Event()
    loop = asyncio.get_running_loop()
    for sig in (signal.SIGINT, signal.SIGTERM):
        loop.add_signal_handler(sig, stop_evt.set)
    async with server:
        await stop_evt.wait()


def main():
    default_web = os.path.dirname(os.path.realpath(__file__))
    ap = argparse.ArgumentParser(description="HTTP + WebSocket bridge for forkedjtxd UNIX socket")
    ap.add_argument("-b", "--bind", default="127.0.0.1", help="Bind address (default: 127.0.0.1)")
    ap.add_argument("-p", "--port", type=int, default=7373, help="HTTP + WebSocket port (default: 7373)")
    ap.add_argument("-s", "--socket", default="/tmp/forkedjtxd.sock", help="forkedjtxd UNIX socket path")
    ap.add_argument("--web-dir", default=default_web, help="Static Web UI directory")
    args = ap.parse_args()
    asyncio.run(run(args))


if __name__ == "__main__":
    main()

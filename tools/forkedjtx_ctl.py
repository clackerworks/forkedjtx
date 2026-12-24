#!/usr/bin/env python3
"""Minimal plain-text UNIX-socket CLI for forkedjtxd (zero dependencies).

Equivalent to: echo "status" | socat - UNIX-CONNECT:/tmp/forkedjtxd.sock
"""
import argparse
import socket
import sys


def main():
    ap = argparse.ArgumentParser(description="Plain-text UNIX-socket CLI for forkedjtxd")
    ap.add_argument("-s", "--socket", default="/tmp/forkedjtxd.sock")
    ap.add_argument("--spectrum", action="store_true", help="Include spectrum lines in watch mode")
    ap.add_argument("cmd", nargs="+", help="Command and args (e.g. status, config, freq 14074000, mode WSPR, watch)")
    args = ap.parse_args()

    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.connect(args.socket)
    f = s.makefile("rwb", buffering=0)
    try:
        verb = args.cmd[0].lower()
        line = " ".join(args.cmd)
        if verb == "watch":
            f.write(b"watch\n")
            if args.spectrum:
                f.write(b"spectrum on\n")
            while True:
                raw = f.readline()
                if not raw:
                    break
                text = raw.decode("utf-8", "replace").rstrip("\r\n")
                if not text.startswith("event\trx_level\t"):
                    print(text, flush=True)
        else:
            f.write((line + "\n").encode("utf-8"))
            s.shutdown(socket.SHUT_WR)
            while True:
                raw = f.readline()
                if not raw:
                    break
                print(raw.decode("utf-8", "replace").rstrip("\r\n"))
    except KeyboardInterrupt:
        pass
    finally:
        f.close()
        s.close()


if __name__ == "__main__":
    main()

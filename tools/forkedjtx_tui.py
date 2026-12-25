#!/usr/bin/env python3
"""Minimal local text-based UI (TUI) for forkedjtxd over its plain-text UNIX socket.

Zero external dependencies (Python 3 stdlib curses + socket).
Connects directly to /tmp/forkedjtxd.sock — no web bridge or browser required.
"""
import argparse
import curses
import os
import re
import select
import socket
import sys
import time

BANDS_FT8 = [
    ("80m", 3573000),
    ("60m", 5357000),
    ("40m", 7074000),
    ("30m", 10136000),
    ("20m", 14074000),
]
BANDS_FT4 = [
    ("80m", 3575500),
    ("40m", 7047500),
    ("30m", 10140000),
    ("20m", 14080000),
]
BANDS_WSPR = [
    ("80m", 3568600),
    ("60m", 5287200),
    ("40m", 7038600),
    ("30m", 10138700),
    ("20m", 14095600),
]
WSPR_POWERS = [0, 3, 7, 10, 13, 17, 20, 23, 27, 30, 33, 37, 40, 43, 47, 50]
WSPR_PCTS   = [0, 10, 20, 25, 33, 50, 100]
STD_CALL_RE = re.compile(r"^([A-Z]{0,2}|[A-Z][0-9]|[0-9][A-Z])[0-9][A-Z]{0,3}$")
GRID4_RE    = re.compile(r"^[A-R]{2}[0-9]{2}$")


def parse_kv(tokens):
    out = {}
    for t in tokens:
        if "=" in t:
            k, v = t.split("=", 1)
            out[k] = v
    return out


def base_call(c: str) -> str:
    clean = c.replace("<", "").replace(">", "").strip().upper()
    if not clean or clean == "...":
        return ""
    parts = [p for p in clean.split("/") if p]
    if len(parts) <= 1:
        return clean
    best, best_score = parts[0], -1
    for p in parts:
        score = len(p)
        if STD_CALL_RE.match(p):
            score += 100
        elif any(ch.isdigit() for ch in p):
            score += 20
        if score > best_score:
            best_score, best = score, p
    return best


def is_directed_to_me(msg: str, my_call: str) -> bool:
    if not my_call or not msg:
        return False
    toks = msg.strip().split()
    if not toks or toks[0].upper() == "CQ":
        return False
    return base_call(toks[0]) == base_call(my_call)


def parse_decode_for_answer(d: dict, my_call: str):
    toks = (d.get("message") or "").strip().split()
    if len(toks) < 2:
        return None
    dx_call, dx_grid = "", ""
    def is_g4(s):
        u = s.upper()
        return bool(GRID4_RE.match(u)) and u != "RR73"
    if toks[0].upper() == "CQ":
        if len(toks) >= 3 and not is_g4(toks[2]) and toks[1].isalpha() and len(toks[1]) <= 4:
            dx_call = toks[2]
            if len(toks) >= 4 and is_g4(toks[3]):
                dx_grid = toks[3]
        else:
            dx_call = toks[1]
            if len(toks) >= 3 and is_g4(toks[2]):
                dx_grid = toks[2]
    else:
        dx_call = toks[1]
        if len(toks) >= 3 and is_g4(toks[2]):
            dx_grid = toks[2]
    dx_call = dx_call.replace("<", "").replace(">", "").upper()
    if not dx_call or dx_call == "..." or base_call(dx_call) == base_call(my_call):
        return None
    utc = str(d.get("utc", "00"))
    sec = int(utc[-2:]) if len(utc) >= 2 and utc[-2:].isdigit() else 0
    decoded_even = (sec % 30) < 15
    return dx_call, dx_grid.upper(), (not decoded_even)


def parse_decode_fields(fields):
    # mode, utc, snr, dt, freq_hz, dial_freq_hz, is_cq, message, raw [, rf_mhz, drift, call, grid, dbm]
    d = {
        "mode": fields[0],
        "utc": fields[1],
        "snr": int(fields[2]),
        "dt": float(fields[3]),
        "freq_hz": int(fields[4]),
        "dial_freq_hz": int(fields[5]),
        "is_cq": fields[6] == "1",
        "message": fields[7],
        "raw": fields[8] if len(fields) > 8 else fields[7],
        "is_tx": False,
    }
    if len(fields) >= 14 and fields[0] == "WSPR":
        d["rf_freq_mhz"] = float(fields[9])
        d["drift"] = int(fields[10])
        d["callsign"] = fields[11]
        d["grid"] = fields[12]
        d["power_dbm"] = int(fields[13])
    return d


class ForkedJtxTui:
    def __init__(self, sock_path: str):
        self.sock_path = sock_path
        self.sock = None
        self.rxbuf = b""
        self.connected = False
        self.last_connect_try = 0.0
        self.collecting_decodes = False

        self.my_call = ""
        self.my_grid = ""
        self.status = {
            "running": False, "mode": "FT8", "depth": 3, "tr_period": 15.0,
            "dial": 0, "rx": 1500, "tx": 1500, "rx_db": 0.0,
            "tx_active": False, "rig_online": False, "ptt": False,
        }
        self.qso = {
            "state": "IDLE", "tx_enabled": False, "auto_seq": True, "tx_even": True,
            "hold_tx": False, "active_tx": 6, "tx_cycles": 0, "logged": 0,
            "dx_call": "", "dx_grid": "", "rpt_sent": "-10", "rpt_rcvd": "",
            "active_msg": "", "tx_msgs": [""] * 6,
        }
        self.wspr = {
            "tx_enabled": False, "tx_next": False, "tx_pct": 20, "power_dbm": 37,
            "tx_freq_hz": 1500, "tx_count": 0, "wspr_call": "", "next_msg": "--", "last_msg": "",
        }
        self.decodes = []
        self.cq_only = False
        self.selected = -1
        self.follow_tail = True
        self.last_log = "Connecting to forkedjtxd..."
        self.last_err = False
        self.pending_cmds = []

    def disconnect(self):
        if self.sock:
            try:
                self.sock.close()
            except Exception:
                pass
        self.sock = None
        self.connected = False
        self.rxbuf = b""
        self.collecting_decodes = False
        self.pending_cmds.clear()

    def connect(self):
        self.disconnect()
        self.last_connect_try = time.monotonic()
        try:
            s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            s.settimeout(2.0)
            s.connect(self.sock_path)
            s.setblocking(False)
            self.sock = s
            self.connected = True
            self.last_log = f"Connected to {self.sock_path}"
            self.last_err = False
            self.send_cmd("events on", "_ev")
            self.send_cmd("status", "status")
            self.send_cmd("config", "config")
            self.send_cmd("qso status", "qso")
            self.send_cmd("wspr status", "wspr")
            self.send_cmd("decodes 120", "decodes")
        except Exception as e:
            self.last_log = f"Waiting for {self.sock_path}: {e}"
            self.last_err = True

    def send_cmd(self, line: str, tag: str = ""):
        if not self.connected or not self.sock:
            return
        try:
            self.sock.sendall((line + "\n").encode("utf-8"))
            self.pending_cmds.append(tag)
        except Exception as e:
            self.last_log = f"Socket write error: {e}"
            self.last_err = True
            self.disconnect()

    def apply_status_kv(self, kv):
        if "running" in kv: self.status["running"] = kv["running"] == "1"
        if "mode" in kv: self.status["mode"] = kv["mode"]
        if "depth" in kv: self.status["depth"] = int(kv["depth"])
        if "tr_period" in kv: self.status["tr_period"] = float(kv["tr_period"])
        if "dial" in kv: self.status["dial"] = int(kv["dial"])
        if "rx" in kv: self.status["rx"] = int(kv["rx"])
        if "tx" in kv: self.status["tx"] = int(kv["tx"])
        if "rx_db" in kv: self.status["rx_db"] = float(kv["rx_db"])
        if "tx_active" in kv: self.status["tx_active"] = kv["tx_active"] == "1"
        if "rig_online" in kv: self.status["rig_online"] = kv["rig_online"] == "1"
        if "ptt" in kv: self.status["ptt"] = kv["ptt"] == "1"

    def apply_qso_kv(self, kv):
        self.qso["state"] = kv.get("state", "IDLE")
        self.qso["tx_enabled"] = kv.get("tx_enabled") == "1"
        self.qso["auto_seq"] = kv.get("auto_seq") == "1"
        self.qso["tx_even"] = kv.get("tx_even") == "1"
        self.qso["hold_tx"] = kv.get("hold_tx") == "1"
        self.qso["active_tx"] = int(kv.get("active_tx", "6"))
        self.qso["tx_cycles"] = int(kv.get("tx_cycles", "0"))
        self.qso["logged"] = int(kv.get("logged", "0"))
        self.qso["dx_call"] = kv.get("dx_call", "")
        self.qso["dx_grid"] = kv.get("dx_grid", "")
        self.qso["rpt_sent"] = kv.get("rpt_sent", "-10")
        self.qso["rpt_rcvd"] = kv.get("rpt_rcvd", "")
        self.qso["active_msg"] = kv.get("active_msg", "")
        self.qso["tx_msgs"] = [kv.get(f"tx{i}", "") for i in range(1, 7)]

    def apply_wspr_kv(self, kv):
        self.wspr["tx_enabled"] = kv.get("tx_enabled") == "1"
        self.wspr["tx_next"] = kv.get("tx_next") == "1"
        self.wspr["tx_pct"] = int(kv.get("tx_pct", "20"))
        self.wspr["power_dbm"] = int(kv.get("power_dbm", "37"))
        self.wspr["tx_freq_hz"] = int(kv.get("tx_freq_hz", "1500"))
        self.wspr["tx_count"] = int(kv.get("tx_count", "0"))
        self.wspr["wspr_call"] = kv.get("wspr_call", "")
        self.wspr["next_msg"] = kv.get("next_msg", "--")
        self.wspr["last_msg"] = kv.get("last_msg", "")

    def append_decode(self, d: dict):
        self.decodes.append(d)
        if len(self.decodes) > 300:
            self.decodes = self.decodes[-300:]
        if self.follow_tail:
            self.selected = -1

    def handle_line(self, line: str):
        if not line:
            return
        if line.startswith("event\t"):
            parts = line.split("\t")
            kind = parts[1] if len(parts) > 1 else ""
            if kind == "rig" and len(parts) >= 7:
                self.status["rig_online"] = parts[2] == "1"
                f = int(parts[3])
                if f > 0:
                    self.status["dial"] = f
                self.status["ptt"] = parts[6] == "1"
            elif kind == "rx_level" and len(parts) >= 3:
                self.status["rx_db"] = float(parts[2])
            elif kind == "decode" and len(parts) >= 11:
                self.append_decode(parse_decode_fields(parts[2:]))
            elif kind == "tx" and len(parts) >= 3:
                self.status["tx_active"] = parts[2] == "1"
            elif kind == "qso":
                self.apply_qso_kv(parse_kv(parts[2:]))
            elif kind == "wspr_tx":
                self.apply_wspr_kv(parse_kv(parts[2:]))
            elif kind == "qso_logged" and len(parts) >= 9:
                self.last_log = f"LOGGED QSO: {parts[2]} ({parts[3] or '-'}) sent={parts[4]} rcvd={parts[5]}"
                self.last_err = False
            elif kind == "status" and len(parts) >= 3:
                msg = parts[2]
                self.last_log = msg
                self.last_err = False
                # Interleave our own TX FT8 line in yellow inside the decode list!
                m = re.match(r"^TX FT8 \[(EVEN|ODD)\]: (.+) @ (\d+) Hz$", msg)
                if m:
                    self.append_decode({
                        "mode": "FT8",
                        "utc": time.strftime("%H%M%S", time.gmtime()),
                        "snr": 0, "dt": 0.0, "freq_hz": int(m.group(3)),
                        "dial_freq_hz": self.status["dial"], "is_cq": False,
                        "message": m.group(2), "raw": msg, "is_tx": True,
                    })
            elif kind == "error" and len(parts) >= 3:
                self.last_log = f"ERR: {parts[2]}"
                self.last_err = True
            return

        if self.collecting_decodes:
            if line == "end":
                self.collecting_decodes = False
            elif line.startswith("decode\t"):
                parts = line.split("\t")
                if len(parts) >= 10:
                    self.append_decode(parse_decode_fields(parts[1:]))
            return

        tag = self.pending_cmds.pop(0) if self.pending_cmds else ""
        if line.startswith("err"):
            self.last_log = line
            self.last_err = True
            return

        if tag == "decodes":
            self.decodes.clear()
            self.collecting_decodes = True
        elif tag == "status":
            self.apply_status_kv(parse_kv(line.split()[1:]))
        elif tag == "config":
            kv = parse_kv(line.split("\t")[1:])
            self.my_call = kv.get("my_callsign", "")
            self.my_grid = kv.get("my_grid", "")
        elif tag == "qso":
            self.apply_qso_kv(parse_kv(line.split("\t")[1:]))
        elif tag == "wspr":
            self.apply_wspr_kv(parse_kv(line.split("\t")[1:]))
        elif tag == "mode":
            kv = parse_kv(line.split()[1:])
            if "mode" in kv: self.status["mode"] = kv["mode"]
            if "tr_period" in kv: self.status["tr_period"] = float(kv["tr_period"])
        elif tag == "depth":
            kv = parse_kv(line.split()[1:])
            if "depth" in kv: self.status["depth"] = int(kv["depth"])
        elif tag in ("tune", "halt"):
            kv = parse_kv(line.split()[1:])
            if "tx_active" in kv: self.status["tx_active"] = kv["tx_active"] == "1"

    def poll_socket(self):
        if not self.connected:
            if time.monotonic() - self.last_connect_try >= 2.0:
                self.connect()
            return
        try:
            r, _, _ = select.select([self.sock], [], [], 0.0)
            if not r:
                return
            chunk = self.sock.recv(16384)
            if not chunk:
                self.last_log = "Daemon disconnected; reconnecting..."
                self.last_err = True
                self.disconnect()
                return
            self.rxbuf += chunk
            while b"\n" in self.rxbuf:
                raw, self.rxbuf = self.rxbuf.split(b"\n", 1)
                self.handle_line(raw.decode("utf-8", "replace").rstrip("\r"))
        except BlockingIOError:
            pass
        except Exception as e:
            self.last_log = f"Socket error: {e}"
            self.last_err = True
            self.disconnect()

    def visible_decodes(self):
        mode = self.status["mode"]
        if mode == "WSPR":
            return [d for d in self.decodes if d["mode"] == "WSPR"]
        rows = [d for d in self.decodes if d["mode"] != "WSPR"]
        if self.cq_only:
            rows = [d for d in rows if d["is_cq"] or d["is_tx"] or is_directed_to_me(d["message"], self.my_call)]
        return rows

    def prompt_line(self, stdscr, prompt: str) -> str:
        h, w = stdscr.getmaxyx()
        curses.echo()
        curses.curs_set(1)
        try:
            stdscr.move(h - 1, 0)
            stdscr.clrtoeol()
            stdscr.addnstr(h - 1, 0, prompt, w - 1, curses.A_BOLD)
            stdscr.refresh()
            stdscr.nodelay(False)
            raw = stdscr.getstr(h - 1, min(len(prompt), w - 2), 24)
            return raw.decode("utf-8", "replace").strip()
        except Exception:
            return ""
        finally:
            stdscr.nodelay(True)
            curses.noecho()
            curses.curs_set(0)

    def handle_key(self, stdscr, ch: int) -> bool:
        rows = self.visible_decodes()
        n = len(rows)
        mode = self.status["mode"]

        if ch in (ord("q"), ord("Q")):
            return False
        elif ch in (curses.KEY_UP, ord("k")):
            if n > 0:
                self.selected = (n - 2 if self.selected < 0 else max(0, self.selected - 1))
                self.follow_tail = (self.selected == n - 1)
        elif ch in (curses.KEY_DOWN, ord("j")):
            if n > 0:
                if self.selected < 0 or self.selected >= n - 1:
                    self.selected = -1
                    self.follow_tail = True
                else:
                    self.selected += 1
                    self.follow_tail = (self.selected == n - 1)
        elif ch == ord("G"):
            self.selected = -1
            self.follow_tail = True
        elif ch in (10, 13, curses.KEY_ENTER):
            if mode == "FT8" and n > 0:
                idx = (n - 1) if self.selected < 0 else min(self.selected, n - 1)
                d = rows[idx]
                if not d.get("is_tx"):
                    parsed = parse_decode_for_answer(d, self.my_call)
                    if parsed:
                        dx, grid, tx_even = parsed
                        slot = "even" if tx_even else "odd"
                        self.status["rx"] = d["freq_hz"]
                        if not self.qso["hold_tx"]:
                            self.status["tx"] = d["freq_hz"]
                        self.send_cmd(f"qso call {dx} {grid or '-'} {d['snr']} {slot} {d['freq_hz']}", "qso")
                        self.last_log = f"Calling {dx} ({grid or '-'}) on {slot.upper()} @ {d['freq_hz']} Hz"
                        self.last_err = False
        elif ch == ord("r"):
            if n > 0:
                idx = (n - 1) if self.selected < 0 else min(self.selected, n - 1)
                hz = rows[idx]["freq_hz"]
                self.status["rx"] = hz
                tx_hz = self.status["tx"] if self.qso["hold_tx"] else hz
                self.status["tx"] = tx_hz
                self.send_cmd(f"rxfreq {hz} {tx_hz}", "")
        elif ch == ord("c") and mode == "FT8":
            slot = "even" if self.qso["tx_even"] else "odd"
            self.send_cmd(f"qso cq {slot}", "qso")
        elif ch == ord("e"):
            if mode == "WSPR":
                self.send_cmd(f"wspr enable {0 if self.wspr['tx_enabled'] else 1}", "wspr")
            else:
                self.send_cmd(f"qso enable {0 if self.qso['tx_enabled'] else 1}", "qso")
        elif ch == ord("n") and mode == "WSPR":
            self.send_cmd(f"wspr next {0 if self.wspr['tx_next'] else 1}", "wspr")
        elif ch in (ord("h"), ord("H"), 27):  # h or Esc = emergency Halt TX
            self.send_cmd("halt", "halt")
            self.send_cmd("qso status", "qso")
            self.send_cmd("wspr status", "wspr")
        elif ch == ord("x") and mode == "FT8":
            self.send_cmd("qso clear", "qso")
        elif ch in (ord("1"), ord("2"), ord("3"), ord("4"), ord("5"), ord("6")) and mode == "FT8":
            self.send_cmd(f"qso tx {ch - ord('0')}", "qso")
        elif ch == ord("s") and mode == "FT8":
            self.send_cmd(f"qso slot {'odd' if self.qso['tx_even'] else 'even'}", "qso")
        elif ch == ord("o") and mode == "FT8":
            self.send_cmd(f"qso hold {0 if self.qso['hold_tx'] else 1}", "qso")
        elif ch == ord("a") and mode == "FT8":
            self.send_cmd(f"qso autoseq {0 if self.qso['auto_seq'] else 1}", "qso")
        elif ch == ord("m"):
            order = ["FT8", "FT4", "WSPR"]
            nxt = order[(order.index(mode) + 1) % len(order)] if mode in order else "FT8"
            self.send_cmd(f"mode {nxt}", "mode")
            # Auto-tune default frequency for current band if known
            self.send_cmd("qso status", "qso")
            self.send_cmd("wspr status", "wspr")
        elif ch == ord("d"):
            nd = (self.status["depth"] % 3) + 1
            self.send_cmd(f"depth {nd}", "depth")
        elif ch == ord("b"):
            bands = BANDS_WSPR if mode == "WSPR" else (BANDS_FT4 if mode == "FT4" else BANDS_FT8)
            dial = self.status["dial"]
            cur_i = -1
            for i, (_, f) in enumerate(bands):
                if abs(dial - f) < 300000:
                    cur_i = i
                    break
            lbl, nf = bands[(cur_i + 1) % len(bands)]
            self.send_cmd(f"freq {nf}", "")
            self.last_log = f"Tuning {lbl} {mode}: {nf/1e6:.4f} MHz"
            self.last_err = False
        elif ch == ord("f"):
            val = self.prompt_line(stdscr, "Dial freq (Hz, or MHz with decimal, e.g. 14.074): ")
            if val:
                try:
                    hz = int(round(float(val) * 1e6)) if "." in val else int(val)
                    if hz > 100000:
                        self.send_cmd(f"freq {hz}", "")
                except ValueError:
                    self.last_log = f"Invalid frequency: {val}"
                    self.last_err = True
        elif ch == ord("p") and mode == "WSPR":
            p = self.wspr["power_dbm"]
            i = WSPR_POWERS.index(p) if p in WSPR_POWERS else 11
            np = WSPR_POWERS[(i + 1) % len(WSPR_POWERS)]
            self.send_cmd(f"wspr power {np}", "wspr")
        elif ch == ord("%") and mode == "WSPR":
            pct = self.wspr["tx_pct"]
            i = WSPR_PCTS.index(pct) if pct in WSPR_PCTS else 2
            np = WSPR_PCTS[(i + 1) % len(WSPR_PCTS)]
            self.send_cmd(f"wspr pct {np}", "wspr")
        elif ch == ord("t"):
            if self.status["tx_active"]:
                self.send_cmd("tune 0", "tune")
            else:
                hz = self.wspr["tx_freq_hz"] if mode == "WSPR" else self.status["tx"]
                self.send_cmd(f"tune 1 {hz}", "tune")
        elif ch == ord("g"):
            self.cq_only = not self.cq_only
        return True

    def draw(self, stdscr):
        stdscr.erase()
        h, w = stdscr.getmaxyx()
        if h < 12 or w < 60:
            stdscr.addnstr(0, 0, "Terminal too small (min 60x12)", max(1, w - 1))
            stdscr.refresh()
            return

        C_HDR  = curses.color_pair(1) | curses.A_BOLD
        C_CQ   = curses.color_pair(2)
        C_TOME = curses.color_pair(3) | curses.A_BOLD
        C_TX   = curses.color_pair(4) | curses.A_BOLD
        C_INFO = curses.color_pair(5)
        C_ERR  = curses.color_pair(3) | curses.A_BOLD
        C_OK   = curses.color_pair(2) | curses.A_BOLD

        # Row 0: Header / Station / Rig / Clock
        now = time.time()
        utc_str = time.strftime("%H:%M:%S UTC", time.gmtime(now))
        mode = self.status["mode"]
        trp = 120.0 if mode == "WSPR" else (7.5 if mode == "FT4" else 15.0)
        slot_pos = now % trp
        parity = "EVEN" if int(now // trp) % 2 == 0 else "ODD "
        dial_mhz = f"{self.status['dial']/1e6:.6f}" if self.status["dial"] > 0 else "--------"
        tx_tag = " [TX]" if self.status["tx_active"] else (" [PTT]" if self.status["ptt"] else "")
        rig_tag = "CAT:OK" if self.status["rig_online"] else "CAT:--"
        top = (
            f" forkedjtx | {self.my_call or 'N0CALL'} ({self.my_grid or '----'}) | "
            f"{mode} d{self.status['depth']} | {dial_mhz} MHz | "
            f"RX:{self.status['rx']} TX:{self.status['tx']} | "
            f"{self.status['rx_db']:4.1f}dB | {rig_tag} | {utc_str} [{parity} {slot_pos:04.1f}/{int(trp)}s]{tx_tag}"
        )
        stdscr.addnstr(0, 0, top.ljust(w), w - 1, C_TX if self.status["tx_active"] else C_HDR)

        # Row 1: Column header
        if mode == "WSPR":
            col_hdr = " UTC   dB   DT   Freq (MHz)   Drf Callsign     Grid   dBm"
        else:
            filt = " [CQ/ME ONLY]" if self.cq_only else ""
            col_hdr = f" UTC     dB   DT   Hz  Message{filt}"
        stdscr.addnstr(1, 0, col_hdr.ljust(w), w - 1, curses.A_REVERSE)

        # Reserve bottom rows for QSO/WSPR panel + log + hotkeys
        panel_h = 3 if mode == "FT8" else 2
        footer_y = h - panel_h - 2
        list_h = max(1, footer_y - 2)

        rows = self.visible_decodes()
        n = len(rows)
        sel = (n - 1) if (self.selected < 0 or self.selected >= n) else self.selected
        start = max(0, sel - list_h + 1) if n > list_h else 0
        if self.follow_tail and n > list_h:
            start = n - list_h

        for i in range(list_h):
            idx = start + i
            y = 2 + i
            if idx >= n:
                break
            d = rows[idx]
            is_sel = (idx == sel and not self.follow_tail) or (idx == sel and self.selected >= 0)
            if mode == "WSPR":
                f_mhz = d.get("rf_freq_mhz") or ((d["dial_freq_hz"] + d["freq_hz"]) / 1e6)
                line = f" {d['utc']:4s} {d['snr']:+3d} {d['dt']:+4.1f}  {f_mhz:10.6f}  {d.get('drift',0):+3d} {d.get('callsign',''):<12s} {d.get('grid',''):<6s} {d.get('power_dbm',0):2d}"
                attr = C_INFO
            else:
                if d.get("is_tx"):
                    line = f" {d['utc']:6s}  TX  --- {d['freq_hz']:4d}  {d['message']}"
                    attr = C_TX
                else:
                    line = f" {d['utc']:6s} {d['snr']:+3d} {d['dt']:+4.1f} {d['freq_hz']:4d}  {d['message']}"
                    if is_directed_to_me(d["message"], self.my_call):
                        attr = C_TOME
                    elif d["is_cq"]:
                        attr = C_CQ
                    elif abs(d["freq_hz"] - self.status["rx"]) <= 50:
                        attr = C_INFO
                    else:
                        attr = curses.A_NORMAL
            if is_sel:
                attr |= curses.A_REVERSE
            stdscr.addnstr(y, 0, line.ljust(w), w - 1, attr)

        # Separator + Mode Panel
        stdscr.hline(footer_y, 0, curses.ACS_HLINE, w - 1)
        py = footer_y + 1
        if mode == "FT8":
            q = self.qso
            arm = "TX:ARMED" if q["tx_enabled"] else "TX:OFF"
            slot = "EVEN" if q["tx_even"] else "ODD"
            opts = f"Slot:{slot} Auto:{'ON' if q['auto_seq'] else 'OFF'} HoldTX:{'ON' if q['hold_tx'] else 'OFF'}"
            p1 = (
                f" FT8 QSO [{q['state']}] {arm} | DX:{q['dx_call'] or '--'} ({q['dx_grid'] or '----'}) "
                f"S:{q['rpt_sent']} R:{q['rpt_rcvd'] or '--'} | QSOs:{q['logged']} | {opts}"
            )
            stdscr.addnstr(py, 0, p1.ljust(w), w - 1, C_TOME if q["tx_enabled"] else C_OK)

            # Tx1..Tx6 preview line
            x = 1
            for i in range(6):
                tag = f"[{i+1}:{q['tx_msgs'][i] or '--'}] "
                a = C_TX if (q["active_tx"] == i + 1 and q["tx_enabled"]) else (
                    curses.A_REVERSE if q["active_tx"] == i + 1 else curses.A_NORMAL)
                if x < w - 2:
                    stdscr.addnstr(py + 1, x, tag, max(0, w - 1 - x), a)
                x += len(tag)
        elif mode == "WSPR":
            ws = self.wspr
            st = "TX ACTIVE" if self.status["tx_active"] else ("TX NEXT" if ws["tx_next"] else (f"ARMED({ws['tx_pct']}%)" if ws["tx_enabled"] else "IDLE"))
            p1 = (
                f" WSPR TX [{st}] | Next: {ws['next_msg']} | Last: {ws['last_msg'] or '--'} | "
                f"Pwr:{ws['power_dbm']}dBm TX%:{ws['tx_pct']}% Hz:{ws['tx_freq_hz']} | Sent:{ws['tx_count']}"
            )
            stdscr.addnstr(py, 0, p1.ljust(w), w - 1, C_TOME if (ws["tx_enabled"] or ws["tx_next"]) else C_INFO)
        else:
            stdscr.addnstr(py, 0, f" {mode} RX Monitor (use 'm' to switch mode, 'b' band, 'd' depth)".ljust(w), w - 1, C_INFO)

        # Status log line
        log_y = h - 2
        stdscr.addnstr(log_y, 0, f" {self.last_log}".ljust(w), w - 1, C_ERR if self.last_err else curses.A_DIM)

        # Hotkey help line
        if mode == "WSPR":
            keys = " [e]EnableTX [n]TXNext [h]Halt [p]Pwr [%]TX% [b]Band [f]Freq [m]Mode [t]Tune [q]Quit"
        else:
            keys = " [Enter]Call [c]CQ [e]EnableTX [h]Halt [x]Clear [1-6]Tx [s]Slot [o]Hold [b]Band [m]Mode [d]Depth [g]CQOnly [q]Quit"
        stdscr.addnstr(h - 1, 0, keys.ljust(w), w - 1, curses.A_REVERSE)
        stdscr.refresh()

    def run(self, stdscr):
        curses.curs_set(0)
        curses.start_color()
        curses.use_default_colors()
        curses.init_pair(1, curses.COLOR_WHITE, curses.COLOR_BLUE)
        curses.init_pair(2, curses.COLOR_GREEN, -1)
        curses.init_pair(3, curses.COLOR_RED, -1)
        curses.init_pair(4, curses.COLOR_YELLOW, -1)
        curses.init_pair(5, curses.COLOR_CYAN, -1)
        stdscr.nodelay(True)
        stdscr.keypad(True)

        self.connect()
        last_draw = 0.0
        while True:
            self.poll_socket()
            ch = stdscr.getch()
            if ch != -1:
                if not self.handle_key(stdscr, ch):
                    break
                self.draw(stdscr)
                last_draw = time.monotonic()
            now = time.monotonic()
            if now - last_draw >= 0.2:
                self.draw(stdscr)
                last_draw = now
            time.sleep(0.03)
        self.disconnect()


def main():
    ap = argparse.ArgumentParser(description="Local text-based UI (TUI) for forkedjtxd")
    ap.add_argument("-s", "--socket", default="/tmp/forkedjtxd.sock", help="forkedjtxd UNIX socket path")
    args = ap.parse_args()
    tui = ForkedJtxTui(args.socket)
    try:
        curses.wrapper(tui.run)
    except KeyboardInterrupt:
        tui.disconnect()


if __name__ == "__main__":
    main()

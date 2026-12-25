#!/usr/bin/env python3
"""Local text-based UI (TUI) for forkedjtxd over its plain-text UNIX socket.

Zero external dependencies (Python 3 stdlib curses + socket + base64).
Features:
  - Split-pane view: Band Activity (left) + Active QSO / RX Transcript (right)
  - 2-row live Unicode spectrum bar (200-3000 Hz) with R/T markers + [F] Find Clear TX Hz
  - Worked-before (B4) dupe tracking from forkedjtx_log.adi + [Tab] next unworked CQ + [/] filter
  - Live UTC slot progress bar, TX cycle counter, and auto-QSY on mode switch
"""
import argparse
import base64
import curses
import os
import re
import select
import socket
import time

BANDS = {
    "FT8":  [("80m", 3573000), ("60m", 5357000), ("40m", 7074000), ("30m", 10136000), ("20m", 14074000)],
    "FT4":  [("80m", 3575500), ("40m", 7047500), ("30m", 10140000), ("20m", 14080000)],
    "WSPR": [("80m", 3568600), ("60m", 5287200), ("40m", 7038600), ("30m", 10138700), ("20m", 14095600)],
}
BAND_RANGES = [
    ("80m", 3500000, 4000000),
    ("60m", 5250000, 5450000),
    ("40m", 7000000, 7300000),
    ("30m", 10100000, 10150000),
    ("20m", 14000000, 14350000),
]
WSPR_POWERS = [0, 3, 7, 10, 13, 17, 20, 23, 27, 30, 33, 37, 40, 43, 47, 50]
WSPR_PCTS   = [0, 10, 20, 25, 33, 50, 100]
STD_CALL_RE = re.compile(r"^([A-Z]{0,2}|[A-Z][0-9]|[0-9][A-Z])[0-9][A-Z]{0,3}$")
GRID4_RE    = re.compile(r"^[A-R]{2}[0-9]{2}$")
ADIF_TAG_RE = re.compile(r"<([A-Za-z0-9_]+):(\d+)(?::[^>]*)?>", re.I)
BLOCKS      = " ▁▂▃▄▅▆▇█"


def detect_band(freq_hz: int) -> str:
    for lbl, lo, hi in BAND_RANGES:
        if lo <= freq_hz <= hi:
            return lbl
    return ""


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


def extract_sender(msg: str) -> str:
    toks = (msg or "").strip().split()
    if len(toks) < 2:
        return ""
    if toks[0].upper() == "CQ":
        if len(toks) >= 3 and toks[1].isalpha() and len(toks[1]) <= 4 and not GRID4_RE.match(toks[2].upper()):
            return toks[2].replace("<", "").replace(">", "").upper()
        return toks[1].replace("<", "").replace(">", "").upper()
    return toks[1].replace("<", "").replace(">", "").upper()


def parse_decode_for_answer(d: dict, my_call: str, mode: str = "FT8"):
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
    decoded_even = ((sec % 15) < 7) if mode == "FT4" else ((sec % 30) < 15)
    return dx_call, dx_grid.upper(), (not decoded_even)


def parse_decode_fields(fields):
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


def load_worked_adif() -> set:
    """Return set of (base_call, band_label) from forkedjtx_log.adi."""
    xdg = os.environ.get("XDG_DATA_HOME") or os.path.join(os.path.expanduser("~"), ".local", "share")
    path = os.path.join(xdg, "forkedjtx", "forkedjtx_log.adi")
    worked = set()
    if not os.path.isfile(path):
        return worked
    try:
        txt = open(path, "r", errors="ignore").read()
        for rec in re.split(r"<eor>", txt, flags=re.I):
            fields = {}
            pos = 0
            while True:
                m = ADIF_TAG_RE.search(rec, pos)
                if not m:
                    break
                name = m.group(1).lower()
                ln = int(m.group(2))
                val = rec[m.end():m.end() + ln]
                fields[name] = val.strip()
                pos = m.end() + ln
            call = base_call(fields.get("call", ""))
            freq_s = fields.get("freq", "")
            if call and freq_s:
                try:
                    band = detect_band(int(round(float(freq_s) * 1e6)))
                    worked.add((call, band))
                except ValueError:
                    pass
    except Exception:
        pass
    return worked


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
        self.worked = load_worked_adif()
        self.show_spectrum = True
        self.spec_df = 12000.0 / 2048.0
        self.spec_avg = None  # smoothed float array of spectrum bins (0..255)
        self.cq_only = False
        self.filter_text = ""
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
            self.last_log = f"Connected ({len(self.worked)} worked QSOs loaded from ADIF)"
            self.last_err = False
            self.send_cmd("events on", "_ev")
            if self.show_spectrum:
                self.send_cmd("spectrum on", "_sp")
            self.send_cmd("status", "status")
            self.send_cmd("config", "config")
            self.send_cmd("qso status", "qso")
            self.send_cmd("wspr status", "wspr")
            self.send_cmd("decodes 150", "decodes")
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
        if len(self.decodes) > 400:
            self.decodes = self.decodes[-400:]
        if self.follow_tail:
            self.selected = -1

    def is_worked(self, call: str, dial_hz: int) -> bool:
        bc = base_call(call)
        if not bc:
            return False
        band = detect_band(dial_hz or self.status["dial"])
        return (bc, band) in self.worked

    def handle_line(self, line: str):
        if not line:
            return
        if line.startswith("event\t"):
            parts = line.split("\t")
            kind = parts[1] if len(parts) > 1 else ""
            if kind == "spectrum" and len(parts) >= 6:
                try:
                    self.spec_df = float(parts[2])
                    raw = base64.b64decode(parts[5])
                    if self.spec_avg is None or len(self.spec_avg) != len(raw):
                        self.spec_avg = [float(b) for b in raw]
                    else:
                        a = self.spec_avg
                        for i, b in enumerate(raw):
                            a[i] = a[i] * 0.65 + b * 0.35
                except Exception:
                    pass
            elif kind == "rig" and len(parts) >= 7:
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
                dx = parts[2]
                band = detect_band(int(parts[6]))
                self.worked.add((base_call(dx), band))
                self.last_log = f"LOGGED QSO: {dx} ({parts[3] or '-'}) sent={parts[4]} rcvd={parts[5]}"
                self.last_err = False
            elif kind == "status" and len(parts) >= 3:
                msg = parts[2]
                self.last_log = msg
                self.last_err = False
                m = re.match(r"^TX (FT8|FT4) \[(EVEN|ODD)\]: (.+) @ (\d+) Hz$", msg)
                if m:
                    self.append_decode({
                        "mode": m.group(1),
                        "utc": time.strftime("%H%M%S", time.gmtime()),
                        "snr": 0, "dt": 0.0, "freq_hz": int(m.group(4)),
                        "dial_freq_hz": self.status["dial"], "is_cq": False,
                        "message": m.group(3), "raw": msg, "is_tx": True,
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
            chunk = self.sock.recv(32768)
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
        flt = self.filter_text.upper()
        if mode == "WSPR":
            rows = [d for d in self.decodes if d["mode"] == "WSPR"]
            if flt:
                rows = [d for d in rows if flt in f"{d.get('callsign','')} {d.get('grid','')} {d['message']}".upper()]
            return rows
        rows = [d for d in self.decodes if d["mode"] != "WSPR" and not d.get("is_tx")]
        if self.cq_only:
            rows = [d for d in rows if d["is_cq"] or is_directed_to_me(d["message"], self.my_call)]
        if flt:
            rows = [d for d in rows if flt in d["message"].upper()]
        return rows

    def qso_transcript_rows(self):
        """Right-pane rows in FT8/FT4: your TX + directed to you + active DX + near RX Hz."""
        dx_base = base_call(self.qso["dx_call"])
        rx_hz = self.status["rx"]
        out = []
        for d in self.decodes:
            if d["mode"] == "WSPR":
                continue
            if d.get("is_tx"):
                out.append(d)
                continue
            msg = d["message"]
            if is_directed_to_me(msg, self.my_call):
                out.append(d)
            elif dx_base and dx_base in msg.upper():
                out.append(d)
            elif abs(d["freq_hz"] - rx_hz) <= 30:
                out.append(d)
        return out

    def wspr_summary_rows(self):
        by_call = {}
        for d in self.decodes:
            if d["mode"] != "WSPR":
                continue
            c = d.get("callsign") or d["message"] or "?"
            cur = by_call.get(c)
            if not cur:
                by_call[c] = {
                    "call": c, "grid": d.get("grid", ""), "best": d["snr"],
                    "pwr": d.get("power_dbm", 0), "n": 1, "last": d["utc"],
                }
            else:
                cur["n"] += 1
                cur["last"] = d["utc"]
                if d["snr"] > cur["best"]:
                    cur["best"] = d["snr"]
                if d.get("grid") and not cur["grid"]:
                    cur["grid"] = d["grid"]
        return sorted(by_call.values(), key=lambda x: (-x["best"], x["call"]))

    def find_clear_tx_hz(self):
        if not self.spec_avg or self.spec_df <= 0:
            self.last_log = "No spectrum data yet (press 'v' to enable spectrum)"
            self.last_err = True
            return
        mode = self.status["mode"]
        lo_hz, hi_hz, bw_hz = (1410, 1590, 10) if mode == "WSPR" else (600, 2500, 55)
        n = len(self.spec_avg)
        half = max(1, int(round((bw_hz / 2.0) / self.spec_df)))
        lo_b = max(half, int(lo_hz / self.spec_df))
        hi_b = min(n - half - 1, int(hi_hz / self.spec_df))
        if hi_b <= lo_b:
            return
        best_b, best_score = lo_b, 1e18
        for b in range(lo_b, hi_b + 1):
            win = self.spec_avg[b - half:b + half + 1]
            # Penalize peaks strongly so we avoid narrow carriers
            score = sum(win) / len(win) + 0.5 * max(win)
            if score < best_score:
                best_score, best_b = score, b
        hz = int(round(best_b * self.spec_df))
        if mode == "WSPR":
            hz = max(1400, min(1600, hz))
            self.send_cmd(f"wspr freq {hz}", "wspr")
        else:
            self.status["tx"] = hz
            self.send_cmd(f"rxfreq {self.status['rx']} {hz}", "")
            if not self.qso["hold_tx"]:
                self.send_cmd("qso hold 1", "qso")
        self.last_log = f"Clear TX slot -> {hz} Hz"
        self.last_err = False

    def jump_next_unworked_cq(self):
        rows = self.visible_decodes()
        if not rows or self.status["mode"] == "WSPR":
            return
        n = len(rows)
        # Collect indices of unworked CQs (or any CQ if all worked), newest first
        cqs = []
        for i in range(n - 1, -1, -1):
            d = rows[i]
            if d["is_cq"]:
                sender = extract_sender(d["message"])
                if not self.is_worked(sender, d["dial_freq_hz"]):
                    cqs.append(i)
        if not cqs:
            cqs = [i for i in range(n - 1, -1, -1) if rows[i]["is_cq"]]
        if not cqs:
            self.last_log = "No CQ stations in buffer"
            self.last_err = False
            return
        cur = (n - 1) if self.selected < 0 else self.selected
        if cur in cqs:
            nxt = cqs[(cqs.index(cur) + 1) % len(cqs)]
        else:
            nxt = cqs[0]
        self.selected = nxt
        self.follow_tail = False
        d = rows[nxt]
        self.last_log = f"Selected CQ: {d['message']} ({d['snr']:+d} dB @ {d['freq_hz']} Hz) — Enter to call"
        self.last_err = False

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
            raw = stdscr.getstr(h - 1, min(len(prompt), w - 2), 28)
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
        elif ch == 9:  # Tab = jump to next unworked CQ
            self.jump_next_unworked_cq()
        elif ch == ord("/"):
            val = self.prompt_line(stdscr, "Filter call/grid (blank clears): ")
            self.filter_text = val.upper()
            self.selected = -1
            self.follow_tail = True
            self.last_log = f"Filter: '{self.filter_text}'" if self.filter_text else "Filter cleared"
            self.last_err = False
        elif ch in (10, 13, curses.KEY_ENTER):
            if mode in ("FT8", "FT4") and n > 0:
                idx = (n - 1) if self.selected < 0 else min(self.selected, n - 1)
                d = rows[idx]
                parsed = parse_decode_for_answer(d, self.my_call, mode)
                if parsed:
                    dx, grid, tx_even = parsed
                    slot = "even" if tx_even else "odd"
                    self.status["rx"] = d["freq_hz"]
                    if not self.qso["hold_tx"]:
                        self.status["tx"] = d["freq_hz"]
                    self.send_cmd(f"qso call {dx} {grid or '-'} {d['snr']} {slot} {d['freq_hz']}", "qso")
                    self.last_log = f"Calling {dx} ({grid or '-'}) on {slot.upper()} @ {self.status['tx']} Hz"
                    self.last_err = False
        elif ch == ord("r"):
            if n > 0:
                idx = (n - 1) if self.selected < 0 else min(self.selected, n - 1)
                hz = rows[idx]["freq_hz"]
                self.status["rx"] = hz
                tx_hz = self.status["tx"] if self.qso["hold_tx"] else hz
                self.status["tx"] = tx_hz
                self.send_cmd(f"rxfreq {hz} {tx_hz}", "")
        elif ch in (ord("["), ord("]"), ord("{"), ord("}")):
            step = -50 if ch == ord("[") else (50 if ch == ord("]") else (-10 if ch == ord("{") else 10))
            if mode == "WSPR":
                hz = max(1400, min(1600, self.wspr["tx_freq_hz"] + step))
                self.send_cmd(f"wspr freq {hz}", "wspr")
            else:
                hz = max(200, min(2900, self.status["tx"] + step))
                self.status["tx"] = hz
                self.send_cmd(f"rxfreq {self.status['rx']} {hz}", "")
        elif ch == ord("F"):
            self.find_clear_tx_hz()
        elif ch == ord("v"):
            self.show_spectrum = not self.show_spectrum
            self.send_cmd("spectrum on" if self.show_spectrum else "spectrum off", "_sp")
        elif ch == ord("c") and mode in ("FT8", "FT4"):
            slot = "even" if self.qso["tx_even"] else "odd"
            self.send_cmd(f"qso cq {slot}", "qso")
        elif ch == ord("e"):
            if mode == "WSPR":
                self.send_cmd(f"wspr enable {0 if self.wspr['tx_enabled'] else 1}", "wspr")
            else:
                self.send_cmd(f"qso enable {0 if self.qso['tx_enabled'] else 1}", "qso")
        elif ch == ord("n") and mode == "WSPR":
            self.send_cmd(f"wspr next {0 if self.wspr['tx_next'] else 1}", "wspr")
        elif ch in (ord("h"), ord("H"), 27):
            self.send_cmd("halt", "halt")
            self.send_cmd("qso status", "qso")
            self.send_cmd("wspr status", "wspr")
        elif ch == ord("x") and mode in ("FT8", "FT4"):
            self.send_cmd("qso clear", "qso")
        elif ch in (ord("1"), ord("2"), ord("3"), ord("4"), ord("5"), ord("6")) and mode in ("FT8", "FT4"):
            self.send_cmd(f"qso tx {ch - ord('0')}", "qso")
        elif ch == ord("s") and mode in ("FT8", "FT4"):
            self.send_cmd(f"qso slot {'odd' if self.qso['tx_even'] else 'even'}", "qso")
        elif ch == ord("o") and mode in ("FT8", "FT4"):
            self.send_cmd(f"qso hold {0 if self.qso['hold_tx'] else 1}", "qso")
        elif ch == ord("a") and mode in ("FT8", "FT4"):
            self.send_cmd(f"qso autoseq {0 if self.qso['auto_seq'] else 1}", "qso")
        elif ch == ord("m"):
            order = ["FT8", "FT4", "WSPR"]
            cur_band = detect_band(self.status["dial"])
            nxt = order[(order.index(mode) + 1) % len(order)] if mode in order else "FT8"
            self.send_cmd(f"mode {nxt}", "mode")
            # Auto-QSY to the matching band's default frequency for the new mode!
            if cur_band:
                for lbl, nf in BANDS[nxt]:
                    if lbl == cur_band:
                        self.send_cmd(f"freq {nf}", "")
                        self.last_log = f"Switched to {nxt} ({cur_band}: {nf/1e6:.4f} MHz)"
                        self.last_err = False
                        break
            self.send_cmd("qso status", "qso")
            self.send_cmd("wspr status", "wspr")
        elif ch == ord("d"):
            nd = (self.status["depth"] % 3) + 1
            self.send_cmd(f"depth {nd}", "depth")
        elif ch == ord("b"):
            bands = BANDS.get(mode, BANDS["FT8"])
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
            val = self.prompt_line(stdscr, "Dial freq (Hz or MHz with decimal, e.g. 14.074): ")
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
            self.send_cmd(f"wspr power {WSPR_POWERS[(i + 1) % len(WSPR_POWERS)]}", "wspr")
        elif ch == ord("%") and mode == "WSPR":
            pct = self.wspr["tx_pct"]
            i = WSPR_PCTS.index(pct) if pct in WSPR_PCTS else 2
            self.send_cmd(f"wspr pct {WSPR_PCTS[(i + 1) % len(WSPR_PCTS)]}", "wspr")
        elif ch == ord("t"):
            if self.status["tx_active"]:
                self.send_cmd("tune 0", "tune")
            else:
                hz = self.wspr["tx_freq_hz"] if mode == "WSPR" else self.status["tx"]
                self.send_cmd(f"tune 1 {hz}", "tune")
        elif ch == ord("g"):
            self.cq_only = not self.cq_only
        return True

    def draw_spectrum(self, stdscr, y: int, w: int, C_OK, C_TX, C_ERR, C_INFO):
        f_min, f_max = 200.0, 3000.0
        cols = max(10, w - 2)
        df = self.spec_df if self.spec_df > 0 else (12000.0 / 2048.0)

        # Row y: 1-row Unicode spectrum bar
        if self.spec_avg and len(self.spec_avg) > 8:
            nb = len(self.spec_avg)
            for c in range(cols):
                hz0 = f_min + (f_max - f_min) * c / cols
                hz1 = f_min + (f_max - f_min) * (c + 1) / cols
                b0 = max(0, min(nb - 1, int(hz0 / df)))
                b1 = max(b0 + 1, min(nb, int(hz1 / df) + 1))
                pk = max(self.spec_avg[b0:b1])
                lvl = min(8, max(0, int(pk * 8.9 / 255.0)))
                ch = BLOCKS[lvl]
                attr = C_ERR if lvl >= 7 else (C_TX if lvl >= 5 else (C_OK if lvl >= 2 else curses.A_DIM))
                try:
                    stdscr.addstr(y, 1 + c, ch, attr)
                except curses.error:
                    pass
        else:
            stdscr.addnstr(y, 1, ("waiting for spectrum...".ljust(cols)), cols, curses.A_DIM)

        # Row y+1: Frequency ticks + R / T markers
        ruler = [" "] * cols
        for tick in (500, 1000, 1500, 2000, 2500):
            pos = int(round((tick - f_min) / (f_max - f_min) * (cols - 1)))
            lbl = str(tick)
            if 0 <= pos and pos + len(lbl) < cols:
                for k, ch in enumerate(lbl):
                    ruler[pos + k] = ch
        stdscr.addnstr(y + 1, 1, "".join(ruler), cols, curses.A_DIM)

        rx_hz = self.status["rx"]
        tx_hz = self.wspr["tx_freq_hz"] if self.status["mode"] == "WSPR" else self.status["tx"]
        rx_c = max(0, min(cols - 1, int(round((rx_hz - f_min) / (f_max - f_min) * (cols - 1)))))
        tx_c = max(0, min(cols - 1, int(round((tx_hz - f_min) / (f_max - f_min) * (cols - 1)))))
        try:
            if rx_c == tx_c:
                stdscr.addstr(y + 1, 1 + rx_c, "◆", C_TX)
            else:
                stdscr.addstr(y + 1, 1 + rx_c, "R", C_INFO | curses.A_BOLD)
                stdscr.addstr(y + 1, 1 + tx_c, "T", C_ERR if self.status["tx_active"] else C_TX)
        except curses.error:
            pass

    def draw(self, stdscr):
        stdscr.erase()
        h, w = stdscr.getmaxyx()
        if h < 14 or w < 64:
            stdscr.addnstr(0, 0, "Terminal too small (min 64x14)", max(1, w - 1))
            stdscr.refresh()
            return

        C_HDR  = curses.color_pair(1) | curses.A_BOLD
        C_CQ   = curses.color_pair(2)
        C_TOME = curses.color_pair(3) | curses.A_BOLD
        C_TX   = curses.color_pair(4) | curses.A_BOLD
        C_INFO = curses.color_pair(5)
        C_ERR  = curses.color_pair(3) | curses.A_BOLD
        C_OK   = curses.color_pair(2) | curses.A_BOLD

        # Row 0: Header + Visual Slot Progress Bar
        now = time.time()
        utc_str = time.strftime("%H:%M:%S", time.gmtime(now))
        mode = self.status["mode"]
        trp = 120.0 if mode == "WSPR" else (7.5 if mode == "FT4" else 15.0)
        slot_idx = int(now // trp)
        slot_pos = now % trp
        is_even_now = (slot_idx % 2 == 0)
        parity = "E" if is_even_now else "O"

        bar_len = 12
        filled = min(bar_len, max(0, int(slot_pos / trp * bar_len)))
        bar = "█" * filled + "░" * (bar_len - filled)

        # Warn yellow in last 2.5s before our armed TX slot!
        armed_next = (
            (mode in ("FT8", "FT4") and self.qso["tx_enabled"] and (self.qso["tx_even"] != is_even_now) and (trp - slot_pos) <= 2.5) or
            (mode == "WSPR" and (self.wspr["tx_enabled"] or self.wspr["tx_next"]) and (trp - slot_pos) <= 5.0)
        )
        dial_mhz = f"{self.status['dial']/1e6:.6f}" if self.status["dial"] > 0 else "--------"
        tx_hz_disp = self.wspr["tx_freq_hz"] if mode == "WSPR" else self.status["tx"]
        tx_tag = " [TX]" if self.status["tx_active"] else (" [PTT]" if self.status["ptt"] else "")
        top = (
            f" {self.my_call or 'N0CALL'}({self.my_grid or '----'}) {mode} d{self.status['depth']} "
            f"{dial_mhz} RX:{self.status['rx']} TX:{tx_hz_disp} {self.status['rx_db']:4.1f}dB "
            f"{'CAT' if self.status['rig_online'] else '---'} {utc_str}Z {parity}[{bar}]{slot_pos:04.1f}s{tx_tag}"
        )
        hdr_attr = C_ERR if self.status["tx_active"] else (C_TX if armed_next else C_HDR)
        stdscr.addnstr(0, 0, top.ljust(w), w - 1, hdr_attr)

        # Optional Rows 1-2: Live Unicode Spectrum Strip
        y_hdr = 1
        if self.show_spectrum and h >= 18:
            self.draw_spectrum(stdscr, 1, w, C_OK, C_TX, C_ERR, C_INFO)
            y_hdr = 3

        # Split-pane layout if terminal >= 100 columns
        split = (w >= 100)
        left_w = int(w * 0.58) if split else (w - 1)
        right_x = left_w + 1
        right_w = (w - 1) - right_x if split else 0

        # Column headers
        if mode == "WSPR":
            lhdr = " UTC   dB   DT  Freq(MHz)  Drf Callsign    Grid  dBm"
            rhdr = " Heard WSPR Stations (Call / Grid / Best dB / N)"
        else:
            tags = []
            if self.cq_only: tags.append("CQ/ME")
            if self.filter_text: tags.append(f"/{self.filter_text}")
            ftag = f" [{' '.join(tags)}]" if tags else ""
            lhdr = f" UTC     dB   DT   Hz  Band Activity{ftag}"
            rhdr = f" Active QSO & RX ({self.qso['dx_call'] or 'All RX/TX'})"
        stdscr.addnstr(y_hdr, 0, lhdr.ljust(left_w), left_w, curses.A_REVERSE)
        if split:
            stdscr.addstr(y_hdr, left_w, "│", curses.A_REVERSE)
            stdscr.addnstr(y_hdr, right_x, rhdr.ljust(right_w), right_w, curses.A_REVERSE)

        panel_h = 3 if mode in ("FT8", "FT4") else 2
        footer_y = h - panel_h - 2
        list_y = y_hdr + 1
        list_h = max(1, footer_y - list_y)

        # --- LEFT PANE: Band Activity (with period separators & B4 tags) ---
        rows = self.visible_decodes()
        n = len(rows)
        sel = (n - 1) if (self.selected < 0 or self.selected >= n) else self.selected

        # Build display entries with period dividers
        disp = []  # list of (row_idx_or_None, text_or_dict)
        prev_utc = ""
        for idx, d in enumerate(rows):
            if prev_utc and d["utc"] != prev_utc:
                disp.append((None, d["utc"]))
            prev_utc = d["utc"]
            disp.append((idx, d))

        sel_disp = len(disp) - 1
        for di, (ri, _) in enumerate(disp):
            if ri == sel:
                sel_disp = di
                break

        nd = len(disp)
        if self.follow_tail and nd > list_h:
            dstart = nd - list_h
        else:
            dstart = max(0, sel_disp - list_h + 1) if nd > list_h else 0

        for i in range(list_h):
            di = dstart + i
            y = list_y + i
            if split:
                try:
                    stdscr.addstr(y, left_w, "│", curses.A_DIM)
                except curses.error:
                    pass
            if di >= nd:
                continue
            ri, item = disp[di]
            if ri is None:
                sep = f" ─── {item} UTC " + "─" * max(0, left_w - 16)
                stdscr.addnstr(y, 0, sep, left_w, curses.A_DIM)
                continue
            d = item
            is_sel = (ri == sel) and (self.selected >= 0)
            if mode == "WSPR":
                f_mhz = d.get("rf_freq_mhz") or ((d["dial_freq_hz"] + d["freq_hz"]) / 1e6)
                line = f" {d['utc']:4s} {d['snr']:+3d} {d['dt']:+4.1f} {f_mhz:9.6f} {d.get('drift',0):+3d} {d.get('callsign',''):<11s} {d.get('grid',''):<5s} {d.get('power_dbm',0):2d}"
                attr = C_INFO
            else:
                sender = extract_sender(d["message"])
                b4 = self.is_worked(sender, d["dial_freq_hz"])
                b4_tag = " [B4]" if b4 else ""
                line = f" {d['utc']:6s} {d['snr']:+3d} {d['dt']:+4.1f} {d['freq_hz']:4d}  {d['message']}{b4_tag}"
                if is_directed_to_me(d["message"], self.my_call):
                    attr = C_TOME
                elif d["is_cq"]:
                    attr = curses.A_DIM if b4 else C_CQ
                elif abs(d["freq_hz"] - self.status["rx"]) <= 30:
                    attr = C_INFO
                else:
                    attr = curses.A_DIM if b4 else curses.A_NORMAL
            if is_sel:
                attr |= curses.A_REVERSE
            stdscr.addnstr(y, 0, line.ljust(left_w), left_w, attr)

        # --- RIGHT PANE: QSO / RX Transcript (FT8/FT4) or WSPR Summary ---
        if split and right_w > 12:
            if mode == "WSPR":
                srows = self.wspr_summary_rows()
                for i in range(min(list_h, len(srows))):
                    s = srows[i]
                    line = f" {s['call']:<11s} {s['grid']:<6s} {s['best']:+3d}dB {s['pwr']:2d}dBm x{s['n']:<2d} {s['last']}"
                    stdscr.addnstr(list_y + i, right_x, line.ljust(right_w), right_w, C_INFO)
            else:
                qrows = self.qso_transcript_rows()
                qstart = max(0, len(qrows) - list_h)
                for i in range(list_h):
                    qi = qstart + i
                    if qi >= len(qrows):
                        break
                    d = qrows[qi]
                    if d.get("is_tx"):
                        line = f" {d['utc']:6s}  TX {d['freq_hz']:4d} {d['message']}"
                        attr = C_TX
                    else:
                        line = f" {d['utc']:6s} {d['snr']:+3d} {d['freq_hz']:4d} {d['message']}"
                        attr = C_TOME if is_directed_to_me(d["message"], self.my_call) else C_INFO
                    stdscr.addnstr(list_y + i, right_x, line.ljust(right_w), right_w, attr)

        # Separator + Mode Panel
        stdscr.hline(footer_y, 0, curses.ACS_HLINE, w - 1)
        py = footer_y + 1
        if mode in ("FT8", "FT4"):
            q = self.qso
            arm = f"TX:ARMED({q['tx_cycles']}/6)" if q["tx_enabled"] else "TX:OFF"
            slot = "EVEN" if q["tx_even"] else "ODD"
            opts = f"Slot:{slot} Auto:{'ON' if q['auto_seq'] else 'OFF'} HoldTX:{'ON' if q['hold_tx'] else 'OFF'}"
            p1 = (
                f" {mode} QSO [{q['state']}] {arm} | DX:{q['dx_call'] or '--'} ({q['dx_grid'] or '----'}) "
                f"S:{q['rpt_sent']} R:{q['rpt_rcvd'] or '--'} | QSOs:{len(self.worked)} | {opts}"
            )
            stdscr.addnstr(py, 0, p1.ljust(w), w - 1, C_TOME if q["tx_enabled"] else C_OK)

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
            stdscr.addnstr(py, 0, f" {mode} RX Monitor ('m' mode, 'b' band, 'd' depth)".ljust(w), w - 1, C_INFO)

        # Status log line
        stdscr.addnstr(h - 2, 0, f" {self.last_log}".ljust(w), w - 1, C_ERR if self.last_err else curses.A_DIM)

        # Hotkey help line
        if mode == "WSPR":
            keys = " [e]TX [n]Next [h]Halt [F]ClearHz [[]/[]]Hz [p]Pwr [%]TX% [b]Band [m]Mode [v]Spec [q]Quit"
        else:
            keys = " [Tab]NextCQ [Enter]Call [c]CQ [e]TX [h]Halt [F]ClearHz [[]/[]]Hz [1-6]Tx [s]Slot [o]Hold [/]Filt [b]Band [m]Mode [q]Quit"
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
            if now - last_draw >= 0.15:
                self.draw(stdscr)
                last_draw = now
            time.sleep(0.025)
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

# forkedjtx

**forkedjtx** is a minimal, suckless-inspired, Linux-only GPLv3 headless fork of [WSJT-X](https://sourceforge.net/projects/wsjt/) (originally by Joe Taylor K1JT, Steve Franke K9AN, Bill Somerville G4WJS, and contributors). It decouples the weak-signal digital mode radio/DSP engine into a lightweight POSIX daemon (**`forkedjtxd`**) controlled over a plain-text, line-oriented UNIX domain socket (`socat` / `nc -U` / CLI), with an optional zero-dependency Python WebSocket bridge + HTML5 Canvas Web UI.

## Origin: The Debian Trixie `i386` + `libhamlib4t64` Bug

This fork started while debugging a QRP Labs QDX transceiver on a 32-bit `i386` Debian Trixie / antiX laptop (Intel Atom N270, 1 GiB RAM):

- Upstream Hamlib 4.6+ enables 64-bit `time_t` (`-D_TIME_BITS=64`) on 32-bit glibc Linux, so Debian Trixie's `libhamlib4t64:i386` (both `4.6.2` and `4.7.2`) lays out `struct rig_state` with 64-bit `timeval`/`timespec` fields — placing `rig->state.pttport.type.ptt` at offset **`0x5a54`**.
- Meanwhile, Debian `i386` stayed on 32-bit `time_t` for userspace (`libQt5Core`, `wsjtx`, `wsjtx-improved`).
- Because `Transceiver/HamlibTransceiver.cpp` directly dereferences `rig_->state.pttport.type.ptt`, Debian Trixie `i386` `wsjtx` binaries read offset **`0x586c`** (`0x1e8` / 488 bytes too early), which is always `0` (`RIG_PTT_NONE`), so **Test PTT** silently skips calling `rig_set_ptt()`.

### From ABI Workaround to Zero-Qt, Zero-Hamlib, Zero-CMake

Initially fixed by isolating `RIG->state` access in a `_TIME_BITS=64` C compatibility shim (`41c867d`), `forkedjtx` subsequently dropped Qt5, Boost.Log, `libhamlib`, `cmake`, and embedded JSON parsing altogether — leaving a **pure POSIX C11** daemon (`gcc` + `gfortran` only — zero `g++`, zero `libstdc++`) built with plain `make` and `config.mk`.

## Architecture

- **100% Pure POSIX C11 + Fortran:** Zero C++ (`g++`/`libstdc++`), zero Qt, zero Hamlib, zero Boost (even header-only `<boost/crc.hpp>` replaced with `lib/crc.c`), zero CMake, zero JSON.
- **Runtime links (`forkedjtxd`, `149 KB`):** literally **only** `libasound.so.2`, `libfftw3f.so.3`, `libm.so.6`, and `libc.so.6` (`forkedjtx-rig-probe` is `61 KB` and links only `libasound.so.2`, `libm.so.6`, `libc.so.6`).
- **Build dependencies:** `make`, `gcc` (C11), `gfortran` (for `jt9`/`wsprd`), `libasound2-dev`, `libfftw3-dev`.
- **Compile-time defaults:** `config.def.h` (copied to `config.h` on build), overridable at runtime via `~/.config/forkedjtx/forkedjtx.conf` (or `-c <file>`) and CLI flags.
- **Native POSIX `RigController`:** Built-in `termios` Kenwood/TS-480 serial CAT (QRP Labs QDX/QMX/QCX, Kenwood, Elecraft, uSDX), native `rigctld` TCP client (`host:4532`) for any other rig, direct `ioctl(TIOCMSET)` DTR/RTS PTT, and None/VOX mode.
- **Native DSP, Decoders & FT8 TX Sequencer:** Direct ALSA capture/playback, `fftw3f` 512-bin waterfall, POSIX `shm_open`/`mmap`/`flock` shared memory to `jt9` (FT8/FT4), `wsprd` (WSPR-2), pure-C11 48 kHz FT8 & FT4 GFSK modulators (`ft8_tx.c`) + `ft8encode [--ft4]`, 15 s / 7.5 s UTC slot scheduler, Tx1-Tx6 auto-sequencing state machine (`ft8_qso.c`, with compound callsign `<...>` support), and ADIF logging (`~/.local/share/forkedjtx/forkedjtx_log.adi`), plus a pure-C11 streaming WSPR-2 beacon transmitter (`wspr_tx.c`: Type 1/2/3 encoding with automatic compound-callsign prefix normalization, 2-minute UTC `:01 s` scheduling, configurable power dBm, TX %, and TX Next).
- **Plain-text UNIX socket (`/tmp/forkedjtxd.sock`, `0600`):** Line-oriented commands & tab-separated events controllable directly with `socat`, `nc -U`, or `tools/forkedjtx_ctl.py`.
- **Optional Web UI (`web/ws_bridge.py` + `web/index.html`):** Zero-dependency Python 3 stdlib `asyncio` HTTP + RFC 6455 WebSocket bridge translating plain-text UNIX lines to the offline HTML5 Canvas waterfall + FT8/FT4/WSPR console + FT8 Call/Answer QSO panel (double-click any decode to answer on the opposite UTC slot, Call CQ, Enable TX, Hold TX Hz, clickable Tx1-Tx6 messages) (`7373`).

## Building

```bash
# Build all 4 binaries into build/ (forkedjtxd, jt9, wsprd, ft8encode)
make -j1

# Fast engine-only rebuild (no gfortran needed):
make -j1 engine

# Optional system install (default PREFIX=/usr/local in config.mk):
sudo make install
```

## Running

```bash
# 1. Start the headless daemon (owner-only UNIX socket — no open TCP ports)
./build/forkedjtxd --socket /tmp/forkedjtxd.sock

# 2a. Control directly via socat / nc -U (zero Python):
echo "status" | socat - UNIX-CONNECT:/tmp/forkedjtxd.sock
echo "freq 14074000" | socat - UNIX-CONNECT:/tmp/forkedjtxd.sock
echo "mode WSPR" | socat - UNIX-CONNECT:/tmp/forkedjtxd.sock
printf "watch\n" | socat - UNIX-CONNECT:/tmp/forkedjtxd.sock

# 2b. Local text-based UI (TUI) directly over the UNIX socket (no web bridge/browser):
python3 tools/forkedjtx_tui.py --socket /tmp/forkedjtxd.sock

# 2c. Or via the minimal CLI wrapper:
python3 tools/forkedjtx_ctl.py status
python3 tools/forkedjtx_ctl.py freq 14074000
python3 tools/forkedjtx_ctl.py watch

# 2d. Optional: start the Python Web UI + WebSocket bridge when you want a browser UI:
python3 web/ws_bridge.py --bind 127.0.0.1 --port 7373 --socket /tmp/forkedjtxd.sock
# Then tunnel from your desktop and open http://127.0.0.1:7373/
ssh -L 7373:127.0.0.1:7373 <user>@<host>
```

## Plain-Text UNIX Protocol

- **Commands (newline-terminated):** `ping`, `status`, `config`, `set <key> <value>`, `save`, `decodes [limit]`, `start`, `stop`, `mode <FT8|FT4|WSPR>`, `depth <1..3>`, `rxfreq <rx_hz> [tx_hz]`, `freq <hz>`, `ptt <0|1>`, `tune <0|1> [audio_hz]`, `qso <status|cq|call|enable|slot|autoseq|hold|tx|msg|clear>`, `wspr <status|enable|next|pct|power|freq>`, `halt`, `spectrum <0|1>`, `events <0|1>`, `watch`, `help`, `quit`.
- **Responses:** `ok ...` or `err <message>` (plus multi-line `decode\t...` ending with `end` for `decodes`).
- **Async events (when `events on` / `watch`):** tab-separated `event\trig\t...`, `event\trx_level\t<db>`, `event\tdecode\t...`, `event\tdecode_finished\t<n>`, `event\tmode\t...`, `event\ttx\t<0|1>`, `event\tqso\t...`, `event\tqso_logged\t...`, `event\twspr_tx\t...`, `event\tstatus\t...`, `event\terror\t...`, and `event\tspectrum\t<df>\t<min>\t<max>\t<b64>` (when `spectrum on`).

## License & Attribution

Licensed under **GNU GPL v3** (see [`COPYING`](COPYING)). Derived from WSJT-X (`wsjtx-2.7.0`, commit `b4f9a43`); all original copyrights and credits belong to the WSJT-X development team.

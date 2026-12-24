# forkedjtx

**forkedjtx** is a GPLv3 fork of [WSJT-X](https://sourceforge.net/projects/wsjt/) (originally by Joe Taylor K1JT, Steve Franke K9AN, Bill Somerville G4WJS, and contributors) aimed at decoupling the weak-signal digital mode radio/DSP engine into a lightweight headless daemon (**`forkedjtxd`**) driven by thin frontends (Web UI, TUI, or FLTK).

## Origin: The Debian Trixie `i386` + `libhamlib4t64` Bug

This fork started while debugging a QRP Labs QDX transceiver on a 32-bit `i386` Debian Trixie / antiX laptop (Intel Atom N270, 1 GiB RAM):

- Upstream Hamlib 4.6+ enables 64-bit `time_t` (`-D_TIME_BITS=64`) on 32-bit glibc Linux, so Debian Trixie's `libhamlib4t64:i386` (both `4.6.2` and `4.7.2`) lays out `struct rig_state` with 64-bit `timeval`/`timespec` fields — placing `rig->state.pttport.type.ptt` at offset **`0x5a54`**.
- Meanwhile, Debian `i386` intentionally stayed on 32-bit `time_t` for userspace (`libQt5Core`, `libboost_log`, `wsjtx`, `wsjtx-improved`).
- Because `Transceiver/HamlibTransceiver.cpp` directly dereferences `rig_->state.pttport.type.ptt` (along with `state.tx_vfo` and `state.vfo_list`), every Debian Trixie `i386` `wsjtx` and `wsjtx-improved` binary (`2.7.0`, `2.8.0`, `3.0.2`, `3.1.0`) reads offset **`0x586c`** (`0x1e8` / 488 bytes too early), which is always `0` (`RIG_PTT_NONE`).
- As a result, `HamlibTransceiver::do_ptt()` silently skips calling `rig_set_ptt()` — turning WSJT-X's **Test PTT** button red without ever sending `TX;` over CAT to the radio.

### The Fix (`Transceiver/hamlib_state_compat.c`)

Compiling all of WSJT-X with `-D_TIME_BITS=64` would break ABI compatibility with Debian `i386`'s 32-bit-`time_t` Qt5 and Boost libraries. Instead, we isolated all direct `RIG->state` reads/writes into a small pure-C translation unit (`Transceiver/hamlib_state_compat.c`) that includes only `<hamlib/rig.h>` with `_FILE_OFFSET_BITS=64` and `_TIME_BITS=64` on `i386` Linux, matching `libhamlib4t64`'s `0x5a54` offset byte-for-byte while keeping Qt5/Boost C++ code untouched.

What began as a targeted `i386` fix naturally led to decoupling the engine from the heavy Qt5 GUI so low-power hardware (like an Atom N270) can run `forkedjtxd` headless with zero X11/VNC overhead.

## Decoupling Roadmap

See [`DECOUPLING_PLAN.md`](DECOUPLING_PLAN.md) for the full 4-phase plan:
- **Phase 1 (done):** Headless `Engine/EngineConfig` + `Engine/RigController` + standalone `forkedjtx-rig-probe` (`QtCore` / `QtMultimedia` / `QtNetwork` / `QtSerialPort` — zero `QtWidgets`).
- **Phase 2 (done):** Headless `Engine/ForkedJTXEngine` + `Engine/ToneGenerator` + pure-C `fil4_` (`Engine/fil4_compat.c`) + live FT8/FT4 CLI receiver `forkedjtx-rx` (plain text and `--json` NDJSON events, verified live off-the-air on a QRP Labs QDX with `env -u DISPLAY`).
- **Phase 3 (done):** Headless WebSocket daemon `forkedjtxd` (`Engine/DaemonServer.{hpp,cpp}`, `Engine/forkedjtxd.cpp`) exposing JSON-RPC 2.0 control/events and binary `"FJXS"` FFTW3f waterfall frames (512 bins, 0–3000 Hz, ~1.8 KB/s) plus zero-dependency client probe `tools/forkedjtx_ws_probe.py`.
- **Phase 4 (done — Web UI):** Single-port HTTP + WebSocket serving in `forkedjtxd` (`--web-dir`, auto-detected `web/`) + zero-dependency HTML5 Canvas waterfall, live spectrum scope, FT8/FT4/WSPR monitoring (`wsprd` 2-minute decoder + mode-aware QDX band presets, `1400–1600 Hz` WSPR waterfall passband overlay, WSPR Spots + Heard Stations summary tables, RX level meter, and Tune/HALT controls in `web/index.html`).

## Building (Linux-Only, Zero Qt5Widgets, Zero Boost.Log)

```bash
mkdir -p build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j1

# Or engine/daemon only (skip Fortran jt9/wsprd rebuild):
# cmake .. -DCMAKE_BUILD_TYPE=Release -DFORKEDJTX_BUILD_DECODERS=OFF

# List ALSA devices & test CAT PTT (zero X11)
env -u DISPLAY ./forkedjtx-rig-probe --list-audio
env -u DISPLAY ./forkedjtx-rig-probe --ptt-test 3

# Live headless FT8/FT4/WSPR CLI receiver
env -u DISPLAY ./forkedjtx-rx --mode FT8 --freq 14074000 --duration 45
env -u DISPLAY ./forkedjtx-rx --mode FT8 --json

# Headless daemon serving HTTP Web UI + WebSocket JSON-RPC + binary FJXS waterfall on one port
env -u DISPLAY ./forkedjtxd --bind 127.0.0.1 --port 7373
# Then tunnel from your desktop and open http://127.0.0.1:7373/
ssh -L 7373:127.0.0.1:7373 <user>@<host>
# Or probe from CLI:
python3 ../tools/forkedjtx_ws_probe.py --host 127.0.0.1 --port 7373
```

## WebSocket Wire Protocol (`forkedjtxd`)

- **JSON-RPC 2.0 requests (text frames):** `ping`, `get_state`, `get_config`, `set_config`, `get_decodes`, `engine.start`, `engine.stop`, `engine.set_mode`, `engine.set_depth`, `engine.set_rx_tx_freq`, `rig.set_freq`, `rig.set_ptt`, `tx.tune`, `tx.halt`, `spectrum.subscribe`.
- **JSON-RPC 2.0 push notifications (text frames):** `event.rig_state`, `event.mode_changed`, `event.rx_level`, `event.decode`, `event.decode_finished`, `event.tx_state`, `event.status`, `event.error`.
- **Binary waterfall frames:** 16-byte little-endian header (`"FJXS"`, `uint16 version=1`, `uint16 bin_count=512`, `float32 df_hz=5.859375`, `int16 min_db_x10=0`, `int16 max_db_x10=1000`) followed by `uint8[bin_count]` quantized dB bins.

## License & Attribution

Licensed under **GNU GPL v3** (see [`COPYING`](COPYING)). Derived from WSJT-X (`wsjtx-2.7.0`, commit `b4f9a43`); all original copyrights and credits belong to the WSJT-X development team.

# forkedjtx

**forkedjtx** is a Linux-only, GPLv3 headless fork of [WSJT-X](https://sourceforge.net/projects/wsjt/) (originally by Joe Taylor K1JT, Steve Franke K9AN, Bill Somerville G4WJS, and contributors) that decouples the weak-signal digital mode radio/DSP engine into a lightweight local daemon (**`forkedjtxd`**) speaking JSON-RPC 2.0 + binary FFT waterfall frames over a UNIX domain socket, paired with thin frontends (Python WebSocket bridge + HTML5 Canvas Web UI, local CLI, or future TUI/FLTK).

## Origin: The Debian Trixie `i386` + `libhamlib4t64` Bug

This fork started while debugging a QRP Labs QDX transceiver on a 32-bit `i386` Debian Trixie / antiX laptop (Intel Atom N270, 1 GiB RAM):

- Upstream Hamlib 4.6+ enables 64-bit `time_t` (`-D_TIME_BITS=64`) on 32-bit glibc Linux, so Debian Trixie's `libhamlib4t64:i386` (both `4.6.2` and `4.7.2`) lays out `struct rig_state` with 64-bit `timeval`/`timespec` fields — placing `rig->state.pttport.type.ptt` at offset **`0x5a54`**.
- Meanwhile, Debian `i386` stayed on 32-bit `time_t` for userspace (`libQt5Core`, `wsjtx`, `wsjtx-improved`).
- Because `Transceiver/HamlibTransceiver.cpp` directly dereferences `rig_->state.pttport.type.ptt`, Debian Trixie `i386` `wsjtx` binaries read offset **`0x586c`** (`0x1e8` / 488 bytes too early), which is always `0` (`RIG_PTT_NONE`), so **Test PTT** silently skips calling `rig_set_ptt()`.

### From ABI Workaround to Zero-Qt, Zero-Hamlib

Initially fixed by isolating `RIG->state` access in a `_TIME_BITS=64` C compatibility shim (`41c867d`), `forkedjtx` subsequently dropped Qt5, Boost.Log, and `libhamlib` altogether — replacing them with a pure C++17 + POSIX daemon (`termios` Kenwood/QDX serial CAT, `rigctld` TCP client, and `ioctl` DTR/RTS PTT) that eliminates both the ABI mismatch and all transitive GUI/radio/IPC framework dependencies.

## Architecture

- **100% Zero-Qt, Zero-Hamlib, Zero-Boost, Linux-only C++17 + POSIX build:** `forkedjtxd` links **only** `libasound` (ALSA) and `libfftw3f` (FFTW3) plus standard C/C++ runtime libraries. Build dependencies: `cmake`, `g++`, `gfortran`, `pkg-config`, `libasound2-dev`, `libfftw3-dev`.
- **`forkedjtxd` (`460 KB`):** Pure C++17 + POSIX headless daemon owning `EngineConfig` (reads `~/.config/WSJT-X.ini` or plain INI), native POSIX `RigController` (Kenwood/TS-480/QDX/QMX/Elecraft serial CAT, `rigctld` TCP client at `host:4532` for any other rig, and `ioctl` DTR/RTS PTT), direct ALSA (`libasound`) capture/playback, `fftw3f` 512-bin waterfall spectrum, POSIX `shm_open`/`mmap`/`flock` shared memory to `jt9` (FT8/FT4), and `wsprd` (WSPR-2), served over an owner-only POSIX `AF_UNIX` socket (`/tmp/forkedjtxd.sock`, `poll()` + `eventfd`, 5-byte `[uint32_le len][uint8 type]` framing: `0x01` = JSON-RPC 2.0, `0x02` = binary `"FJXS"` waterfall frame).
- **`tools/forkedjtx_ctl.py`:** Direct local UNIX-socket CLI (`status`, `config`, `freq`, `mode`, `depth`, `decodes`, `watch`, `halt`) — zero HTTP/WebSocket needed.
- **`web/ws_bridge.py` + `web/index.html`:** Zero-dependency Python 3 stdlib `asyncio` HTTP + RFC 6455 WebSocket bridge serving the HTML5 Canvas waterfall + FT8/FT4/WSPR monitoring console on a single port (`7373`).

## Building

```bash
mkdir -p build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j1

# Fast engine/daemon-only rebuild (skip Fortran jt9/wsprd):
# cmake .. -DCMAKE_BUILD_TYPE=Release -DFORKEDJTX_BUILD_DECODERS=OFF
```

This builds all 5 binaries side-by-side in `build/`:
`forkedjtxd`, `forkedjtx-rx`, `forkedjtx-rig-probe`, `jt9`, and `wsprd`.

## Running

```bash
# 1. Start the headless daemon (listens on local UNIX socket only — no open TCP ports)
env -u DISPLAY ./build/forkedjtxd --socket /tmp/forkedjtxd.sock

# 2a. Control locally via UNIX socket CLI (zero WebSocket/HTTP):
python3 tools/forkedjtx_ctl.py status
python3 tools/forkedjtx_ctl.py freq 14074000
python3 tools/forkedjtx_ctl.py mode WSPR
python3 tools/forkedjtx_ctl.py watch

# 2b. Optional: start the Python Web UI + WebSocket bridge when you want a browser UI:
python3 web/ws_bridge.py --bind 127.0.0.1 --port 7373 --socket /tmp/forkedjtxd.sock
# Then tunnel from your desktop and open http://127.0.0.1:7373/
ssh -L 7373:127.0.0.1:7373 <user>@<host>
```

## IPC Wire Protocol

- **UNIX socket framing:** `[uint32_le payload_len][uint8 frame_type][payload]` (`0x01` = UTF-8 JSON-RPC 2.0, `0x02` = binary `"FJXS"` waterfall frame).
- **JSON-RPC 2.0 methods:** `ping`, `get_state`, `get_config`, `set_config`, `get_decodes`, `engine.start`, `engine.stop`, `engine.set_mode` (`FT8`|`FT4`|`WSPR`), `engine.set_depth` (`1`–`3`), `engine.set_rx_tx_freq`, `rig.set_freq`, `rig.set_ptt`, `tx.tune`, `tx.halt`, `spectrum.subscribe`.
- **JSON-RPC 2.0 notifications:** `event.rig_state`, `event.mode_changed`, `event.rx_level`, `event.decode`, `event.decode_finished`, `event.tx_state`, `event.status`, `event.error`.
- **Binary `"FJXS"` waterfall payload:** 16-byte little-endian header (`"FJXS"`, `uint16 version=1`, `uint16 bin_count=512`, `float32 df_hz=5.859375`, `int16 min_db_x10=0`, `int16 max_db_x10=1000`) + `uint8[512]` quantized dB bins.

## License & Attribution

Licensed under **GNU GPL v3** (see [`COPYING`](COPYING)). Derived from WSJT-X (`wsjtx-2.7.0`, commit `b4f9a43`); all original copyrights and credits belong to the WSJT-X development team.

# forkedjt

**forkedjt** is a GPLv3 fork of [WSJT-X](https://sourceforge.net/projects/wsjt/) (originally by Joe Taylor K1JT, Steve Franke K9AN, Bill Somerville G4WJS, and contributors) aimed at decoupling the weak-signal digital mode radio/DSP engine into a lightweight headless daemon (**`forkedjtd`**) driven by thin frontends (Web UI, TUI, or FLTK).

## Origin: The Debian Trixie `i386` + `libhamlib4t64` Bug

This fork started while debugging a QRP Labs QDX transceiver on a 32-bit `i386` Debian Trixie / antiX laptop (Intel Atom N270, 1 GiB RAM):

- Upstream Hamlib 4.6+ enables 64-bit `time_t` (`-D_TIME_BITS=64`) on 32-bit glibc Linux, so Debian Trixie's `libhamlib4t64:i386` (both `4.6.2` and `4.7.2`) lays out `struct rig_state` with 64-bit `timeval`/`timespec` fields — placing `rig->state.pttport.type.ptt` at offset **`0x5a54`**.
- Meanwhile, Debian `i386` intentionally stayed on 32-bit `time_t` for userspace (`libQt5Core`, `libboost_log`, `wsjtx`, `wsjtx-improved`).
- Because `Transceiver/HamlibTransceiver.cpp` directly dereferences `rig_->state.pttport.type.ptt` (along with `state.tx_vfo` and `state.vfo_list`), every Debian Trixie `i386` `wsjtx` and `wsjtx-improved` binary (`2.7.0`, `2.8.0`, `3.0.2`, `3.1.0`) reads offset **`0x586c`** (`0x1e8` / 488 bytes too early), which is always `0` (`RIG_PTT_NONE`).
- As a result, `HamlibTransceiver::do_ptt()` silently skips calling `rig_set_ptt()` — turning WSJT-X's **Test PTT** button red without ever sending `TX;` over CAT to the radio.

### The Fix (`Transceiver/hamlib_state_compat.c`)

Compiling all of WSJT-X with `-D_TIME_BITS=64` would break ABI compatibility with Debian `i386`'s 32-bit-`time_t` Qt5 and Boost libraries. Instead, we isolated all direct `RIG->state` reads/writes into a small pure-C translation unit (`Transceiver/hamlib_state_compat.c`) that includes only `<hamlib/rig.h>` with `_FILE_OFFSET_BITS=64` and `_TIME_BITS=64` on `i386` Linux, matching `libhamlib4t64`'s `0x5a54` offset byte-for-byte while keeping Qt5/Boost C++ code untouched.

What began as a targeted `i386` fix naturally led to decoupling the engine from the heavy Qt5 GUI so low-power hardware (like an Atom N270) can run `forkedjtd` headless with zero X11/VNC overhead.

## Decoupling Roadmap

See [`DECOUPLING_PLAN.md`](DECOUPLING_PLAN.md) for the full 4-phase plan:
- **Phase 1 (done):** Headless `Engine/EngineConfig` + `Engine/RigController` + standalone `forkedjt-rig-probe` (`QtCore` / `QtMultimedia` / `QtNetwork` / `QtSerialPort` — zero `QtWidgets`).
- **Phase 2 (done):** Headless `Engine/ForkedJTEngine` + `Engine/ToneGenerator` + pure-C `fil4_` (`Engine/fil4_compat.c`) + live FT8/FT4 CLI receiver `forkedjt-rx` (plain text and `--json` NDJSON events, verified live off-the-air on a QRP Labs QDX with `env -u DISPLAY`).
- **Phase 3:** Headless daemon `forkedjtd` exposing JSON-RPC + binary FFT waterfall frames over WebSocket.
- **Phase 4:** Thin frontends (Web UI, TUI, FLTK).

## Building the Headless Engine & CLI Tools

```bash
mkdir -p build-engine && cd build-engine
cmake ../Engine -DCMAKE_BUILD_TYPE=Release
make -j1

# Phase 1: list ALSA devices & test CAT PTT (zero QtWidgets / X11)
env -u DISPLAY ./forkedjt-rig-probe --list-audio
env -u DISPLAY ./forkedjt-rig-probe --ptt-test 3

# Phase 2: live headless FT8/FT4 receiver & decoder (requires jt9 binary)
env -u DISPLAY ./forkedjt-rx --mode FT8 --freq 14074000 --duration 45
env -u DISPLAY ./forkedjt-rx --mode FT8 --json
```

## License & Attribution

Licensed under **GNU GPL v3** (see [`COPYING`](COPYING)). Derived from WSJT-X (`wsjtx-2.7.0`, commit `b4f9a43`); all original copyrights and credits belong to the WSJT-X development team.

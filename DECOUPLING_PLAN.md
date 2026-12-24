# forkedjtx Headless Daemon + Thin Frontends Decoupling Plan

## Goal
Split WSJT-X into:
1. **`forkedjtxd`** — a headless `QCoreApplication` daemon (zero `QtWidgets` / `QtGui` / X11 / VNC overhead) owning audio, DSP (`jt9`/`wsprd`), CAT/PTT rig control, slot timing, QSO AutoSeq, and logging/spotting.
2. **Thin frontends** — Web UI (HTML5 Canvas waterfall + decode list over WebSocket), TUI, FLTK, or a slim Qt client talking to `forkedjtxd` via a simple JSON-RPC + binary spectrum protocol.

---

## Phase 1 (Drafted in `Engine/`) — Headless Config + Rig Control
Extracted out of `Configuration.hpp` / `Configuration.cpp` (3,921 lines):

- **`Engine/EngineConfig.{hpp,cpp}`**
  - Pure `QtCore` + `QtMultimedia` settings store reading/writing existing `~/.config/WSJT-X.ini` `[Configuration]` keys.
  - Resolves `QAudioDeviceInfo` by name directly (no `QComboBox*` dependency).
  - Exposes `to_json()` / `apply_json()` for remote configuration from thin frontends.
- **`Engine/RigController.{hpp,cpp}`**
  - Extracted directly from `Configuration::impl::{open_rig,close_rig,transceiver_*,handle_transceiver_*}`.
  - Owns `QThread`, `TransceiverFactory`, and `Transceiver*` with zero `QWidget`/`MessageBox` calls.
  - Exposes clean slots (`open`, `close`, `set_frequency`, `set_tx_frequency`, `set_mode`, `set_ptt`) and signals (`rig_update`, `rig_failure`, `rig_online_changed`, `rig_resolution_changed`).

### Next step to wire Phase 1 into existing `Configuration` (optional bridge)
- Have `Configuration::impl` hold `EngineConfig` + `RigController`, forwarding `Test CAT` / `Test PTT` button styling to `RigController` signals so the legacy Qt GUI stays 100% functional during migration.

---

## Phase 2 (Done) — Extract `ForkedJTXEngine` from `widgets/mainwindow.cpp`
Move non-UI subsystems out of `MainWindow` (11,714 lines) into `Engine/ForkedJTXEngine.{hpp,cpp}`:
1. **Audio & DSP pipeline**: `SoundInput` -> `Detector` -> `QSharedMemory` (`dec_data_t` in `commons.h`), `Modulator` -> `SoundOutput`.
2. **Decoder orchestration**: `jt9` and `wsprd` `QProcess` lifecycle + stdout parsing (`DecodedText`).
3. **Real-time slot scheduler**: 100 ms UTC clock tick, RX/TX period boundaries, `ptt1Timer` / `ptt0Timer`, `Tune` tone.
4. **QSO state machine**: AutoSeq, standard message generation (`genStdMsgs`), `LogBook`, `PSKReporter`, `WSPRNet`.
5. **Spectrum stream**: Emit raw FFT bins (`spectrum_frame(QVector<float>, float df)`) instead of calling `m_wideGraph->dataSink2(...)`.

---

## Phase 3 (Done) — Headless Daemon (`forkedjtxd`) & Wire Protocol
- Remove the single `QtGui` include (`#include <QColor>` in `Network/MessageClient.cpp:14`) by storing RGB as `uint32_t`.
- Run `ForkedJTXEngine` inside a `QCoreApplication` binary (`forkedjtxd`) linking only `Qt5::Core`, `Qt5::Multimedia`, `Qt5::Network`, `Qt5::SerialPort`, local UNIX socket (`QLocalServer`) + optional Python `web/ws_bridge.py`, `Hamlib`.
- Expose a local/LAN **WebSocket** endpoint (e.g., `ws://127.0.0.1:7373`):
  - **Text frames (JSON-RPC 2.0)**:
    - Client -> Daemon: `get_state`, `get_config`, `set_config`, `rig.open`, `rig.set_freq`, `rig.set_ptt`, `tx.enable`, `tx.halt`, `tx.tune`, `tx.set_msg`, `qso.reply`
    - Daemon -> Client: `event.rig_state`, `event.decode`, `event.tx_state`, `event.rx_level`, `event.qso_state`, `event.error`
  - **Binary frames**: compact header + `uint8_t[]` FFT waterfall bins (~2–4 KB/frame at 2–5 Hz — tiny bandwidth).

---

## Phase 4 (Web UI Done) — Thin Frontends
- **Web UI** (static HTML/JS served from `forkedjtxd` or nginx): Canvas waterfall, Band Activity / Rx Freq tables, QSO controls — eliminates TigerVNC completely on the Atom N270!
- **TUI / CLI** (Python/curses or Go): ultra-light SSH control & monitoring.
- **FLTK client**: optional native low-RAM desktop frontend talking to the exact same WebSocket/JSON-RPC API.

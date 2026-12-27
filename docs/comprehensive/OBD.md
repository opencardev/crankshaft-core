# OBD

## 1. Purpose and Scope

- Read vehicle data from an OBD-II adapter and publish it to clients as `obd/*` topics: PID readings (mode 01) and stored or pending trouble codes (modes 03 and 07).
- Work with generic ELM327 adapters and the OpenDIAG adapter, through profiles (ADR-0007).
- Keep every path read-only by default. The allowlist is the only write-capable point, and it refuses everything outside the read set.

Out of scope for now:

- Writes, including clearing trouble codes (mode 04). Refused until a write capability and a driving-state check exist.
- State of charge (`obd/soc`), vehicle discovery (`obd/discovery/*`), WiFi transports, and the OP-COM J2534 transport.
- Decoding of manufacturer-specific PIDs or DIDs.

## 2. Ownership and Boundaries

- Owner: `ObdService` (`src/services/obd/`) runs the adapter session and owns the transport.
- Link protocol: `Elm327Link` and `Elm327Framer` (`src/hal/obd/`). The link is the only path that writes to an adapter.
- Upstream: `Transport` implementations (`src/hal/transport/`), and BlueZ over system DBus for BLE. The BLE device lookup is shared with the Bluetooth HAL through `src/hal/wireless/BlueZDBusTypes.h`.
- Downstream: `WebSocketServer` relays `obd/*` EventBus topics to clients, and answers `obd/dtc/request` refusals directly.

## 3. Architecture Summary

Core is a transport client. It does not reimplement the adapter's protocol: the adapter's own ELM327 layer does the OBD work, and core sends allowlisted AT and OBD commands, then decodes the hex replies. Adapter differences live in profiles (`ObdProfile`), not in code. The service runs on a worker thread. Requests from clients (DTC reads) are queued and served by that thread between PID rounds. After startup, only the worker thread uses the transport.

## 4. Component Map

| Component | File(s) | Responsibility |
| --- | --- | --- |
| Service and worker | `src/services/obd/ObdService.{h,cpp}` | Start, poll loop, DTC queue, reconnect, stale check, state topic |
| Profiles | `src/services/obd/ObdProfile.{h,cpp}` | Built-in and custom profile parsing, validation and selection |
| ELM327 link | `src/hal/obd/Elm327Link.{h,cpp}` | Allowlist, command normalisation, exchange with the `>` prompt |
| ELM327 framer | `src/hal/obd/Elm327Framer.{h,cpp}` | Splits replies into lines at `>`, CR and LF |
| Mode 01 reader | `src/hal/obd/ObdMode01.{h,cpp}` | PID requests and decoding (PIDs 0x0D and 0x42 in the first spike) |
| DTC decoder | `src/hal/obd/ObdDtc.{h,cpp}` | Modes 03 and 07 replies to P/C/B/U codes |
| USB serial | `src/hal/transport/UARTTransport.{h,cpp}` | termios serial port |
| BLE | `src/hal/transport/BleTransport.{h,cpp}` | BlueZ GATT: connect, subscribe, write, notify |
| WebSocket relay | `src/services/websocket/WebSocketServer.cpp` | Relays `obd/*` topics, handles `obd/dtc/request` |
| Startup | `src/CoreApplicationRunner.cpp` | Calls `startObdServiceFromConfig()` and wires the WebSocket server |

## 5. Runtime Sequence

1. Startup: `startObdServiceFromConfig()` reads `core.obd.*`. Any mismatch refuses the start with a reason code, and OBD stays off. Core keeps running.
2. The worker opens the transport and runs the adapter init (`ATZ`, echo and line-feed settings from the profile).
3. Steady state, each loop: serve queued DTC requests, run one PID round, check for stale readings, then wait `poll_interval_ms`. A DTC request wakes the wait early.
4. A link failure triggers reconnect: close, reopen, re-init, then back off. The backoff starts at 500 ms, doubles, and is capped at 8 s. Attempts are limited by `reconnect_max_attempts`, and each one logs its reason.
5. Shutdown: the worker stops. Queued DTC requests are answered with `obd_not_running`. The transport closes. A BLE close stops notifications and calls `Disconnect`.

## 6. Data and Control Flows

### 6.1 Inbound Inputs

- Config keys in section 7.
- Adapter reply bytes on the transport.
- Client topic `obd/dtc/request`, with payload `{"kind": "stored" | "pending"}`.

### 6.2 Processing

- Parse, then validate, then check the allowlist, then send. A command outside the allowlist is refused before any byte is written.
- Replies are decoded only after the framer finds the `>` prompt. Malformed values are dropped.
- Profile validation refuses a profile before it can be selected. The OpenDIAG control characteristic `6E400004-…` is refused for both write and notify.
- A PID is published only while its source is fresh. After `stale_after_ms` with no good reading, the state moves on and no value is presented as current.

### 6.3 Outbound Outputs

- `obd/state`: `{state, adapter, transport, reason, lastGoodMs}`. Published when state or reason changes.
- `obd/pid`: `{pid, name, value, unit, timestampMs}`.
- `obd/dtc/result`: `{kind, codes, count, reason, timestampMs}`. `codes` holds strings such as `P0133`. `reason` is empty on success.
- Logs tagged `[OBD]` and `[BLE]`.

## 7. Configuration

| Key | Default | Effect | Notes |
| --- | --- | --- | --- |
| `core.obd.enabled` | `false` | Starts the OBD service | Off means no OBD at all |
| `core.obd.adapter` | `none` | Link protocol: `elm327`, or `none` | Must match the profile family |
| `core.obd.profile` | `none` | Built-in (`generic-elm327`, `opendiag`) or custom profile id | A missing or invalid custom profile is never selected |
| `core.obd.custom_profiles_dir` | `""` | Directory of custom profile JSON files | Restart core after changing it |
| `core.obd.transport` | `none` | `usb` or `ble`; `none` disables OBD | `wifi` is refused with `transport_not_implemented` |
| `core.obd.device` | `""` | Serial path for `usb`; BLE address for `ble` | For BLE, use the address BlueZ shows after pairing |
| `core.obd.baud_rate` | `38400` | Serial speed for `usb` | Must be a speed the serial transport accepts |
| `core.obd.poll_interval_ms` | `1000` | Delay between PID rounds | Must be a positive value |
| `core.obd.stale_after_ms` | `5000` | Age after which readings stop being published | |
| `core.obd.reconnect_max_attempts` | `5` | Reconnect attempts before the service gives up | |
| `core.obd.wifi_enabled` | `false` | Reserved for WiFi adapters | Mentioned in the TCP transport, not read yet |

Operator guidance for BLE: pair the adapter with BlueZ while its pairing window is open (see section 11), then set `core.obd.transport=ble`, `core.obd.device` to the paired address, and `core.obd.profile=opendiag`.

## 8. External Dependencies

- Read and write access to the serial device node for `usb`.
- BlueZ on the system DBus, and `Qt6::DBus`, which is already linked for the Bluetooth HAL. No new package is needed.
- A paired OpenDIAG adapter for `ble`.

## 9. Observability and Diagnostics

- Grep for `[OBD]` and `[BLE]` in the core log.
- Subscribe to `obd/state` for the current state and its reason.
- `[BLE] open failed: "<reason>"` names the step that failed.

## 10. Failure Modes and Recovery

| Symptom | Likely Cause | Detection | Recovery |
| --- | --- | --- | --- |
| Service does not start | Config mismatch | `[OBD] not started: <reason>` | Fix the named key: `adapter_mismatch`, `transport_mismatch`, `device_missing`, `invalid_baud_rate`, `profile_not_found` |
| `not_paired` on BLE open | The device is not paired in BlueZ | `[BLE] open failed: "not_paired"` | Open the adapter's pairing window (hold the button about 2 s, 60 s window), pair from BlueZ, then reconnect |
| `device_not_found` on BLE open | Wrong address, or adapter not advertising | `[BLE] open failed: "device_not_found"` | Check the address with `bluetoothctl devices`. A new adapter does not advertise until its pairing window opens |
| `connect_failed`, `gatt_not_found`, or `notify_failed` | The adapter dropped the pairing or its key: the phone or Pi was forgotten on one side only | Logged with the failing step | Remove the device in BlueZ, forget the phone on the adapter (hold the button about 10 s), then pair again |
| BLE connected but no replies | A USB session holds the adapter's single data link | Reads time out with `no_reply` | Close the USB session. Core does not detect this case separately yet |
| DTC request answered `obd_not_running` | Service stopped, or still starting | `obd/dtc/result` with that reason | Check `obd/state`; start the service |
| DTC request answered `obd_disabled` | `core.obd.enabled` is off | `obd/dtc/result` with that reason | Enable OBD and restart core |
| DTC result with `no_reply` | Adapter silent during the read | `obd/dtc/result` with `reason` set; a link failure also starts reconnect | Wait for reconnect, or check the adapter |
| `command_not_allowed` | A command outside the allowlist was requested | Log, nothing sent | None needed; this is the safety path |
| State `error` after repeated failures | Reconnect attempts exhausted | `obd/state` with `state: error` | Fix the link, then restart core |

## 11. Security and Safety Notes

- Read-only by default. The allowlist allows the setup AT commands, mode 01 PID reads, and modes 03 and 07. Mode 04 is refused. Pin-control, voltage, boost, programmable-parameter and mode-switch commands are refused.
- The OpenDIAG control characteristic `6E400004-…` is never written. Profile validation refuses it.
- The OpenDIAG firmware accepts pairing only while its pairing window is open, and it drops an uninvited peer before it can pair. Pairing is Just Works, with no PIN, so the window is the only protection. Pair only while you are at the adapter, as the firmware manual asks. The window closes after 60 s, or once a new bond is made.
- Custom profiles are untrusted input. An invalid file is skipped and logged, and nothing from it is applied.
- WiFi stays off. Some clone firmware opens an open AP.

## 12. Testing Strategy

- Unit tests (`src/tests/`): `test_elm327_link` (allowlist and framing), `test_obd_mode01` (PID decoding), `test_obd_dtc` (DTC decoding, request refusals, reads through a scripted transport), `test_obd_profile` (profile validation), `test_obd_service` (start, DTC queue, reconnect), `test_ble_transport` (device and GATT lookup on a synthetic BlueZ tree, notification buffer, closed-transport behaviour), `test_uart_transport`, `test_tcp_transport`.
- Build and run in WSL with the CI flags: see `agent.md` in the superproject.
- Manual, with hardware still to do:
  - Bench: OpenDIAG over USB, then ELM327 clone over USB. Check `obd/state`, a PID reading, and a stored DTC read.
  - BLE: pair the OpenDIAG adapter from the Pi, start core with `transport=ble`, and confirm the PID and DTC reads.
  - In car, stationary: values match the vehicle's display within the stale window.

What the tests do not establish: adapter timing, real reply formats for modes 03 and 07, or BLE behaviour on a Pi. Host tests use scripted and synthetic inputs only.

## 13. Known Gaps and Follow-ups

- The DTC decoder assumes modes 03 and 07 replies have no count byte and no ISO-TP multi-frame layout. Confirm against a vehicle capture.
- A BLE session with a USB session holding the link gets no replies, and core reports it as a timeout. A `link_busy` reason is a candidate.
- BLE has not run against a real adapter or Pi.
- `obd/soc`, `obd/discovery/*`, `obd/command_rejected`, the WiFi transport and the OP-COM J2534 transport are not implemented.
- `core.obd.writes_enabled` is in the ADR but not read. Writes stay off until a write capability exists.
- Mode 09 (vehicle information) is not allowed yet.

## 14. Change Log Notes

- 2026-12-27: DTC reads (modes 03 and 07) with `obd/dtc/request` and `obd/dtc/result`. BLE transport for OpenDIAG through BlueZ GATT. Shared BlueZ D-Bus types in `BlueZDBusTypes.h`.
- Earlier: ELM327 link, USB serial and TCP transports, mode 01 PID reads, profiles, bounded reconnect and stale readings.

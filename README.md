# Auto DJ Arduino Switch

An Arduino Giga R1 WiFi sketch that **reports** the mixing board's AUX relay state and a manual toggle button to the [auto-dj-orchestrator](https://github.com/WXYC/auto-dj-orchestrator) over a WebSocket management channel (HTTP fallback over WiFi). The orchestrator owns all activation logic — it subscribes to AzuraCast and writes the flowsheet (to Backend-Service, which mirrors to tubafrenzy). This board is a "dumb" reporter: it reports inputs and drives a status LED.

> **Note:** Earlier firmware wrote tracks to tubafrenzy directly. That responsibility now lives in the orchestrator; the Arduino no longer polls AzuraCast or writes flowsheets. See [docs/networking-spec.md](docs/networking-spec.md).

> **Status:** The orchestrator exists but has not been deployed yet ([auto-dj-orchestrator#26](https://github.com/WXYC/auto-dj-orchestrator/issues/26)). The firmware connects over WiFi only; support for the Ethernet shield is planned ([#45](https://github.com/WXYC/auto-dj-arduino-switch/issues/45)).

## Why?

When auto DJ is playing and no DJ is logged into the flowsheet, those tracks are not recorded in WXYC's playback history. The orchestrator fills that gap; this device tells it when the auto DJ is on the air (relay) and lets an operator toggle it manually (button).

## Architecture

```mermaid
flowchart LR
    MB["Mixing Board<br>AUX Relay<br>(dry contact)"] -->|D2 pin| ARD["Arduino Giga R1 WiFi<br>Reports relay + button"]
    BTN["Toggle button"] -->|D5 pin| ARD
    ARD <-->|"WS mgmt channel<br>(HTTP fallback)"| ORCH["auto-dj-orchestrator"]
    ORCH <-->|Now Playing| AZ["AzuraCast<br>remote.wxyc.org"]
    ORCH -->|join / entry / end| BS["Backend-Service<br>(mirrors to tubafrenzy)"]
```

See [docs/networking-spec.md](docs/networking-spec.md) for the comprehensive networking specification (all protocols, authentication, shared types, and implementation phases). The [original roadmap](docs/remote-access-roadmap.md) is preserved for git history.

## State Machine

In the reporter model the state machine tracks connectivity only (it no longer runs a show lifecycle). It reports the relay level + button presses to the orchestrator and drives the status LED; `tick()` stays pure.

```mermaid
stateDiagram-v2
    [*] --> BOOTING
    BOOTING --> CONNECTING
    CONNECTING --> CONNECTED : link up + channel up
    CONNECTING --> ERROR_STATE : retries exhausted
    CONNECTED --> CONNECTING : channel dropped
    ERROR_STATE --> CONNECTING : link returns
```

- **BOOTING:** Pre-transport.
- **CONNECTING:** Bringing up WiFi and the management channel; covers the WiFi reconnect window.
- **CONNECTED:** WiFi and the management channel are up. Reports relay changes and button presses, sends periodic heartbeats, handles [commands](docs/remote-administration.md#remote-commands), and drives the LED from the orchestrator-reported active flag.
- **ERROR_STATE:** Connecting failed repeatedly. Goes back to CONNECTING as soon as WiFi is up.

## Hardware

- Arduino Giga R1 WiFi
- Arduino Ethernet Shield Rev2 (W5500 + SD), not used by the current firmware
- Dry contact relay from mixing board AUX channel
- Momentary push button (manual toggle)
- 220 ohm resistor + LED (optional status indicator)

See [docs/wiring.md](docs/wiring.md) for wiring details.

## Enclosure

A modified 3D-printed enclosure based on the [GIGA Display Shield case](https://www.printables.com/model/605051), adapted for the Ethernet Shield Rev2. The enclosure is a sealed three-piece design (base, shield shelf, lid) with cutouts for RJ45, SD card, and a 4-position Euroblock screw terminal for the relay interface.

See [enclosure/README.md](enclosure/README.md) for build instructions, BOM, and assembly guide. The full mechanical specification is in [docs/enclosure-specification.md](docs/enclosure-specification.md).

## Required Libraries

Install these versions via Arduino Library Manager. CI builds with the same ones, pinned in [`sketch.yaml`](auto-dj-arduino-switch/sketch.yaml).

| Library | Version | Purpose |
|---------|---------|---------|
| ArduinoHttpClient | 0.6.2 | HTTP GET/POST requests |
| ArduinoJson | 7.1.0 | JSON assembly and parsing |

The WiFi and WiFiSSLClient libraries are built into the Arduino Mbed OS GIGA board package. The WebSocket client is part of this repository (`ws_protocol` and `ws_client`), because the ArduinoWebsockets library does not support this board. Remove that library if you installed it for an earlier version.

## Setup

### 1. Install board support

In Arduino IDE, install **Arduino Mbed OS GIGA Boards** 4.6.0 via Boards Manager.

### 2. Register the Arduino's MAC address

The Arduino connects to UNC's annual PSK WiFi network, which only admits registered devices. Follow [Register the board](docs/unc-network-runbook.md#register-the-board) in the UNC network runbook. The sketch prints the MAC address to Serial at boot.

### 3. Configure secrets

```bash
cp auto-dj-arduino-switch/secrets.h.example auto-dj-arduino-switch/secrets.h
```

Edit `secrets.h` with:
- `WIFI_SSID`, the current year's network name (for example `26-27-UNC-PSK`)
- `WIFI_PASS`, the current year's password
- `AUTO_DJ_KEY` (must match the orchestrator's `AUTO_DJ_KEY` env var)

### 4. Orchestrator-side configuration

Set the `AUTO_DJ_KEY` environment variable on the [auto-dj-orchestrator](https://github.com/WXYC/auto-dj-orchestrator). The Arduino sends it as the `X-Auto-DJ-Key` header on the WebSocket upgrade (and the HTTP fallback), which the orchestrator validates with a timing-safe compare.

### 5. Upload

Open `auto-dj-arduino-switch/auto-dj-arduino-switch.ino` in Arduino IDE, select the Giga R1 WiFi board, and upload.

### 6. Wire the relay

Connect the mixing board's AUX relay contact to pin D2 and GND. See [docs/wiring.md](docs/wiring.md).

## Configuration

Edit `config.h` to change:

- Pin assignments (`RELAY_PIN`, `STATUS_LED_PIN`, `BUTTON_PIN`)
- Debounce, heartbeat, and WiFi retry timing
- Orchestrator host, port, paths, and `ORCHESTRATOR_USE_TLS`

See [docs/remote-administration.md](docs/remote-administration.md) for every parameter.

## Serial Monitor

The sketch logs the board's MAC address, WiFi connection progress, its IP address, why the orchestrator connection failed or dropped, and state transitions to Serial at 115200 baud. For example, `HTTP status 401` means the orchestrator rejected `AUTO_DJ_KEY`. It does not log relay changes, button presses, or messages to and from the orchestrator. Connect via Arduino IDE Serial Monitor for debugging.

## Maintenance

### Annual UNC WiFi change

The [password](https://its.unc.edu/2024/05/14/guest-wi-fi-networks-to-limit-access/) and [network name](https://itsstatus.unc.edu/incidents/gldf2wglwgn9) both change every academic year. Follow [Annual WiFi change](docs/unc-network-runbook.md#annual-wifi-change), and see the same runbook for handing the board to a new administrator.

### API key rotation

To rotate the key, update both:
1. `AUTO_DJ_KEY` in `secrets.h` on the Arduino
2. `AUTO_DJ_KEY` env var on the orchestrator

## Running Tests

Sketch modules are tested on desktop using GoogleTest with an Arduino shim layer. No Arduino hardware or SDK required. The shim provides `String`, `Print`, `Stream`, `Client`, GPIO stubs, and controllable `millis()`. The real ArduinoJson library is compiled against the shim via CMake FetchContent.

**139 tests** cover:

| Module | Technique |
|--------|-----------|
| `state_machine.h` | Pure `tick()`: connectivity transitions, retries/backoff, command handling, LED policy, heartbeat timing |
| `button_monitor.h` | Parameterized `update(millis, reading)` debounce (press-edge), bypasses GPIO |
| `relay_monitor.h` | Parameterized `update(millis, reading)` debounce, bypasses GPIO |
| `mgmt_protocol.h` | Pure ArduinoJson assembly (heartbeat/button_toggle/ack) + parsing (command, ack-result) |
| `ws_protocol.h` | RFC 6455 handshake, framing and protocol violations, using the RFC's published examples |
| `ws_client.h` | Connection handling over a fake `Client`: partial reads and writes, timeouts, ping, close |

`mgmt_client.cpp` is excluded from the desktop tests because it needs the board's WiFi classes and random number generator. It only joins the tested modules above to the board, and holds the unused HTTP fallback.

```bash
cmake -B test/build test/
cmake --build test/build
cd test/build && ctest --output-on-failure
```

Tests run automatically on push and PR via GitHub Actions (`.github/workflows/test.yml`).

## Compiling from the Command Line

GitHub Actions also compiles the whole sketch for the Giga R1 on every push to `main` and every PR into it. To run the same build locally, install [arduino-cli](https://arduino.github.io/arduino-cli/latest/installation/) (CI uses 1.6.1), create `secrets.h` as described in [Configure secrets](#3-configure-secrets), and run:

```bash
arduino-cli compile --profile giga auto-dj-arduino-switch
```

The `giga` profile in `sketch.yaml` pins the board package and libraries. The first build downloads them, which takes about 800 MB of disk space, and does not change what the Arduino IDE has installed. When you change a version there, change it in [Required Libraries](#required-libraries) too.

## Documentation

| Document | Scope |
|----------|-------|
| [docs/networking-spec.md](docs/networking-spec.md) | All network traffic, both flowsheet backends, credentials, management protocol, `wxyc-shared` types, implementation phases |
| [docs/remote-administration.md](docs/remote-administration.md) | Parameter inventory: every configurable value and why it might change |
| [docs/remote-access-roadmap.md](docs/remote-access-roadmap.md) | Original phased plan (superseded by networking-spec.md) |
| [docs/unc-network-runbook.md](docs/unc-network-runbook.md) | UNC network registration, annual WiFi change, administrator handover, troubleshooting |
| [docs/wiring.md](docs/wiring.md) | Hardware wiring: relay, button, LED, pin assignments |

## Known Limitations

- **WiFi reconnection blocks for ~36 seconds** (known Giga R1 firmware limitation). During this time, the state machine is frozen.
- **A stalled TLS handshake can hang the board** once TLS is turned on. See [Client Implementation](docs/networking-spec.md#366-client-implementation).
- **Inputs are not queued while disconnected.** A button press made while the board is not in `CONNECTED` does not send a toggle, so press it again once the board reconnects. The board reports the current relay position in its first periodic heartbeat after reconnecting.
- **No watchdog timer** yet. Long-running reliability depends on the Giga R1's stability. A hardware watchdog could be added for 24/7 operation.
- **No clock:** The board has no time source. The `timestamp` in a `button_toggle` message comes from `WiFi.getTime()`, which [always returns 0](https://github.com/arduino/ArduinoCore-mbed/blob/4.5.0/libraries/WiFi/src/WiFi.cpp) in the Giga board package. The orchestrator uses it only to label its reply, so toggling does not depend on it.

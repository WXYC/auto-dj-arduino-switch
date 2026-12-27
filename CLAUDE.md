# Auto DJ Arduino Switch

Arduino Giga R1 WiFi + Ethernet Shield Rev2 that **reports** the mixing board's AUX relay state and a manual toggle button to the [auto-dj-orchestrator](https://github.com/WXYC/auto-dj-orchestrator) over a WebSocket management channel (HTTP fallback over WiFi). It is a "dumb" reporter: the orchestrator owns all activation logic, subscribes to AzuraCast, and writes the flowsheet. This board only reports inputs and drives the status LED.

## Repository Layout

```
auto-dj-arduino-switch/   Arduino sketch (firmware)
test/                     Desktop tests (GoogleTest + Arduino shim)
enclosure/                3D-printed enclosure (OpenSCAD + Python tools)
docs/                     Specifications and reference docs
.github/workflows/        CI (desktop tests and firmware compile on push/PR)
```

## Firmware (`auto-dj-arduino-switch/`)

- **Language:** C++ (Arduino, C++14 for tests)
- **Board:** Arduino Giga R1 WiFi (Mbed OS GIGA board package)
- **Architecture:** Pure-function state machine (connectivity + LED, no show lifecycle). `tick()` takes `Context` + `Inputs`, returns `TickResult` with updated context + actions. The `.ino` `loop()` is a thin I/O orchestrator.
- **Config:** `config.h` (pin assignments, timing, orchestrator endpoints), `secrets.h` (WiFi password, `AUTO_DJ_KEY` -- gitignored)
- **Libraries:** ArduinoHttpClient, ArduinoJson v7+. The WebSocket client is our own (`ws_protocol`, `ws_client`)

### Key files

| File | Role |
|------|------|
| `state_machine.h/.cpp` | Pure `tick()`: connectivity transitions, command handling, LED policy |
| `relay_monitor.h/.cpp` | Debounced relay input |
| `button_monitor.h/.cpp` | Debounced manual toggle button input (press-edge) |
| `mgmt_protocol.h/.cpp` | **Pure** management-channel JSON: heartbeat/button_toggle/ack assembly, command/ack-result parse (desktop-tested) |
| `ws_protocol.h/.cpp` | **Pure** RFC 6455 client protocol: handshake, frame encoding, incremental frame decoding (desktop-tested) |
| `ws_client.h/.cpp` | WebSocket connection over any Arduino `Client`: buffering, ping/pong, close, timeouts (desktop-tested with a fake `Client`) |
| `mgmt_client.h/.cpp` | I/O wrapper: joins `ws_client` and `mgmt_protocol` to the board's WiFi, TLS and random number generator. Compiled in CI, not covered by the desktop tests |
| `wifi_manager.h/.cpp` | WiFi connection management |
| `config.h` | All compile-time constants |
| `sketch.yaml` | Pinned board package and library versions for arduino-cli and CI |

## Testing

Desktop tests using GoogleTest with an Arduino `String` shim (no hardware required):

```bash
cmake -B test/build test/
cmake --build test/build
cd test/build && ctest --output-on-failure
```

CI runs these on every push/PR to `main` via `.github/workflows/test.yml`. A second job, `firmware`, compiles the whole sketch for the Giga R1, including `mgmt_client.cpp` and the `.ino`. Run the same build locally with arduino-cli after copying `secrets.h.example` to `secrets.h`:

```bash
arduino-cli compile --profile giga auto-dj-arduino-switch
```

A clean compile does not show that the firmware works on a board. Keep ArduinoJson at the same version in `sketch.yaml`, `test/CMakeLists.txt` and the README.

When adding new pure logic, put it in `state_machine.h`, `mgmt_protocol.h` or `ws_protocol.h` so it can be tested on desktop. I/O-performing code stays in the `.ino` and `mgmt_client`. **`mgmt_client.cpp` is deliberately excluded from the CMake build** (it needs the board's WiFi and random number classes); CI only compiles it, so keep message logic in `mgmt_protocol` and connection logic in `ws_client`, and never include `mgmt_client.h` from `state_machine.h` / `button_monitor.h`.

## Enclosure (`enclosure/`)

OpenSCAD parametric models + Python analysis tools. All dimensions in `config.scad`.

```bash
cd enclosure
make stls             # Render STLs (base ~90s, others fast)
make cross-sections   # Python-based cross-section SVGs
make slices           # Test slice STLs for fit checks
make verify           # Validate cutout positions
make analyze          # Bounding box analysis of original STLs
```

See [enclosure/README.md](enclosure/README.md) for full build/assembly instructions.

### Enclosure conventions

- All measurements in millimeters
- Dimensions derived from `analyze_stl.py` output and EAGLE BRD data
- Python scripts have no external dependencies (stdlib only)
- Cross-sections use Python STL slicing (not OpenSCAD `projection`, which fails on complex meshes)

## Development Notes

- The state machine is the core abstraction. Keep `tick()` pure -- no I/O, no global state, no `delay()`. This makes it fully testable on desktop.
- Only WiFi is implemented. The state machine has an Ethernet transport, but the `.ino` always passes `ethernetLinkUp = false` ([#45](https://github.com/WXYC/auto-dj-arduino-switch/issues/45)).
- The parameter inventory in [docs/remote-administration.md](docs/remote-administration.md) lists every constant in `config.h` and `secrets.h.example`. Update it when you add, change or remove one.
- The WebSocket client is named `WsClient` because ArduinoHttpClient already defines `WebSocketClient`. Its timeouts, and what they don't cover, are described in the networking spec under [Keepalive Strategy](docs/networking-spec.md#365-keepalive-strategy) and [Client Implementation](docs/networking-spec.md#366-client-implementation).
- On the Giga, `connected()` stays true after the server hangs up. Only a failed write or the idle timeout reveals it, so don't rely on `connected()` alone.
- `tick()` handles orchestrator commands in every state, not only `CONNECTED`, because pending commands arrive together with the connection.
- `secrets.h` is gitignored. Copy from `secrets.h.example`.
- The Giga R1's WiFi reconnection blocks for ~36s (firmware limitation). The state machine cannot run during this window.
- The enclosure's `output/` directory is gitignored. Regenerate with `make -C enclosure all`.
- The physical toggle button sends a `button_toggle` message to the orchestrator via the management channel. All activation logic lives in the orchestrator -- the button does not directly control the Arduino's state machine. See [docs/plan-button-and-virtual-switch.md](docs/plan-button-and-virtual-switch.md) for the virtual switch API spec and dj-site UI design.

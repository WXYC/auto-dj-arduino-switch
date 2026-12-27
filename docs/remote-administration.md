# Remote Administration

The Auto DJ Arduino Switch will sit inside the WXYC studio, wired into the mixing board. Once deployed, every configuration change will require physical access and a firmware reflash. This document outlines what is configurable, what should be remotely administrable, and why. See [networking-spec.md](networking-spec.md) for the full network protocol specification.

## Current Configuration Model

All configuration lives in two compile-time header files ([`config.h`](../auto-dj-arduino-switch/config.h), `secrets.h`, copied from [`secrets.h.example`](../auto-dj-arduino-switch/secrets.h.example)):

```mermaid
graph LR
    subgraph "Checked in"
        config.h
    end
    subgraph "Gitignored"
        secrets.h
    end
    config.h --> Firmware
    secrets.h --> Firmware
    Firmware -->|"Flash via USB"| Arduino
```

Any change -- a rotated orchestrator key, the annual WiFi change, a new orchestrator address -- would require someone to walk to the studio with a laptop, connect USB, and reflash. For a device designed to operate unattended, this will be a significant operational burden.

## Parameters

Every parameter in this section is defined in `config.h` or `secrets.h.example`.

### Credentials

These are the most operationally urgent candidates for remote updates. The WiFi values change on UNC's schedule, outside our control.

| Parameter | Current value | Why it changes |
|-----------|--------------|----------------|
| `WIFI_SSID` | `26-27-UNC-PSK` | UNC renames the network every academic year |
| `WIFI_PASS` | *(secret)* | UNC rotates the PSK password annually |
| `AUTO_DJ_KEY` | *(secret)* | Key rotation on the orchestrator |

`AUTO_DJ_KEY` must match the orchestrator's env var of the same name. If it is rotated there first, the board cannot connect until it is reflashed.

### Orchestrator Endpoint

The board talks only to the [auto-dj-orchestrator](https://github.com/WXYC/auto-dj-orchestrator). If the orchestrator moves, or the board should point at a test server, these values have to change. The committed values are for local testing.

| Parameter | Current value | Purpose |
|-----------|--------------|---------|
| `ORCHESTRATOR_HOST` | `192.168.1.50` | Orchestrator address or hostname |
| `ORCHESTRATOR_PORT` | `8090` | Orchestrator port |
| `ORCHESTRATOR_WS_PATH` | `/api/auto-dj/ws` | WebSocket management channel |
| `ORCHESTRATOR_USE_TLS` | `0` | `0` for `ws://`, `1` for `wss://` |

### Heartbeat and Retry Behavior

| Parameter | Current value | Purpose |
|-----------|--------------|---------|
| `WS_HEARTBEAT_MS` | `30000` (30s) | Interval between periodic heartbeats |
| `WS_RESPONSE_TIMEOUT_MS` | `3000` (3s) | Longest wait for the WebSocket upgrade response, a close reply, or a blocked write |
| `WS_IDLE_TIMEOUT_MS` | `45000` (45s) | Silence from the orchestrator before the connection is dropped |
| `WIFI_RETRY_INTERVAL_MS` | `5000` (5s) | Minimum delay between WiFi reconnects, and between WebSocket reconnects |
| `MAX_RETRIES` | `3` | Failed checks in `CONNECTING` before `ERROR_STATE` |
| `RETRY_BACKOFF_MS` | `2000` (2s) | Base delay for retry backoff |

`WS_IDLE_TIMEOUT_MS` must stay above the orchestrator's ping interval (`WS_PING_INTERVAL_MS`, 15 seconds by default). The default allows three missed pings. `WS_RESPONSE_TIMEOUT_MS` does not cover making the network connection itself, which with TLS on can block without a limit.

The backoff grows linearly: `RETRY_BACKOFF_MS` times the retry count in `CONNECTING`, and a flat `RETRY_BACKOFF_MS` in `ERROR_STATE` while WiFi is down.

### Unused HTTP Settings

These belong to an HTTP fallback that the firmware never calls. Changing them has no effect. [#38](https://github.com/WXYC/auto-dj-arduino-switch/issues/38) decides whether to finish the fallback or remove it.

| Parameter | Current value | Intended purpose |
|-----------|--------------|------------------|
| `HTTP_POLL_INTERVAL_MS` | `60000` (60s) | HTTP poll interval |
| `ORCHESTRATOR_HB_PATH` | `/api/auto-dj/heartbeat` | HTTP heartbeat path |
| `ORCHESTRATOR_CMD_PATH` | `/api/auto-dj/commands` | HTTP command path |

### Firmware Version

| Parameter | Current value | Purpose |
|-----------|--------------|---------|
| `FIRMWARE_VERSION` | `2.0.0` | Version reported in each heartbeat |

### Pin Assignments and Debounce

The pins are physical wiring decisions that can only change if the hardware is rewired. Remote administration is not applicable, but they are listed here for completeness.

| Parameter | Current value | Purpose |
|-----------|--------------|---------|
| `RELAY_PIN` | `2` | Mixing board AUX relay contact (INPUT_PULLUP) |
| `STATUS_LED_PIN` | `3` | External status LED (on when auto DJ is active) |
| `BUTTON_PIN` | `5` | Manual toggle button (INPUT_PULLUP) |
| `DEBOUNCE_MS` | `50` | Relay and button debounce window |

## Hardcoded Timing

These values are not in `config.h`. They are written directly into the source and are listed because they could matter when debugging hardware-specific issues.

| Value | Setting | Location |
|-------|---------|----------|
| Serial wait timeout at boot | `3000` ms | [`auto-dj-arduino-switch.ino`](../auto-dj-arduino-switch/auto-dj-arduino-switch.ino), `setup()` |
| Initial WiFi connect timeout | `30000` ms | [`wifi_manager.cpp`](../auto-dj-arduino-switch/wifi_manager.cpp), `setUp()` |
| Initial WiFi connect poll interval | `500` ms | `wifi_manager.cpp`, `setUp()` |
| Delay between WiFi disconnect and reconnect | `100` ms | `wifi_manager.cpp`, `update()` |
| WiFi reconnect wait | `5000` ms | `wifi_manager.cpp`, `update()` |
| WiFi reconnect poll interval | `250` ms | `wifi_manager.cpp`, `update()` |

## Remote Commands

The board accepts these commands from the orchestrator whenever the management channel is up, and acknowledges each one. None of them changes a parameter above. The orchestrator [has not been deployed yet](https://github.com/WXYC/auto-dj-orchestrator/issues/26).

| Command | Effect on the board |
|---------|---------------------|
| `ping` | Immediate heartbeat |
| `restart` | Board reset |
| `pause` | Status LED off |
| `resume` | Status LED on |
| `set_config` | None |
| `end_show` | None |

`pause` and `resume` change only what the LED shows. The board keeps reporting the relay and button either way, because the orchestrator decides whether auto DJ runs.

Each heartbeat reports the state machine state, uptime, WiFi signal strength, reconnect count, longest loop time, firmware version, button press count and relay position. The free memory, configuration hash, track, error and show fields are placeholders that the firmware always sends as zero, empty or null.

## Priority

Candidates for remote updates, from the parameters above:

```mermaid
quadrantChart
    title Effort vs. operational impact
    x-axis Low effort --> High effort
    y-axis Low impact --> High impact
    quadrant-1 Do next
    quadrant-2 Do first
    quadrant-3 Reconsider
    quadrant-4 Plan carefully
    Credential updates: [0.65, 0.90]
    Orchestrator endpoint: [0.55, 0.45]
    Retry parameters: [0.25, 0.30]
    Hardcoded timing: [0.10, 0.10]
```

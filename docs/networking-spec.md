# Networking Specification

This document specifies all network communication for the Auto DJ Arduino Switch -- every outbound HTTP call, every WebSocket message, every credential, and every server-side endpoint the device depends on or that depends on it.

## 1. Overview

> **Re-architecture note (reporter model).** The Arduino is now a **relay/button reporter**: it reports the AUX-relay state and a manual toggle button to the [auto-dj-orchestrator](https://github.com/WXYC/auto-dj-orchestrator) over the management channel and no longer polls AzuraCast or writes flowsheets. The orchestrator owns the AzuraCast subscription and all flowsheet writes, which go to **Backend-Service only** (Backend-Service — not this firmware — owns any legacy tubafrenzy mirror, for as long as that system runs). **The firmware has no tubafrenzy write path and no AzuraCast poll:** the `flowsheet_client.cpp` and `azuracast_client.cpp` modules that implemented them were **deleted** in the reporter re-architecture (commit `9facefc`). Sections below that describe the Arduino polling AzuraCast or writing to tubafrenzy directly (notably §1.2, §2.1, §2.3, §2.5, §3.2–§3.4, §4.1–§4.2, §6) — including any "Status: Implemented" markers and references to those deleted files — are **historical**: they document code that no longer exists in `main`. The authoritative parts for the current firmware are the management channel (§3.6–§3.8), activation sources (§2.7), and the type contracts (§5). Keeping the firmware free of a tubafrenzy write path is required by the [tubafrenzy decommissioning](https://github.com/WXYC/wiki/blob/main/plans/tubafrenzy-decommissioning.md) Phase 1 freeze ([WXYC/wiki#90](https://github.com/WXYC/wiki/issues/90)).

### 1.1 Purpose

The Auto DJ Arduino Switch is a networked embedded device that reports studio state (the AUX relay + a manual button) to the auto-dj-orchestrator, which bridges WXYC's auto DJ system ([AzuraCast](https://www.azuracast.com/)) with the station's flowsheet. This document is the source of truth for the auto-DJ network traffic.

### 1.2 Problem Statement

The device will sit inside the WXYC studio, wired into the mixing board. Once deployed, every configuration change -- including the annual UNC-PSK password rotation -- would require someone to walk to the studio with a laptop, connect via USB, and reflash the firmware. There would be no way to check whether the device is alive, inspect its state, or intervene remotely. For a device designed to run unattended, this is untenable.

Beyond remote access, WXYC is migrating its flowsheet infrastructure from the legacy [tubafrenzy](https://github.com/WXYC/tubafrenzy) system to [Backend-Service](https://github.com/WXYC/Backend-Service). Under the reporter model the firmware no longer writes flowsheets at all: it reports studio state to the [auto-dj-orchestrator](https://github.com/WXYC/auto-dj-orchestrator), which performs every flowsheet write against Backend-Service, authenticating as a service identity using JWT. Earlier firmware wrote to tubafrenzy directly; that path has been removed.

### 1.3 Document Scope

This document covers:

- All network traffic to and from the Arduino (HTTP, WebSocket, UDP)
- Flowsheet writes to Backend-Service, performed by the [auto-dj-orchestrator](https://github.com/WXYC/auto-dj-orchestrator) (the firmware itself no longer writes flowsheets)
- Shared type contracts via [`wxyc-shared`](https://github.com/WXYC/wxyc-shared) (`api.yaml`)
- Authentication and credential management for all connections
- The management server protocol (WebSocket + HTTP fallback)
- AzuraCast real-time now-playing via direct WebSocket (Centrifugo)
- Implementation phases

Related documents:

| Document | Scope |
|----------|-------|
| [remote-administration.md](remote-administration.md) | Parameter inventory: every configurable value, its current default, and why it might change |
| [wiring.md](wiring.md) | Hardware wiring: relay, LED, pin assignments |

### 1.4 Terminology

| Term | Definition |
|------|-----------|
| **tubafrenzy** | The legacy Java/Tomcat flowsheet system at `www.wxyc.info`. Form-encoded API, 302 redirect responses, `radioShowID` extracted from the Location header. |
| **Backend-Service** | The new Express/Node.js API at `api.wxyc.org`. JSON API, 200 JSON responses, `Show.id` from the response body. Uses [Better Auth](https://www.better-auth.com/) for authentication. |
| **AzuraCast** | The auto DJ and streaming software at `remote.wxyc.org`. Provides a now-playing API. |
| **Centrifugo** | The real-time messaging server embedded in AzuraCast. Publishes now-playing updates over WebSocket. |
| **management server** | The server that hosts the WebSocket management channel, heartbeat endpoints, and admin API. Could be Backend-Service or a standalone service. |
| **flowsheet** | The station's playback log -- a record of every song played during a show. |
| **`sh_id`** | AzuraCast's song history ID. A monotonically increasing integer unique per play event. Used to detect track changes. |
| **`radioShowID`** | tubafrenzy's show identifier. An integer extracted from the Location header after starting a show. |
| **`Show.id`** | Backend-Service's show identifier. An integer returned in the JSON response body after joining a show. |

---

## 2. System Architecture

### 2.1 Network Topology

All traffic flows are outbound from the Arduino. UNC campus networks are behind NAT with no inbound port access.

```mermaid
flowchart TD
    subgraph Studio["WXYC Studio"]
        ARD["Arduino Giga R1 WiFi<br>+ Ethernet Shield 2"]
    end

    subgraph External["External Services"]
        AZ["AzuraCast<br>remote.wxyc.org<br>(Now Playing API +<br>Centrifugo WebSocket)"]
        MS["Management Server<br>(auto-dj-orchestrator)<br>(WebSocket + REST)"]
        NTP["NTP Server<br>pool.ntp.org"]
    end

    subgraph Admin["Administration"]
        UI["Admin UI<br>(web dashboard)"]
    end

    ARD -- "HTTPS GET<br>now-playing poll<br>(WiFi fallback)" --> AZ
    ARD -. "WSS<br>now-playing push<br>(Ethernet, direct)" .-> AZ
    ARD -. "WSS / HTTPS<br>heartbeat + commands" .-> MS
    ARD -- "UDP :123<br>time sync" --> NTP

    UI -. "HTTPS<br>status + commands" .-> MS

    style MS stroke-dasharray: 5 5
```

Dashed lines indicate planned connections not yet implemented. Solid lines represent implemented functionality. **Historical note:** this topology predates the reporter re-architecture (§1). The firmware no longer POSTs to tubafrenzy (that edge and the tubafrenzy node have been removed) and, in the reporter model, no longer polls AzuraCast directly either — the orchestrator owns the AzuraCast subscription and all flowsheet writes. The firmware's current server relationships are the orchestrator management channel and NTP.

**Ethernet mode** (primary): All traffic flows through the W5500 Ethernet Shield with software TLS ([SSLClient](https://github.com/OPEnSLab-OSU/SSLClient) + [BearSSL](https://bearssl.org/)). The WebSocket to the management server stays open persistently.

**WiFi mode** (fallback): All traffic uses per-call `WiFiSSLClient` instances (destroyed after each request to avoid the Giga R1 global WiFiClient crash bug). No persistent connections. The management channel degrades to HTTP short polling.

### 2.2 Transport Strategy: Ethernet Primary, WiFi Fallback

Ethernet eliminates the WiFi stack's instability problems and enables persistent connections (WebSocket) that are impractical over WiFi. WiFi remains as a fallback if the Ethernet cable is unplugged or the jack goes dead.

```mermaid
flowchart TD
    Boot["Boot"] --> ETH{"Ethernet<br>link up?"}
    ETH -- Yes --> WSS["Open WebSocket (TLS)<br>over Ethernet"]
    ETH -- No --> WIFI["Connect to WiFi<br>(UNC-PSK)"]
    WIFI --> POLL["Short-poll fallback<br>(per-call HTTPS)"]

    WSS --> Run["Normal operation<br>(AzuraCast polling,<br>flowsheet writes,<br>management channel)"]
    POLL --> Run

    Run --> LinkLoss{"Connection<br>lost?"}
    LinkLoss -- "Ethernet cable<br>unplugged" --> WIFI
    LinkLoss -- "WiFi dropped" --> ETH
    LinkLoss -- "Both down" --> Wait["Retry loop<br>(Ethernet first,<br>then WiFi)"]
    Wait --> ETH
```

This means:

- **Ethernet + WebSocket** is the primary path. Persistent bidirectional connection. Commands arrive instantly. Heartbeats flow continuously.
- **WiFi + short polling** is the fallback. Uses the proven per-call `WiFiSSLClient` pattern that avoids the crash bug. Higher latency (up to 60 seconds) but reliable within the constraints of the WiFi stack.
- **WiFi password rotation** drops from "device is bricked" to "fallback path is degraded." The primary transport (Ethernet) doesn't use credentials that rotate.

#### Constraints

| Constraint | Detail |
|-----------|--------|
| **Network** | UNC campus networks are behind NAT with no inbound port access. The Arduino cannot host a server reachable from outside campus. All remote access must be outbound-initiated. |
| **Hardware** | [Arduino Giga R1 WiFi](https://docs.arduino.cc/hardware/giga-r1-wifi/) ([STM32H747XI](https://www.st.com/en/microcontrollers-microprocessors/stm32h747xi.html)). 1 MB SRAM, 2 MB internal flash, 16 MB QSPI flash. The firmware does not currently use persistent storage. |
| **Ethernet** | An [Arduino Ethernet Shield 2](https://docs.arduino.cc/hardware/ethernet-shield-rev2/) (W5500, SPI-based) can be mounted on the Giga R1's Mega-compatible headers. The W5500 has a hardware TCP/IP stack. The studio needs a live Ethernet jack (verify with UNC ITS). |
| **WiFi** | Built-in WiFi (UNC-PSK, WPA2). `WiFi.begin()` blocks for up to 36 seconds on reconnection (known Giga R1 firmware bug). A global `WiFiSSLClient` crashes the board; the current code creates and destroys one per HTTP call as a workaround. |
| **TLS** | The W5500 handles TCP but not TLS. Software TLS is required for HTTPS over Ethernet (via `SSLClient` + BearSSL or [Mbed TLS](https://github.com/Mbed-TLS/mbedtls)). The STM32H747's Cortex-M7 at 480 MHz has ample power for this. `WiFiSSLClient` handles TLS in the WiFi module's firmware and is unaffected. |
| **Existing infra** | The firmware already implements outbound HTTPS calls to `remote.wxyc.org` (AzuraCast) and `www.wxyc.info` (tubafrenzy). |

**NTP**: When Ethernet is the active transport, `WiFi.getTime()` is unavailable. The [`NTPClient`](https://github.com/arduino-libraries/NTPClient) library (Fabrice Weinberg) provides NTP over `EthernetUDP`. The `NetworkManager` exposes a `getTime()` method that delegates to `WiFi.getTime()` or `NTPClient::getEpochTime()` depending on the active transport. See [Section 3.5](#35-outbound-udp-ntp-time-sync).

### 2.3 Flowsheet Write Architecture

Under the reporter model the Arduino writes no flowsheet entries. Every flowsheet write is performed by the [auto-dj-orchestrator](https://github.com/WXYC/auto-dj-orchestrator) against Backend-Service, authenticating as a service identity using standard JWT refresh (see [unified-auth-system.md](https://github.com/WXYC/docs/blob/main/unified-auth-system.md)). The table below is retained for reference: the left column is the **legacy Arduino → tubafrenzy path, now removed**; the right column is the current orchestrator path.

| | Legacy Arduino → tubafrenzy (removed) | Orchestrator → Backend-Service |
|--|-----------|----------------|
| **Content type** | `application/x-www-form-urlencoded` | `application/json` |
| **Auth** | `X-Auto-DJ-Key` header | `Authorization: Bearer <JWT>` (service account) |
| **Start show** | POST `/playlists/startRadioShow` → 302, `radioShowID` from Location header | POST `/flowsheet/join` → 200 JSON, `Show.id` from response body |
| **Add entry** | POST `/playlists/flowsheetEntryAdd` → 302 | POST `/flowsheet` → 200 JSON |
| **End show** | POST `/playlists/finishRadioShow` → 302 | POST `/flowsheet/end` → 200 JSON |
| **Breakpoints** | Server auto-inserts via `autoBreakpoint=true` | Client must POST explicit breakpoint entry |
| **DJ ID** | `"0"` (string, no DJ table) | Resolved server-side from service identity |

**Why the Arduino doesn't talk to Backend-Service directly**: Backend-Service uses JWT authentication with token refresh. The Arduino's constrained environment (no `jose`, limited RAM, BearSSL-only TLS) makes JWT refresh impractical. The orchestrator is a server-side Node.js service that handles JWT lifecycle naturally. This eliminates the PAT vs JWT conflict — the Arduino uses a simple shared secret (`X-Auto-DJ-Key`) for the orchestrator management channel only, while the orchestrator handles all JWT-authenticated communication.

**Data flow**: The orchestrator writes to Backend-Service (JWT) exclusively; any mirror to the legacy tubafrenzy system is owned by Backend-Service, not the orchestrator, and not this firmware. There is **no Arduino tubafrenzy fallback path** — that path was removed in the reporter re-architecture, and the orchestrator has no dual-backend `FLOWSHEET_BACKEND` selector (it was built Backend-only; see [auto-dj-orchestrator#1](https://github.com/WXYC/auto-dj-orchestrator/issues/1)).

### 2.4 Management Server

The management server is the remote administration layer for the Arduino. It provides device visibility (is the Arduino alive? what's it doing?), remote control (pause, resume, force-end show), and credential rotation -- without physical access to the studio.

**Responsibilities**:

| Responsibility | Description | Protocol reference |
|----------------|-------------|-------------------|
| **Heartbeat tracking** | Receive periodic heartbeats from the Arduino (every 30s over WebSocket, every 60s over HTTP). Maintain a `AutoDJDeviceStatus` record with last-seen timestamp, uptime, transport, error counts. Mark the device offline if no heartbeat arrives within 60s. | [Section 3.6.2](#362-message-types), [3.7](#37-http-fallback-management-polling-wifi) |
| **Command dispatch** | Accept commands from the admin UI (`pause`, `resume`, `end_show`, `set_config`, `restart`, `ping`), enqueue them, and deliver them to the Arduino over WebSocket or HTTP poll. Track pending commands until acknowledged. | [Section 3.6.3](#363-supported-commands), [3.8](#38-server-side-endpoints) |
| **Acknowledgment processing** | Receive acks from the Arduino confirming command execution. Dequeue the command, update status. Surface errors to the admin UI. | [Section 3.6.2](#362-message-types) |
| **Error report relay** | Receive structured error reports from the Arduino and forward them to [Sentry](https://sentry.io/) or another error tracking service. Alert on `fatal`-level errors. | [Section 3.6.2](#362-message-types) |
| **Credential rotation** | Push new API keys to the Arduino via `set_config` commands. Coordinate the two-phase rotation protocol (accept both old and new, then revoke old). | [Section 4.6](#46-credential-rotation-protocol) |
| **Admin API** | Expose device status and command endpoints to the admin UI, authenticated via Better Auth (session cookies or JWT, `stationManager` role). | [Section 3.8](#38-server-side-endpoints), [4.5](#45-management-server-auth-admin-facing) |

**What the management server does NOT do**: The now-playing feed does **not** flow through the management server. The Arduino subscribes directly to AzuraCast's Centrifugo WebSocket ([Section 3.9](#39-azuracast-centrifugo-direct-websocket)). The management server handles only device management -- it never touches flowsheet data or track metadata. (The relay architecture was considered and rejected; see [Appendix B](#appendix-b-azuracast-centrifugo-integration-details).)

**Dual-transport interface**: The management server exposes the same logical operations over two transports to match the Arduino's network mode:

| Transport | Arduino mode | Channel | Latency |
|-----------|-------------|---------|---------|
| **WebSocket** (`/api/auto-dj/ws`) | Ethernet (primary) | Persistent bidirectional connection | Real-time |
| **HTTP** (`/api/auto-dj/heartbeat`, `/api/auto-dj/commands`) | WiFi (fallback) | Short polling every 60s | Up to 60s |

The Arduino determines which transport to use based on `NetworkManager` state ([Section 2.2](#22-transport-strategy-ethernet-primary-wifi-fallback)). The management server accepts both simultaneously -- it does not need to know the Arduino's current transport mode.

**Auth model**: Two audiences, two auth mechanisms (Sections [4.4](#44-management-server-auth-arduino-facing), [4.5](#45-management-server-auth-admin-facing)):

- **Arduino-facing**: `X-Auto-DJ-Key` header (shared secret, timing-safe comparison)
- **Admin-facing**: Better Auth session/JWT (`stationManager` role required)

**Server choice**: Backend-Service (Express/Node.js) is a natural fit -- it already has WebSocket infrastructure via the `ws` package, uses Better Auth for admin authentication, and is the actively maintained backend. A standalone lightweight service (Hono or Fastify on Railway) is an alternative that keeps the management concern decoupled. See [Appendix A](#appendix-a-server-choice-analysis) for the full comparison.

### 2.5 AzuraCast (Now-Playing Source)

AzuraCast is the auto DJ and streaming software at `remote.wxyc.org`. From the Arduino's perspective, its sole role is to answer the question: *what song is playing right now?* The Arduino uses this to detect track changes and post entries to the flowsheet.

AzuraCast exposes now-playing data through two interfaces. The Arduino uses both, switching based on network mode:

| Interface | Protocol | Endpoint | Latency | Transport | Status |
|-----------|----------|----------|---------|-----------|--------|
| **Static HTTP** | HTTPS GET | `/api/nowplaying_static/main.json` | Up to 20s (poll interval) | Both (WiFi + Ethernet) | **Implemented** |
| **Centrifugo WebSocket** | WSS | `/api/live/nowplaying/websocket` | Near-real-time (push) | Ethernet only | Planned |

Both interfaces are **public** -- no authentication required. Both return the same logical data (`sh_id`, `artist`, `title`, `album`, `is_live`). The [ArduinoJson](https://arduinojson.org/) filter document is identical for both. The `AzuraCastClient` consumes the same fields regardless of source.

**Dual-mode strategy** ([Section 3.9.2](#392-dual-mode-architecture)):

- **Ethernet (push mode)**: Subscribe to Centrifugo WebSocket for near-real-time track change notifications. A 60-second safety-net HTTP poll catches any missed messages.
- **WiFi (poll mode)**: Poll the static HTTP endpoint every 20 seconds. No persistent connections. This is the current implemented behavior.

**What AzuraCast is NOT**: AzuraCast is an external system operated by WXYC's streaming infrastructure team, not something this project builds or deploys. The Arduino treats it as a read-only data source. AzuraCast has no knowledge of the Arduino, the flowsheet, or the management server. The now-playing feed is completely independent of the management channel ([Section 2.4](#24-management-server)).

See [Section 3.2](#32-outbound-http-azuracast-now-playing) for the HTTP polling protocol and [Section 3.9](#39-azuracast-centrifugo-direct-websocket) for the Centrifugo WebSocket protocol.

### 2.6 Admin UI

The admin UI is a web dashboard that gives station managers remote visibility into the Arduino's state and the ability to issue commands to it. It communicates exclusively with the management server ([Section 2.4](#24-management-server)) -- it never talks to the Arduino directly.

**Capabilities**:

| Capability | Management server endpoint | Description |
|------------|---------------------------|-------------|
| **Device status** | `GET /api/auto-dj/status` | View current state: online/offline, active transport (Ethernet/WiFi), uptime, last heartbeat timestamp, current show state, error counts, last track posted |
| **Issue commands** | `POST /api/auto-dj/commands` | Send commands: `pause`, `resume`, `end_show`, `restart`, `ping`, `set_config` |
| **Command history** | (derived from status) | View pending commands and their ack status |
| **Error visibility** | (derived from status) | View recent error reports relayed from the Arduino |

**Auth**: Better Auth session cookies or JWT. Only users with the `stationManager` role (or a to-be-defined `admin` capability) can access these endpoints ([Section 4.5](#45-management-server-auth-admin-facing)).

**Scope**: [Open Question 4](#8-open-questions) asks whether the admin UI should be a full dashboard or a minimal status page. The initial implementation should be minimal -- the management server's REST API is the primary contract, and a simple UI can be layered on top.

**Deployment**: Not yet decided. Options include:

- A page within [dj-site](https://github.com/WXYC/dj-site) (already uses Better Auth, already deployed to Cloudflare Pages)
- A standalone single-page app
- A server-rendered page served by Backend-Service itself

**Types consumed**: The admin UI imports `AutoDJDeviceStatus` and `AutoDJHeartbeat` from `wxyc-shared` ([Section 5.5](#55-consumer-matrix)). These types are generated from `api.yaml`, so the UI gets compile-time type safety against the management server's responses.

**Phase**: The admin UI is part of Phase 3 ([Section 7.4](#74-phase-3-websocket-management--azuracast-direct-websocket)), tracked as a 14-day task (`p3d`) that runs in parallel with the WebSocket management client work.

### 2.7 Activation Sources

The auto-DJ system can be activated and deactivated from three sources. All activation logic lives in the orchestrator ([auto-dj-orchestrator](https://github.com/WXYC/auto-dj-orchestrator)) -- the Arduino reports inputs but does not make activation decisions.

| Source | Trigger | How it reaches the orchestrator | Section |
|--------|---------|-------------------------------|---------|
| **Virtual switch** | DJ clicks activate/deactivate in [dj-site](https://github.com/WXYC/dj-site) | `POST /api/auto-dj/activate` or `/deactivate` on the orchestrator | [3.10](#310-virtual-switch-api) |
| **Physical button** | Mushroom head button press on Arduino | Arduino sends a `button_toggle` message over the management channel (WebSocket or HTTP fallback) | [3.6.2](#362-message-types), [3.7](#37-http-fallback-management-polling-wifi) |
| **Relay** | Mixing board AUX relay state change | Arduino reports relay state in heartbeat; orchestrator auto-deactivates when relay indicates a live DJ is broadcasting | [3.6.2](#362-message-types) |

#### Conflict Resolution

1. **Live DJ always wins.** If the relay reports a live DJ (`is_live: true` from AzuraCast, or relay open), the orchestrator deactivates auto-DJ regardless of the virtual switch or button state. The status response shows `deactivatedBy.source: "relay"`.

2. **Button and virtual switch are equivalent.** Both toggle the orchestrator's activation state. The last action wins. There is no precedence between them.

3. **No automatic reactivation after live DJ.** When the relay transitions back to auto-DJ-active (live DJ signs off), the orchestrator does NOT automatically reactivate. A DJ must explicitly activate via the virtual switch or the physical button. This prevents the auto-DJ from unexpectedly resuming after a DJ finishes their show.

#### Physical Button Hardware

The Arduino has a 22mm industrial mushroom head button (momentary, spring return) on D5 (`BUTTON_PIN`), debounced identically to the relay input (50ms). See [wiring.md](wiring.md) for the full wiring guide. The button uses the NO (normally open) contact: at rest D5 reads HIGH (internal pullup), and pressing the button pulls D5 LOW.

The button does NOT directly affect the Arduino's state machine. On a debounced press, the Arduino sends a `button_toggle` message to the orchestrator via the management channel ([Section 3.6.2](#362-message-types)). Over WiFi fallback, the press is reported in the next heartbeat via the `button_press_count` field ([Section 3.7](#37-http-fallback-management-polling-wifi)). The orchestrator decides whether to activate or deactivate based on its current state, and the result flows back to the Arduino via the standard ack/command mechanism.

Before the orchestrator is deployed, the button is wired and debounced but has no effect. The Arduino continues to operate in relay-only mode.

---

## 3. Protocol Reference

### 3.1 Traffic Summary Table

| # | Direction | Protocol | Endpoint / Channel | Auth | Content Type | Transport | Status |
|---|-----------|----------|-------------------|------|-------------|-----------|--------|
| 1 | ~~Arduino → AzuraCast~~ | HTTPS GET | `/api/nowplaying_static/main.json` | None (public) | JSON response | Both | **Removed** (reporter re-arch) |
| 2 | ~~Arduino → tubafrenzy~~ | HTTPS POST | `/playlists/startRadioShow` | `X-Auto-DJ-Key` | Form-encoded | Both | **Removed** (reporter re-arch) |
| 3 | ~~Arduino → tubafrenzy~~ | HTTPS POST | `/playlists/flowsheetEntryAdd` | `X-Auto-DJ-Key` | Form-encoded | Both | **Removed** (reporter re-arch) |
| 4 | ~~Arduino → tubafrenzy~~ | HTTPS POST | `/playlists/finishRadioShow` | `X-Auto-DJ-Key` | Form-encoded | Both | **Removed** (reporter re-arch) |
| 5 | Orchestrator → Backend-Service | HTTPS POST | `/flowsheet/join` | Bearer JWT | JSON | N/A (server-side) | Planned |
| 6 | Orchestrator → Backend-Service | HTTPS POST | `/flowsheet` | Bearer JWT | JSON | N/A (server-side) | Planned |
| 7 | Orchestrator → Backend-Service | HTTPS POST | `/flowsheet/end` | Bearer JWT | JSON | N/A (server-side) | Planned |
| 8 | Arduino ↔︎ AzuraCast | WSS | `/api/live/nowplaying/websocket` | None (public) | JSON frames | Ethernet | Planned |
| 9 | Arduino → NTP | UDP | `pool.ntp.org:123` | None | NTP packet | Ethernet | Planned |
| 10 | Arduino ↔︎ Mgmt Server | WSS | `/api/auto-dj/ws` | `X-Auto-DJ-Key` | JSON frames | Ethernet | Planned |
| 11 | Arduino → Mgmt Server | HTTPS POST | `/api/auto-dj/heartbeat` | `X-Auto-DJ-Key` | JSON | WiFi (fallback) | Planned |
| 12 | Arduino → Mgmt Server | HTTPS GET | `/api/auto-dj/commands` | `X-Auto-DJ-Key` | JSON response | WiFi (fallback) | Planned |
| 13 | Admin UI → Mgmt Server | HTTPS POST | `/api/auto-dj/commands` | Better Auth session | JSON | N/A | Planned |
| 14 | Admin UI → Mgmt Server | HTTPS GET | `/api/auto-dj/status` | Better Auth session | JSON response | N/A | Planned |
| 15 | Arduino → NTP | WiFi.getTime() | (internal to WiFi module) | None | NTP | WiFi | **Implemented** |
| 16 | dj-site → Orchestrator | HTTPS POST | `/api/auto-dj/activate` | Better Auth JWT | JSON | N/A | Planned |
| 17 | dj-site → Orchestrator | HTTPS POST | `/api/auto-dj/deactivate` | Better Auth JWT | JSON | N/A | Planned |
| 18 | dj-site → Orchestrator | HTTPS GET | `/api/auto-dj/status` | Better Auth JWT | JSON response | N/A | Planned |

Rows 1–4 are struck through and marked **Removed**: they described the firmware's direct AzuraCast poll and tubafrenzy writes, both deleted in the reporter re-architecture (§1). The now-playing subscription and all flowsheet writes are now the orchestrator's; §3.2–§3.4 below are retained as historical / orchestrator-contract reference.

### 3.2 Outbound HTTP: AzuraCast Now Playing

**Status**: Removed from the firmware in the reporter re-architecture (`azuracast_client.cpp` was deleted). The orchestrator now owns the AzuraCast now-playing subscription; the protocol below documents how the firmware used to poll and remains a useful reference for the orchestrator's equivalent poll.

Historically, the Arduino polled AzuraCast's static now-playing endpoint to detect track changes.

| Field | Value |
|-------|-------|
| **Method** | GET |
| **URL** | `https://remote.wxyc.org/api/nowplaying_static/main.json` |
| **Auth** | None (public endpoint) |
| **Response** | ~10 KB JSON, Nginx-cached |
| **Poll interval** | 20 seconds (`POLL_INTERVAL_MS`) |

**ArduinoJson filter document** (parses only needed fields, keeping memory under 1 KB):

```cpp
JsonDocument filter;
filter["now_playing"]["sh_id"] = true;
filter["now_playing"]["song"]["artist"] = true;
filter["now_playing"]["song"]["title"] = true;
filter["now_playing"]["song"]["album"] = true;
filter["live"]["is_live"] = true;
```

**Parsed fields**:

| JSON Path | Type | Purpose |
|-----------|------|---------|
| `now_playing.sh_id` | `int` | Song history ID. Monotonically increasing. A new value means a new track. |
| `now_playing.song.artist` | `string` | Artist name for the flowsheet entry. |
| `now_playing.song.title` | `string` | Track title for the flowsheet entry. |
| `now_playing.song.album` | `string` | Album title for the flowsheet entry. |
| `live.is_live` | `bool` | `true` when a live DJ is broadcasting (the Arduino ignores this state -- the relay contact is the primary signal). |

**Track change detection**: Compare `sh_id` to the previous value. If different, a new track is playing. The first poll after boot always triggers (previous `sh_id` is 0).

### 3.3 Outbound HTTP: tubafrenzy Flowsheet Operations

**Status**: Removed from the firmware in the reporter re-architecture (`flowsheet_client.cpp` was deleted). The firmware performs no tubafrenzy writes; the orchestrator performs all flowsheet writes against Backend-Service. The tubafrenzy protocol below is retained as historical reference only.

Historically, all tubafrenzy requests were form-encoded POSTs authenticated by the `X-Auto-DJ-Key` header. The server responds with 302 redirects on success (the servlet redirects to a JSP page, but the Arduino does not follow the redirect). [`ArduinoHttpClient`](https://github.com/arduino-libraries/ArduinoHttpClient) does not follow redirects by default, which is the desired behavior.

#### 3.3.1 Start Show

| Field | Value |
|-------|-------|
| **Method** | POST |
| **URL** | `https://www.wxyc.info/playlists/startRadioShow` |
| **Content-Type** | `application/x-www-form-urlencoded` |
| **Auth** | `X-Auto-DJ-Key: <key>` |
| **Success response** | 302 with Location header containing the new `radioShowID` |

**Request body parameters**:

| Parameter | Value | Source |
|-----------|-------|--------|
| `djID` | `"0"` | `AUTO_DJ_ID` in `config.h` |
| `djName` | `"Auto DJ"` | `AUTO_DJ_NAME` in `config.h` (URL-encoded) |
| `djHandle` | `"AutoDJ"` | `AUTO_DJ_HANDLE` in `config.h` (URL-encoded) |
| `showName` | `"Auto DJ"` | `AUTO_DJ_SHOW_NAME` in `config.h` (URL-encoded) |
| `startingHour` | epoch milliseconds | `currentHourMs()` from [`utils.cpp`](../auto-dj-arduino-switch/utils.cpp) |

**Response handling**: Parse `radioShowID` from the Location header using `parseRadioShowID()` (in `utils.cpp`). Returns -1 on failure.

#### 3.3.2 Add Flowsheet Entry

| Field | Value |
|-------|-------|
| **Method** | POST |
| **URL** | `https://www.wxyc.info/playlists/flowsheetEntryAdd` |
| **Content-Type** | `application/x-www-form-urlencoded` |
| **Auth** | `X-Auto-DJ-Key: <key>` |
| **Success response** | 302 |

**Request body parameters**:

| Parameter | Value | Source |
|-----------|-------|--------|
| `radioShowID` | integer | From `startShow()` response |
| `workingHour` | epoch milliseconds | `currentHourMs()` from `utils.cpp` |
| `artistName` | string | From AzuraCast `now_playing.song.artist` (URL-encoded) |
| `songTitle` | string | From AzuraCast `now_playing.song.title` (URL-encoded) |
| `releaseTitle` | string | From AzuraCast `now_playing.song.album` (URL-encoded) |
| `releaseType` | `"otherRelease"` | Hardcoded |
| `autoBreakpoint` | `"true"` | Tells the server to auto-insert hourly breakpoints via `FlowsheetEntryService.createEntryWithAutoBreakpoints()` |

#### 3.3.3 End Show

| Field | Value |
|-------|-------|
| **Method** | POST |
| **URL** | `https://www.wxyc.info/playlists/finishRadioShow` |
| **Content-Type** | `application/x-www-form-urlencoded` |
| **Auth** | `X-Auto-DJ-Key: <key>` |
| **Success response** | 302 |

**Request body parameters**:

| Parameter | Value | Source |
|-----------|-------|--------|
| `radioShowID` | integer | From `startShow()` response |
| `mode` | `"signoffConfirm"` | Skips the interactive JSP confirmation page |

### 3.4 Backend-Service Flowsheet Operations (via Orchestrator)

**Status**: Planned (orchestrator responsibility)

The Arduino does not communicate with Backend-Service directly. All Backend-Service flowsheet operations are performed by the [auto-dj-orchestrator](https://github.com/WXYC/auto-dj-orchestrator), which authenticates as a service identity (`auto-dj-orchestrator@services.wxyc.org`) using JWT with standard token refresh. See [Section 2.3](#23-flowsheet-write-architecture) for the rationale.

The following endpoint specifications describe the orchestrator's Backend-Service communication. They are documented here for completeness since the orchestrator implements the same logical flowsheet operations as the Arduino's tubafrenzy client. All requests are JSON POSTs authenticated by a Bearer token (JWT). Responses are 200 with JSON bodies.

#### 3.4.1 Join Show

| Field | Value |
|-------|-------|
| **Method** | POST |
| **URL** | `https://api.wxyc.org/flowsheet/join` |
| **Content-Type** | `application/json` |
| **Auth** | `Authorization: Bearer <JWT>` |
| **Success response** | 200 JSON (`Show` or `ShowDJ`) |

**Request body**:

```json
{
    "show_name": "Auto DJ"
}
```

| Field | Type | Source |
|-------|------|--------|
| `show_name` | `string` | Orchestrator configuration |

Backend-Service resolves the Auto DJ's `dj_id` server-side from the orchestrator's service identity (`auto-dj-orchestrator`). The orchestrator does not supply a `dj_id` — this eliminates client trust for identity.

**Response** (`Show` schema):

```json
{
    "id": 789,
    "primary_dj_id": 42,
    "show_name": "Auto DJ",
    "start_time": "2026-02-20T03:00:00.000Z",
    "end_time": null
}
```

The `id` field is the show identifier used for subsequent operations (equivalent to tubafrenzy's `radioShowID`).

#### 3.4.2 Add Flowsheet Entry

| Field | Value |
|-------|-------|
| **Method** | POST |
| **URL** | `https://api.wxyc.org/flowsheet` |
| **Content-Type** | `application/json` |
| **Auth** | `Authorization: Bearer <JWT>` |
| **Success response** | 200 JSON (`FlowsheetEntryResponse`) |

**Request body** (freeform song entry):

```json
{
    "artist_name": "Yo La Tengo",
    "album_title": "I Can Hear the Heart Beating as One",
    "track_title": "Autumn Sweater",
    "request_flag": false,
    "record_label": ""
}
```

| Field | Type | Required | Source |
|-------|------|----------|--------|
| `artist_name` | `string` | Yes | From AzuraCast `now_playing.song.artist` |
| `album_title` | `string` | Yes | From AzuraCast `now_playing.song.album` |
| `track_title` | `string` | Yes | From AzuraCast `now_playing.song.title` |
| `request_flag` | `boolean` | Yes | Always `false` for auto DJ |
| `record_label` | `string` | No | Empty string (not available from AzuraCast) |

Note: The `show_id` is implicit -- Backend-Service tracks the active show for each DJ via the `/flowsheet/join` state.

#### 3.4.3 End Show

| Field | Value |
|-------|-------|
| **Method** | POST |
| **URL** | `https://api.wxyc.org/flowsheet/end` |
| **Content-Type** | `application/json` |
| **Auth** | `Authorization: Bearer <JWT>` |
| **Success response** | 200 JSON (`Show` or `ShowDJ`) |

**Request body**: Empty. Backend-Service identifies the orchestrator's active show from the service identity.

#### 3.4.4 Add Breakpoint (Backend-Service only)

Unlike tubafrenzy (which auto-inserts breakpoints via `autoBreakpoint=true`), Backend-Service requires the client to explicitly POST a breakpoint entry at the top of each hour. See [Section 6.6](#66-show-lifecycle-differences) for the abstraction that normalizes this.

**Request body** (message entry with breakpoint content):

```json
{
    "message": "BREAKPOINT"
}
```

#### 3.4.5 Show Lifecycle Comparison

The full show lifecycle, showing the key protocol differences between the **historical** Arduino → tubafrenzy flow (top rect — removed in the reporter re-architecture) and the current orchestrator → Backend-Service flow:

```mermaid
sequenceDiagram
    participant Arduino
    participant TF as tubafrenzy
    participant ORCH as auto-dj-orchestrator
    participant BS as Backend-Service

    rect rgb(200, 220, 240)
    Note over Arduino,TF: Arduino → tubafrenzy (historical — removed)
    Arduino->>TF: POST /playlists/startRadioShow<br/>(form-encoded, X-Auto-DJ-Key)
    TF-->>Arduino: 302 Location: ...radioShowID=12345

    loop Each track change
        Arduino->>TF: POST /playlists/flowsheetEntryAdd<br/>(autoBreakpoint=true)
        TF-->>Arduino: 302
    end

    Arduino->>TF: POST /playlists/finishRadioShow
    TF-->>Arduino: 302
    end

    rect rgb(220, 240, 200)
    Note over ORCH,BS: Orchestrator → Backend-Service (planned)
    ORCH->>BS: POST /flowsheet/join<br/>(JSON, Bearer JWT)
    BS-->>ORCH: 200 {"id": 789, ...}

    loop Each track change
        ORCH->>BS: POST /flowsheet
        BS-->>ORCH: 200 JSON
    end

    opt Hour boundary
        ORCH->>BS: POST /flowsheet<br/>{"message": "BREAKPOINT"}
        BS-->>ORCH: 200 JSON
    end

    ORCH->>BS: POST /flowsheet/end
    BS-->>ORCH: 200 JSON
    end
```

### 3.5 Outbound UDP: NTP Time Sync

**Status**: Implemented over WiFi (`WiFi.getTime()`), planned over Ethernet (`NTPClient`)

| Field | Value |
|-------|-------|
| **Protocol** | UDP |
| **Server** | `pool.ntp.org` |
| **Port** | 123 |
| **Purpose** | UTC epoch time for flowsheet timestamps (`startingHour`, `workingHour`), heartbeat telemetry, and human-readable local time display (via `localEpoch()`) |

**WiFi transport**: `WiFi.getTime()` handles NTP internally within the WiFi module firmware. No explicit UDP required.

**Ethernet transport**: The `NTPClient` library (Fabrice Weinberg) sends NTP requests over `EthernetUDP`. API: `ntpClient.getEpochTime()`.

The `NetworkManager` exposes a unified `getTime()` method:

```cpp
unsigned long NetworkManager::getTime() {
    if (activeTransport == ETHERNET) {
        ntpClient.update();
        return ntpClient.getEpochTime();
    }
    return WiFi.getTime();  // WiFi module handles NTP internally
}
```

### 3.6 WebSocket: Management Channel

**Status**: Implemented over WiFi in `ws_protocol`, `ws_client` and `mgmt_client`. See [Section 3.6.6](#366-client-implementation). Ethernet, the HTTP fallback, error reports and the now-playing relay described below are not implemented in the firmware.

The WebSocket management channel provides real-time bidirectional communication between the Arduino and the management server. It carries heartbeats, commands, acknowledgments, now-playing relay data, and error reports.

#### 3.6.1 Connection Lifecycle

```mermaid
sequenceDiagram
    participant Arduino
    participant Server as Management Server
    participant Admin as Admin UI
    participant AZ as AzuraCast

    Note over Arduino: Boot complete,<br/>Ethernet link up

    Arduino->>Server: WebSocket upgrade<br/>(wss://server/api/auto-dj/ws)<br/>X-Auto-DJ-Key header
    Server-->>Arduino: 101 Switching Protocols

    Arduino->>AZ: WebSocket upgrade<br/>(wss://remote.wxyc.org/api/live/nowplaying/websocket)
    AZ-->>Arduino: 101 Switching Protocols
    Arduino->>AZ: {"subs": {"station:shortcode": {"recover": true}}}
    AZ-->>Arduino: Initial now_playing data (cached)

    loop Every 30s
        Arduino->>Server: {"type": "heartbeat", ...}
    end

    AZ->>Arduino: Now playing update (track change)

    Admin->>Server: POST /api/auto-dj/commands<br/>{"action": "pause"}
    Server->>Arduino: {"type": "command", "id": "x1", "action": "pause"}
    Arduino->>Server: {"type": "ack", "id": "x1", "status": "ok"}

    Note over Arduino: Ethernet cable unplugged
    Note over Arduino: Both WebSockets drop

    Arduino->>Arduino: Failover to WiFi

    loop Every 60s (short-poll fallback)
        Arduino->>Server: POST /api/auto-dj/heartbeat<br/>{..., "transport": "wifi"}
        Server-->>Arduino: 200 OK
        Arduino->>Server: GET /api/auto-dj/commands
        Server-->>Arduino: (pending commands or empty)
    end

    Note over Arduino: Ethernet cable restored
    Arduino->>Server: WebSocket upgrade (reconnect)
    Server-->>Arduino: 101 Switching Protocols
    Note over Arduino: Back to WebSocket
```

#### 3.6.2 Message Types

All WebSocket messages are JSON objects with a `type` discriminator field.

**Heartbeat** (Arduino → Server):

```json
{
    "type": "heartbeat",
    "state": "AUTO_DJ_ACTIVE",
    "transport": "ethernet",
    "uptime_s": 86402,
    "wifi_rssi": null,
    "free_ram": 524288,
    "radio_show_id": 12345,
    "last_track": {
        "artist": "Yo La Tengo",
        "title": "Autumn Sweater",
        "posted_at": 1708400000
    },
    "last_error": null,
    "firmware_version": "1.2.0",
    "config_hash": "a3f2c8",
    "loop_max_ms": 45,
    "reconnect_count": 0,
    "tracks_detected": 142,
    "tracks_posted": 140,
    "errors_since_boot": 2,
    "button_press_count": 0
}
```

| Field | Type | Description |
|-------|------|-------------|
| `type` | `"heartbeat"` | Message discriminator |
| `state` | `string` | Current state machine state (`BOOTING`, `CONNECTING_WIFI`, `IDLE`, `STARTING_SHOW`, `AUTO_DJ_ACTIVE`, `ENDING_SHOW`, `ERROR_STATE`) |
| `transport` | `string` | Active transport (`"ethernet"` or `"wifi"`) |
| `uptime_s` | `integer` | Seconds since boot |
| `wifi_rssi` | `integer \| null` | WiFi signal strength in dBm, or `null` if on Ethernet |
| `free_ram` | `integer` | Free heap bytes |
| `radio_show_id` | `integer \| null` | Active show ID, or `null` if no show is in progress |
| `last_track` | `object \| null` | Last track posted to the flowsheet |
| `last_track.artist` | `string` | Artist name |
| `last_track.title` | `string` | Track title |
| `last_track.posted_at` | `integer` | Unix timestamp of when the entry was posted |
| `last_error` | `string \| null` | Last error message, or `null` |
| `firmware_version` | `string` | Semantic version of the running firmware |
| `config_hash` | `string` | Short hash of the active runtime config (for detecting stale config) |
| `loop_max_ms` | `integer` | Maximum `loop()` duration since last heartbeat (performance metric) |
| `reconnect_count` | `integer` | Number of network reconnections since boot |
| `tracks_detected` | `integer` | Total track changes detected from AzuraCast since boot |
| `tracks_posted` | `integer` | Total entries successfully posted to the flowsheet since boot |
| `errors_since_boot` | `integer` | Total errors since boot |
| `button_press_count` | `integer` | Number of button presses since last heartbeat (WiFi fallback only; 0 if no presses) |

**Command** (Server → Arduino):

```json
{
    "type": "command",
    "id": "abc123",
    "action": "set_config",
    "key": "poll_interval_ms",
    "value": "30000"
}
```

| Field | Type | Description |
|-------|------|-------------|
| `type` | `"command"` | Message discriminator |
| `id` | `string` | Unique command ID for acknowledgment correlation |
| `action` | `string` | One of: `set_config`, `pause`, `resume`, `end_show`, `restart`, `ping` |
| `key` | `string \| undefined` | Config key (only for `set_config`) |
| `value` | `string \| undefined` | Config value (only for `set_config`) |

**Acknowledgment** (Arduino → Server):

```json
{
    "type": "ack",
    "id": "abc123",
    "status": "ok"
}
```

| Field | Type | Description |
|-------|------|-------------|
| `type` | `"ack"` | Message discriminator |
| `id` | `string` | The `id` from the command being acknowledged |
| `status` | `string` | One of: `ok`, `error`, `unknown_command` |
| `error` | `string \| undefined` | Error message (only when `status` is `"error"`) |

**Now Playing Relay** (Server → Arduino):

```json
{
    "type": "now_playing",
    "sh_id": 98765,
    "artist": "Yo La Tengo",
    "title": "Autumn Sweater",
    "album": "I Can Hear the Heart Beating as One",
    "is_live": false
}
```

| Field | Type | Description |
|-------|------|-------------|
| `type` | `"now_playing"` | Message discriminator |
| `sh_id` | `integer` | AzuraCast song history ID |
| `artist` | `string` | Artist name |
| `title` | `string` | Track title |
| `album` | `string` | Album title |
| `is_live` | `boolean` | Whether a live DJ is streaming |

This is a flat structure designed for efficient ArduinoJson parsing. If the relay architecture is used ([Appendix B](#appendix-b-azuracast-centrifugo-integration-details)), the management server extracts these fields from AzuraCast's Centrifugo feed and sends this simplified format. If the Arduino subscribes directly to Centrifugo ([Section 3.9](#39-azuracast-centrifugo-direct-websocket), recommended), this message type is not used -- the Arduino parses the Centrifugo payload itself.

**Error Report** (Arduino → Server):

```json
{
    "type": "error",
    "level": "error",
    "module": "flowsheet_client",
    "code": "HTTP_TIMEOUT",
    "message": "POST /playlists/flowsheetEntryAdd timed out after 10000ms",
    "state": "AUTO_DJ_ACTIVE",
    "uptime_s": 86402,
    "free_ram": 524288,
    "count": 3
}
```

| Field | Type | Description |
|-------|------|-------------|
| `type` | `"error"` | Message discriminator |
| `level` | `string` | One of: `warning`, `error`, `fatal` |
| `module` | `string` | Source module (e.g., `flowsheet_client`, `azuracast_client`, `network_manager`) |
| `code` | `string` | Error code (e.g., `HTTP_TIMEOUT`, `JSON_PARSE`, `WIFI_DISCONNECT`, `WS_DISCONNECT`, `TLS_HANDSHAKE`, `NTP_FAIL`) |
| `message` | `string` | Human-readable error description |
| `state` | `string` | State machine state when the error occurred |
| `uptime_s` | `integer` | Seconds since boot |
| `free_ram` | `integer` | Free heap bytes at time of error |
| `count` | `integer` | Number of times this error has occurred since last report |

Consecutive identical errors are batched on the Arduino side: `count` is incremented locally and the error report is sent periodically rather than on every occurrence. This avoids flooding the WebSocket with repeated errors (e.g., a flapping network connection). The management server can relay these to Sentry or another error tracking service, grouped by `module` and `code`.

**Button Toggle** (Arduino → Server):

```json
{
    "type": "button_toggle",
    "timestamp": 1709852100
}
```

| Field | Type | Description |
|-------|------|-------------|
| `type` | `"button_toggle"` | Message discriminator |
| `timestamp` | `integer` | Unix timestamp of the button press (from NTP) |

Sent when the physical mushroom button is pressed ([Section 2.7](#27-activation-sources)). The orchestrator responds by toggling its activation state. The ack includes the resulting state:

```json
{
    "type": "ack",
    "id": "btn_1709852100",
    "status": "ok",
    "result": { "active": true }
}
```

The `result` field is an optional extension to the `AutoDJAck` schema. It is present only in acks for `button_toggle` messages. The Arduino uses `result.active` to update local state (e.g., status LED) but does not depend on it for state machine transitions. The `id` is derived from the button press timestamp for correlation.

#### 3.6.3 Supported Commands

| Action | Parameters | Effect | Hot-reload? |
|--------|-----------|--------|-------------|
| `set_config` | `key`, `value` | Write a config parameter to KVStore | Depends on key (see below) |
| `pause` | -- | Suspend flowsheet posting; state machine stays in IDLE | Yes |
| `resume` | -- | Resume normal operation | Yes |
| `end_show` | -- | Force-end the current show | Yes |
| `restart` | -- | Software reset via `NVIC_SystemReset()` | N/A |
| `ping` | -- | Arduino sends an immediate heartbeat in response | Yes |

#### 3.6.4 Hot-Reload Behavior

| Config key | Hot-reloadable? | Notes |
|-----------|----------------|-------|
| `poll_interval_ms` | Yes | Takes effect on next poll cycle |
| `wifi_ssid` / `wifi_pass` | No | Requires restart (see below) |
| `api_key` | Yes | Takes effect on next HTTP request |
| `utc_offset` | Yes | Takes effect on next `currentHourMs()` call |
| `flowsheet_backend` | No | Obsolete (reporter model — the firmware writes no flowsheets) |

**Why `wifi_ssid` / `wifi_pass` require restart**: WiFi credentials are consumed by `WiFi.begin(ssid, password)` during the connection sequence. The WiFi module's firmware holds onto the credentials it was given at `begin()` -- updating the `RuntimeConfig` struct alone doesn't reconnect. Calling `WiFi.disconnect()` + `WiFi.begin()` with new credentials would block the `loop()` for up to 36 seconds (the Giga R1 firmware bug). A restart sequences this cleanly through the normal boot path. Since WiFi is only the fallback transport (Section 2.2), this is low-urgency.

**`flowsheet_backend`**: Obsolete under the reporter model. The firmware no longer writes flowsheets, so it has no flowsheet-backend selector. All flowsheet writes are performed by the orchestrator against Backend-Service. See [Section 2.3](#23-flowsheet-write-architecture).

#### 3.6.5 Keepalive Strategy

NAT gateways and campus firewalls kill idle TCP connections, typically after 60-300 seconds. The WebSocket must stay active:

- **Heartbeat interval (30s)** acts as an application-level keepalive. The server expects a heartbeat at least this often; absence triggers a "device offline" alert.
- **WebSocket ping/pong frames** as a transport-level keepalive. The orchestrator pings every `WS_PING_INTERVAL_MS` (15 seconds by default) and closes a connection that has not answered by the next ping. The Arduino answers each ping from `loop()`.
- **Idle timeout** on the Arduino. If nothing at all arrives for `WS_IDLE_TIMEOUT_MS` (45 seconds, three missed pings), the Arduino drops the connection and reconnects. This must stay above the ping interval. Data already waiting is read first, so a long pause in `loop()` does not count as silence.

#### 3.6.6 Client Implementation

The firmware has its own RFC 6455 client, because `ArduinoWebsockets` does not support the Giga R1 ([#57](https://github.com/WXYC/auto-dj-arduino-switch/issues/57)). `ws_protocol` is pure protocol code, `ws_client` runs it over any Arduino `Client`, and `mgmt_client` supplies the WiFi or TLS client.

- **Handshake:** sends `Host` and `X-Auto-DJ-Key`, uses a random `Sec-WebSocket-Key`, and checks `Sec-WebSocket-Accept`. It requests no extension or subprotocol and refuses a response that names one.
- **Sending:** each message is one masked text frame with a new mask from the board's hardware random number generator. Output that the network does not accept at once is sent from later `loop()` iterations.
- **Receiving:** joins fragments and accepts control frames between them. Messages are limited to 2,048 bytes.
- **Protocol violations:** close the connection with status 1002, 1003 for binary messages, 1007 for invalid UTF-8, or 1009 for messages that are too long.
- **Reconnecting:** unsent output is discarded when a connection ends, so a button press is never sent twice. A press that was lost this way must be repeated by the operator.
- **TLS:** connects by hostname with certificate checking on. `MgmtClient::setCaCertificate()` supplies a CA certificate; without one, the certificates stored on the board are used. The Giga board package does not check certificate expiry dates. A TLS handshake that stalls can block `loop()` indefinitely, because the board package retries it without a limit. TLS has not been tried on a board yet ([#43](https://github.com/WXYC/auto-dj-arduino-switch/issues/43)).

### 3.7 HTTP Fallback: Management Polling (WiFi)

**Status**: Planned (Phase 3)

When the Arduino is on WiFi (no persistent connections), the management channel degrades to HTTP short polling on a 60-second interval.

**Heartbeat** (Arduino → Server):

| Field | Value |
|-------|-------|
| **Method** | POST |
| **URL** | `https://<management-server>/api/auto-dj/heartbeat` |
| **Auth** | `X-Auto-DJ-Key: <key>` |
| **Content-Type** | `application/json` |
| **Body** | Same JSON as the WebSocket heartbeat message ([Section 3.6.2](#362-message-types)). The `button_press_count` field carries any button presses that occurred since the last heartbeat; the orchestrator toggles state if the count is odd. |
| **Response** | 200 OK |

**Command poll** (Arduino → Server):

| Field | Value |
|-------|-------|
| **Method** | GET |
| **URL** | `https://<management-server>/api/auto-dj/commands` |
| **Auth** | `X-Auto-DJ-Key: <key>` |
| **Response** | 200 JSON array of pending commands, or empty array |

The Arduino processes each command and sends acknowledgments as separate POST requests.

### 3.8 Server-Side Endpoints

| Method | Path | Purpose | Auth | Transport |
|--------|------|---------|------|-----------|
| `GET` (upgrade) | `/api/auto-dj/ws` | WebSocket management channel | `X-Auto-DJ-Key` | Ethernet primary |
| `POST` | `/api/auto-dj/heartbeat` | Heartbeat (fallback) | `X-Auto-DJ-Key` | WiFi fallback |
| `GET` | `/api/auto-dj/commands` | Command poll (fallback) | `X-Auto-DJ-Key` | WiFi fallback |
| `POST` | `/api/auto-dj/commands` | Admin enqueues a command | Better Auth session/JWT | Admin UI |
| `GET` | `/api/auto-dj/status` | Latest heartbeat + connection state | Better Auth session/JWT | Admin UI |

All Arduino-facing endpoints authenticate via the `X-Auto-DJ-Key` header. All admin-facing endpoints authenticate via Better Auth session cookies or JWT.

### 3.9 AzuraCast Centrifugo: Direct WebSocket

**Status**: Planned (Phase 2/3)

AzuraCast embeds a [Centrifugo](https://centrifugal.dev/) real-time messaging server and exposes a public WebSocket endpoint for now-playing updates. The Arduino can subscribe directly -- no relay server needed.

#### 3.9.1 Protocol

| Field | Value |
|-------|-------|
| **Endpoint** | `wss://remote.wxyc.org/api/live/nowplaying/websocket` |
| **Auth** | None (public, no token required) |
| **Transport** | Ethernet only (persistent WebSocket) |
| **Fallback** | HTTP polling ([Section 3.2](#32-outbound-http-azuracast-now-playing)) over WiFi or when WebSocket is unavailable |

**Connection sequence**:

```mermaid
sequenceDiagram
    participant Arduino
    participant AZ as "AzuraCast (Centrifugo)"

    Arduino->>AZ: WebSocket upgrade<br/>(wss://remote.wxyc.org/api/live/nowplaying/websocket)
    AZ-->>Arduino: 101 Switching Protocols

    Arduino->>AZ: {"subs": {"station:shortcode": {"recover": true}}}
    AZ-->>Arduino: {"connect": {"subs": {"station:shortcode": {"publications": [...]}}}}
    Note right of Arduino: Initial cached now-playing<br/>data received immediately

    AZ->>Arduino: {"channel": "station:shortcode", "pub": {"data": {"np": {...}}}}
    Note right of Arduino: Track change:<br/>new sh_id detected

    Note over Arduino,AZ: Connection lost

    Arduino->>AZ: WebSocket reconnect<br/>(exponential backoff: 1s, 2s, 4s, ... 60s cap)
    AZ-->>Arduino: 101 Switching Protocols
    Arduino->>AZ: {"subs": {"station:shortcode": {"recover": true}}}
    AZ-->>Arduino: Missed publications replayed
    Note right of Arduino: recover: true replays<br/>messages missed during disconnect
```

The `recover: true` flag enables Centrifugo's connection recovery -- on reconnect, the server replays messages missed during the disconnection window. The station shortcode must be verified -- see [Open Question 9](#8-open-questions).

**Relevant fields in `np`**:

| JSON Path | Type | Arduino Usage |
|-----------|------|--------------|
| `np.now_playing.sh_id` | `int` | Track change detection (same as HTTP polling) |
| `np.now_playing.song.artist` | `string` | Flowsheet entry |
| `np.now_playing.song.title` | `string` | Flowsheet entry |
| `np.now_playing.song.album` | `string` | Flowsheet entry |
| `np.live.is_live` | `bool` | Live DJ detection |

These are the same fields extracted by the HTTP polling endpoint ([Section 3.2](#32-outbound-http-azuracast-now-playing)). The ArduinoJson filter document is identical.

**Sources**: [AzuraCast Now Playing Data APIs](https://www.azuracast.com/docs/developers/now-playing-data/), [AzuraCast HPNP SSE example](https://gist.github.com/Moonbase59/d42f411e10aff6dc58694699010307aa)

#### 3.9.2 Dual-Mode Architecture

```mermaid
stateDiagram-v2
    [*] --> PollMode: Boot

    state PollMode {
        [*] --> Polling
        Polling: Arduino polls AzuraCast HTTP API<br>GET /api/nowplaying_static/main.json<br>every POLL_INTERVAL_MS (20s)
    }

    state PushMode {
        [*] --> Listening
        Listening: Arduino receives now_playing<br>via direct Centrifugo WebSocket<br>near-real-time updates
        Listening --> SafetyPoll: 60s since last push
        SafetyPoll: Arduino polls AzuraCast HTTP API<br>as a safety net
        SafetyPoll --> Listening: WebSocket message received
    }

    PollMode --> PushMode: Ethernet up +<br>WebSocket connected
    PushMode --> PollMode: WebSocket disconnected /<br>Ethernet lost
```

- **Ethernet (push mode)**: The Arduino opens a WebSocket directly to AzuraCast's Centrifugo endpoint. Track updates arrive in near-real-time. A 60-second safety-net poll to the HTTP API catches any missed messages (Centrifugo is best-effort; the HTTP endpoint is Nginx-cached and authoritative).
- **WiFi (poll mode)**: The Arduino polls the AzuraCast HTTP API on the existing `POLL_INTERVAL_MS` timer. No persistent connections (to avoid the Giga R1 crash bug). No change from current behavior.

#### 3.9.3 Why Direct (Not Relayed)

The original design (see [Appendix B](#appendix-b-azuracast-centrifugo-integration-details)) assumed the Arduino could not subscribe to Centrifugo directly, requiring the management server to act as a relay. This assumption was wrong: AzuraCast's Centrifugo endpoint uses standard WebSocket with a simple JSON subscription message and no authentication. The Arduino could connect directly with its own WebSocket client ([Section 3.6.6](#366-client-implementation)).

Direct subscription is simpler:

| | Direct (recommended) | Relay via management server |
|--|---------------------|---------------------------|
| **Dependencies** | Arduino + AzuraCast only | Arduino + management server + AzuraCast |
| **Latency** | Single hop | Two hops (Centrifugo → server → Arduino) |
| **Failure modes** | AzuraCast down | AzuraCast down OR management server down |
| **Phase dependency** | Phase 2 (Ethernet) | Phase 3 (management server) |
| **Arduino complexity** | WebSocket client + JSON parsing | Same (receives JSON either way) |

The relay architecture remains a fallback option if direct connection proves problematic (e.g., ArduinoJson memory limits on the full Centrifugo payload, or reconnection complexity). The management server can always be interposed later without changing the Arduino's internal data flow -- the `AzuraCastClient` consumes the same fields regardless of source.

#### 3.9.4 ArduinoJson Memory Considerations

The Centrifugo now-playing payload is larger than the static HTTP endpoint response (~10 KB) because it includes the full Centrifugo envelope. An ArduinoJson filter document keeps memory usage bounded:

```cpp
JsonDocument filter;
filter["connect"]["subs"]["station:*"]["publications"][0]["data"]["np"]["now_playing"]["sh_id"] = true;
filter["connect"]["subs"]["station:*"]["publications"][0]["data"]["np"]["now_playing"]["song"]["artist"] = true;
filter["connect"]["subs"]["station:*"]["publications"][0]["data"]["np"]["now_playing"]["song"]["title"] = true;
filter["connect"]["subs"]["station:*"]["publications"][0]["data"]["np"]["now_playing"]["song"]["album"] = true;
filter["connect"]["subs"]["station:*"]["publications"][0]["data"]["np"]["live"]["is_live"] = true;
// Same filter pattern for "pub" messages
```

If the Centrifugo payload exceeds ArduinoJson's practical parsing limits on the Giga R1 (~16 KB with filter), the relay approach ([Appendix B](#appendix-b-azuracast-centrifugo-integration-details)) becomes necessary -- the management server would extract the relevant fields and send a flat ~200-byte `AutoDJNowPlaying` message.

See [Appendix B](#appendix-b-azuracast-centrifugo-integration-details) for the relay alternative and detailed Centrifugo integration notes.

### 3.10 Virtual Switch API

**Status**: Planned

The orchestrator ([auto-dj-orchestrator](https://github.com/WXYC/auto-dj-orchestrator)) exposes these endpoints for [dj-site](https://github.com/WXYC/dj-site) (and any future admin UI) to control auto-DJ activation. These are separate from the device management endpoints in [Section 3.8](#38-server-side-endpoints), which are Arduino-facing. These endpoints are included in this networking spec because this document is the single source of truth for all auto-DJ network traffic, and the orchestrator README explicitly references it.

#### 3.10.1 Traffic Summary

| # | Direction | Protocol | Endpoint | Auth | Content Type | Status |
|---|-----------|----------|----------|------|-------------|--------|
| 16 | dj-site → Orchestrator | HTTPS POST | `/api/auto-dj/activate` | Better Auth JWT | JSON | Planned |
| 17 | dj-site → Orchestrator | HTTPS POST | `/api/auto-dj/deactivate` | Better Auth JWT | JSON | Planned |
| 18 | dj-site → Orchestrator | HTTPS GET | `/api/auto-dj/status` | Better Auth JWT | JSON response | Planned |

#### 3.10.2 Activate

| Field | Value |
|-------|-------|
| **Method** | POST |
| **URL** | `https://<orchestrator>/api/auto-dj/activate` |
| **Auth** | `Authorization: Bearer <JWT>` (Better Auth, `dj` role or higher) |
| **Request body** | None |
| **Response (200)** | `AutoDJStatus` JSON (see below) |

Activates the auto-DJ system. The orchestrator starts a show on Backend-Service and begins subscribing to AzuraCast for track changes.

**Error responses**:
- `409 Conflict`: Auto-DJ is already active. Response body includes the current `AutoDJStatus`.
- `409 Conflict`: A live DJ show is in progress. Auto-DJ cannot activate while a DJ is broadcasting.
- `403 Forbidden`: Insufficient permissions.

**Side effects**:
- Orchestrator calls `POST /flowsheet/join` on Backend-Service to create a show.
- Orchestrator begins subscribing to AzuraCast now-playing feed.
- If the Arduino is connected via the management channel, the orchestrator sends it a `resume` command (in case it was paused).

#### 3.10.3 Deactivate

| Field | Value |
|-------|-------|
| **Method** | POST |
| **URL** | `https://<orchestrator>/api/auto-dj/deactivate` |
| **Auth** | `Authorization: Bearer <JWT>` (Better Auth, `dj` role or higher) |
| **Request body** | None |
| **Response (200)** | `AutoDJDeactivateResponse` JSON (see below) |

Deactivates the auto-DJ system. The orchestrator ends the current show and stops writing to the flowsheet.

**Error responses**:
- `409 Conflict`: Auto-DJ is not currently active.
- `403 Forbidden`: Insufficient permissions.

**Side effects**:
- Orchestrator calls `POST /flowsheet/end` on Backend-Service.
- Orchestrator stops subscribing to AzuraCast.
- If the Arduino is connected, the orchestrator sends it a `pause` command.

#### 3.10.4 Status

| Field | Value |
|-------|-------|
| **Method** | GET |
| **URL** | `https://<orchestrator>/api/auto-dj/status` |
| **Auth** | `Authorization: Bearer <JWT>` (Better Auth, `dj` role or higher for full status) |
| **Response (200)** | `AutoDJStatus` JSON |

Returns the current auto-DJ activation state, current track, and device status.

**Response when active:**

```json
{
    "active": true,
    "activatedBy": {
        "source": "virtual_switch",
        "userId": "usr_abc123",
        "userName": "DJ Moonbeam"
    },
    "activatedAt": "2026-03-07T22:15:00Z",
    "showId": 789,
    "currentTrack": {
        "artist": "Juana Molina",
        "title": "la paradoja",
        "album": "DOGA",
        "detectedAt": "2026-03-07T23:42:18Z"
    },
    "device": {
        "online": true,
        "transport": "ethernet",
        "lastHeartbeat": "2026-03-07T23:44:30Z",
        "relayState": "auto_dj_active"
    }
}
```

**Response when inactive:**

```json
{
    "active": false,
    "lastDeactivatedAt": "2026-03-07T20:00:00Z",
    "lastDeactivatedBy": {
        "source": "relay",
        "detail": "Live DJ detected"
    },
    "device": {
        "online": true,
        "transport": "ethernet",
        "lastHeartbeat": "2026-03-07T23:44:30Z",
        "relayState": "dj_live"
    }
}
```

The `device` block is `null` if the Arduino has never connected to the orchestrator.

| Field | Type | Description |
|-------|------|-------------|
| `active` | `boolean` | Whether auto-DJ is currently active |
| `activatedBy` | `object \| undefined` | Present when active. `source` is one of `"virtual_switch"`, `"button"`, `"relay"` |
| `activatedBy.userId` | `string \| undefined` | Better Auth user ID (only for `virtual_switch` source) |
| `activatedBy.userName` | `string \| undefined` | Display name (only for `virtual_switch` source) |
| `activatedAt` | `string \| undefined` | ISO 8601 timestamp of activation |
| `showId` | `integer \| undefined` | Active flowsheet show ID |
| `currentTrack` | `object \| null` | Current track from AzuraCast, or `null` if no track detected yet |
| `lastDeactivatedAt` | `string \| undefined` | Present when inactive. ISO 8601 timestamp of last deactivation |
| `lastDeactivatedBy` | `object \| undefined` | Present when inactive. Same `source` field as `activatedBy` |
| `device` | `object \| null` | Arduino device status, or `null` if never connected |
| `device.online` | `boolean` | Whether the Arduino is currently connected (heartbeat within 60s) |
| `device.transport` | `string` | `"ethernet"` or `"wifi"` |
| `device.lastHeartbeat` | `string` | ISO 8601 timestamp of last heartbeat |
| `device.relayState` | `string` | `"auto_dj_active"` or `"dj_live"` |

---

## 4. Authentication and Credentials

### 4.1 Credential Inventory

| Credential | Stored in | Authenticates to | Rotation frequency |
|-----------|----------|------------------|-------------------|
| WiFi password (`WIFI_PASS`) | [`secrets.h`](../auto-dj-arduino-switch/secrets.h.example) (compile-time), KVStore (runtime, after Phase 1) | UNC-PSK WiFi network | Annually (UNC policy) |
| Orchestrator management-channel key (`AUTO_DJ_KEY`) | `secrets.h` (compile-time), KVStore (runtime, after Phase 1) | Orchestrator management channel (WebSocket upgrade + HTTP fallback), sent as the `X-Auto-DJ-Key` header | Manual (operator-initiated) |

Under the reporter model the firmware holds only these two credentials. The pre-re-architecture firmware also carried a tubafrenzy API key (the same `X-Auto-DJ-Key` value) for direct tubafrenzy writes; that credential and its write path have been removed. The Arduino has no Backend-Service credentials. All Backend-Service communication is delegated to the [auto-dj-orchestrator](https://github.com/WXYC/auto-dj-orchestrator), which authenticates as a service identity using JWT with standard token refresh (see [unified-auth-system.md](https://github.com/WXYC/docs/blob/main/unified-auth-system.md)).

### 4.2 tubafrenzy Authentication (historical)

**Status**: Removed from the firmware in the reporter re-architecture (`flowsheet_client.cpp` was deleted). The firmware no longer authenticates to tubafrenzy. The description below is historical: it documents how the pre-re-architecture firmware authenticated its (now-removed) tubafrenzy writes and how tubafrenzy validated the key.

Historically, the Arduino authenticated to tubafrenzy by sending the `X-Auto-DJ-Key` header with every request. The server validated this via `XYCCatalogServlet.isAutoDJRequest()`:

```java
protected boolean isAutoDJRequest(HttpServletRequest request) {
    String apiKey = getAutoDJApiKey();  // System.getenv("AUTO_DJ_API_KEY")
    if (apiKey == null || apiKey.isEmpty()) {
        return false;
    }
    String headerKey = request.getHeader("X-Auto-DJ-Key");
    if (headerKey == null) {
        return false;
    }
    return MessageDigest.isEqual(
        apiKey.getBytes(StandardCharsets.UTF_8),
        headerKey.getBytes(StandardCharsets.UTF_8)
    );
}
```

Key details:

- **Timing-safe comparison**: `MessageDigest.isEqual()` is constant-time, preventing timing attacks.
- **Server-side config**: The `AUTO_DJ_API_KEY` environment variable on the tubafrenzy server (wxyc.info) must match the value in the Arduino's `secrets.h`.
- **Bypass of IP check**: A valid `X-Auto-DJ-Key` bypasses the normal control-room IP address check in `validateControlRoomAccess()`.

### 4.3 Backend-Service Authentication (Delegated to Orchestrator)

**Status**: Planned (orchestrator responsibility)

The Arduino does not authenticate to Backend-Service directly. All Backend-Service communication is delegated to the [auto-dj-orchestrator](https://github.com/WXYC/auto-dj-orchestrator), which authenticates as a service identity (`auto-dj-orchestrator@services.wxyc.org`) using standard JWT refresh — sign in at startup, cache token, refresh before expiry.

This eliminates the PAT vs JWT conflict: the Arduino's constrained environment cannot perform JWT refresh, but the orchestrator (a server-side Node.js service) handles it naturally. Under the reporter model the Arduino's credential inventory is just the WiFi password and the orchestrator management-channel key.

#### Orchestrator service account set-up (one-time, by an admin)

1. **Create a better-auth user** for the orchestrator (email: `auto-dj-orchestrator@services.wxyc.org`, role: `auto-dj-orchestrator`). This is a service identity with scoped permissions (`flowsheet: read, write`) declared in `ServiceRoles`.

2. **Register a DJ record** via `POST /djs/register` with:
   - `dj_name`: `"Auto DJ"`
   - `is_automation`: `true`
   - Backend-Service resolves the Auto DJ's `dj_id` server-side from the service identity — the orchestrator never supplies it.

3. **Add `is_automation` to the `DJ` and `NewDJ` schemas in `api.yaml`**:
   - Type: `boolean`
   - Default: `false`
   - Purpose: Lets admin UIs filter automation DJs from human DJs without Backend-Service-specific logic. The column is part of the public schema and will propagate to all generated types.

See [unified-auth-system.md Section 8](https://github.com/WXYC/docs/blob/main/unified-auth-system.md#8-service-to-service-authentication) for the full orchestrator auth flow.

### 4.4 Management Server Auth (Arduino-Facing)

The Arduino authenticates to the management server using the same `X-Auto-DJ-Key` header used for tubafrenzy. This applies to:

- WebSocket upgrade request (`wss://server/api/auto-dj/ws`)
- HTTP fallback heartbeat (`POST /api/auto-dj/heartbeat`)
- HTTP fallback command poll (`GET /api/auto-dj/commands`)

The management server validates the key using the same timing-safe comparison pattern.

### 4.5 Management Server Auth (Admin-Facing)

Admin-facing endpoints (`POST /api/auto-dj/commands`, `GET /api/auto-dj/status`) authenticate via Better Auth session cookies or JWT. `stationManager`+ can issue operational commands (pause/resume/status); `superAdmin` is required for infrastructure operations (credential rotation, config push). See [unified-auth-system.md Section 8](https://github.com/WXYC/docs/blob/main/unified-auth-system.md#orchestrator-admin-endpoint-access-matrix) for the full access matrix.

### 4.6 Credential Rotation Protocol

With Ethernet as the primary transport, credential rotation is significantly less risky. The Ethernet connection does not use credentials that rotate externally (no WiFi password, no PSK).

#### Ethernet mitigates the chicken-and-egg problem

```mermaid
flowchart LR
    subgraph Before["WiFi-Only (old design)"]
        direction TB
        B1["UNC changes PSK"]
        B2["Arduino loses WiFi"]
        B3["No transport available"]
        B4["Device bricked"]
        B1 --> B2 --> B3 --> B4
    end

    subgraph After["Ethernet Primary (new design)"]
        direction TB
        A1["UNC changes PSK"]
        A2["WiFi fallback breaks"]
        A3["Ethernet still connected"]
        A4["Push new password<br>over WebSocket"]
        A5["WiFi fallback restored"]
        A1 --> A2 --> A3 --> A4 --> A5
    end
```

The only scenario that still requires physical access is if **both** the Ethernet jack goes dead **and** the WiFi password is stale.

#### API key rotation steps

1. Generate a new API key.
2. Update the server-side env var (e.g., `AUTO_DJ_API_KEY` on tubafrenzy) to accept **both** old and new keys temporarily.
3. Push the new key to the Arduino via `set_config` (over WebSocket or HTTP fallback).
4. After the Arduino acknowledges, remove the old key from the server.

```mermaid
sequenceDiagram
    participant Admin
    participant Server as "tubafrenzy / Mgmt Server"
    participant Arduino

    Admin->>Server: Update AUTO_DJ_API_KEY env<br/>to accept old + new
    Note over Server: Both keys valid temporarily

    Admin->>Server: POST /api/auto-dj/commands<br/>{"action": "set_config",<br/>"key": "api_key", "value": "new-key"}
    Server->>Arduino: {"type": "command",<br/>"action": "set_config",<br/>"key": "api_key", "value": "new-key"}
    Arduino->>Arduino: Write new key to KVStore
    Arduino->>Server: {"type": "ack", "status": "ok"}
    Server-->>Admin: Command acknowledged

    Admin->>Server: Remove old key from env
    Note over Server: Only new key valid
```

#### Backend-Service token rotation

Not applicable to the Arduino. The orchestrator manages its own JWT refresh cycle (sign in at startup, refresh before expiry). Credential rotation for the orchestrator's service account is handled through better-auth's standard password reset flow, not through the Arduino's management channel.

### 4.7 Credential Fallback and Recovery

The firmware keeps **both** the KVStore credential and the compile-time default. On connection failure after N attempts with the stored credential, it falls back to the compile-time default:

```cpp
// Pseudocode
if (!connectWith(kvstore.wifi_pass, MAX_ATTEMPTS)) {
    Serial.println("[WiFi] Stored credential failed, trying compiled default");
    if (!connectWith(WIFI_PASS_DEFAULT, MAX_ATTEMPTS)) {
        Serial.println("[WiFi] Both credentials failed");
    }
}
```

This ensures that a bad credential push doesn't permanently brick the WiFi fallback -- a firmware reflash with the correct default can always restore access.

### 4.8 Security Considerations

- **Transport security**: All communication is over TLS (BearSSL via `SSLClient` on Ethernet, `WiFiSSLClient` on WiFi). Credentials are encrypted in transit.
- **Storage security**: KVStore writes to flash in plaintext. An attacker with physical access to the board could read the flash. This is acceptable -- physical access to the studio already implies access to the mixing board, network, and everything else.
- **Command authentication**: Commands are authenticated by the `X-Auto-DJ-Key` header (management server and tubafrenzy). A compromised key would allow unauthorized actions. Key rotation ([Section 4.6](#46-credential-rotation-protocol)) mitigates this.
- **Command validation**: The Arduino must validate all command payloads. Reject unknown actions, enforce maximum string lengths, and never execute arbitrary code from the server.

---

## 5. wxyc-shared Type Specification

### 5.1 Current Code Generation Pipeline

The `api.yaml` file in `wxyc-shared` is the single source of truth for API types. Code generation produces:

- **TypeScript** ([`openapi-generator-cli`](https://openapi-generator.tech/) → `src/generated/models/`): consumed by Backend-Service, dj-site, management server, admin UI
- **Python** ([`datamodel-codegen`](https://github.com/koxudaxi/datamodel-code-generator) → Pydantic v2): consumed by [request-o-matic](https://github.com/WXYC/request-o-matic), [library-metadata-lookup](https://github.com/WXYC/library-metadata-lookup)
- **Swift**: consumed by [wxyc-ios-64](https://github.com/WXYC/wxyc-ios-64) (via existing code generation pipeline)
- **Kotlin**: consumed by [WXYC-Android](https://github.com/WXYC/WXYC-Android) (via existing code generation pipeline)

The [`tsup`](https://tsup.egoist.dev/) build produces independently importable entry points:

| Entry point | Import path | Contents |
|-------------|------------|----------|
| `src/index.ts` | `@wxyc/shared` | Root re-exports |
| `src/dtos/index.ts` | `@wxyc/shared/dtos` | DTOs + extensions (unions, type guards) |
| `src/auth-client/index.ts` | `@wxyc/shared/auth-client` | Auth client (React "use client") |
| `src/auth-client/auth.ts` | `@wxyc/shared/auth-client/auth` | Pure auth (server-side, no React) |
| `src/validation/index.ts` | `@wxyc/shared/validation` | Validation schemas |
| `src/test-utils/index.ts` | `@wxyc/shared/test-utils` | Test utilities |

Breaking change detection: `scripts/check-breaking-changes.js` compares the generated types against the previous version.

### 5.2 New Types for api.yaml

The following OpenAPI 3.0 schema blocks are designed to be added to `api.yaml` under `components/schemas`. They formalize the WebSocket message types from [Section 3.6.2](#362-message-types).

#### 5.2.1 WebSocket Message Envelope

```yaml
AutoDJWebSocketMessage:
  oneOf:
    - $ref: '#/components/schemas/AutoDJHeartbeat'
    - $ref: '#/components/schemas/AutoDJCommand'
    - $ref: '#/components/schemas/AutoDJAck'
    - $ref: '#/components/schemas/AutoDJNowPlaying'
    - $ref: '#/components/schemas/AutoDJErrorReport'
    - $ref: '#/components/schemas/AutoDJButtonToggle'
  discriminator:
    propertyName: type
    mapping:
      heartbeat: '#/components/schemas/AutoDJHeartbeat'
      command: '#/components/schemas/AutoDJCommand'
      ack: '#/components/schemas/AutoDJAck'
      now_playing: '#/components/schemas/AutoDJNowPlaying'
      error: '#/components/schemas/AutoDJErrorReport'
      button_toggle: '#/components/schemas/AutoDJButtonToggle'
```

#### 5.2.2 AutoDJHeartbeat

```yaml
AutoDJHeartbeat:
  type: object
  required:
    - type
    - state
    - transport
    - uptime_s
    - free_ram
    - firmware_version
    - config_hash
    - loop_max_ms
    - reconnect_count
    - tracks_detected
    - tracks_posted
    - errors_since_boot
  properties:
    type:
      type: string
      enum: [heartbeat]
    state:
      type: string
      enum: [BOOTING, CONNECTING, CONNECTED, ERROR_STATE]  # reporter firmware: connectivity states only
    transport:
      type: string
      enum: [ethernet, wifi]
    uptime_s:
      type: integer
    wifi_rssi:
      type: integer
      nullable: true
    free_ram:
      type: integer
    radio_show_id:
      type: integer
      nullable: true
    last_track:
      $ref: '#/components/schemas/AutoDJLastTrack'
    last_error:
      type: string
      nullable: true
    firmware_version:
      type: string
    config_hash:
      type: string
    loop_max_ms:
      type: integer
    reconnect_count:
      type: integer
    tracks_detected:
      type: integer
    tracks_posted:
      type: integer
    errors_since_boot:
      type: integer
    button_press_count:
      type: integer
      description: Number of button presses since last heartbeat (WiFi fallback; 0 if none)

AutoDJLastTrack:
  type: object
  required:
    - artist
    - title
    - posted_at
  properties:
    artist:
      type: string
    title:
      type: string
    posted_at:
      type: integer
      description: Unix timestamp
```

#### 5.2.3 AutoDJCommand

```yaml
AutoDJCommand:
  type: object
  required:
    - type
    - id
    - action
  properties:
    type:
      type: string
      enum: [command]
    id:
      type: string
      description: Unique command ID for ack correlation
    action:
      $ref: '#/components/schemas/AutoDJCommandAction'
    key:
      type: string
      description: Config key (only for set_config)
    value:
      type: string
      description: Config value (only for set_config)
```

#### 5.2.4 AutoDJAck

```yaml
AutoDJAck:
  type: object
  required:
    - type
    - id
    - status
  properties:
    type:
      type: string
      enum: [ack]
    id:
      type: string
      description: The id from the command being acknowledged
    status:
      type: string
      enum: [ok, error, unknown_command]
    error:
      type: string
      description: Error message (only when status is error)
    result:
      type: object
      description: Optional result data (e.g., { active: boolean } for button_toggle acks)
```

#### 5.2.5 AutoDJNowPlaying

```yaml
AutoDJNowPlaying:
  type: object
  required:
    - type
    - sh_id
    - artist
    - title
    - album
    - is_live
  properties:
    type:
      type: string
      enum: [now_playing]
    sh_id:
      type: integer
      description: AzuraCast song history ID
    artist:
      type: string
    title:
      type: string
    album:
      type: string
    is_live:
      type: boolean
      description: Whether a live DJ is streaming
```

#### 5.2.6 AutoDJErrorReport

```yaml
AutoDJErrorReport:
  type: object
  required:
    - type
    - level
    - module
    - code
    - message
    - state
    - uptime_s
    - free_ram
    - count
  properties:
    type:
      type: string
      enum: [error]
    level:
      $ref: '#/components/schemas/AutoDJErrorLevel'
    module:
      type: string
      description: Source module (e.g., flowsheet_client, azuracast_client)
    code:
      $ref: '#/components/schemas/AutoDJErrorCode'
    message:
      type: string
    state:
      type: string
      enum: [BOOTING, CONNECTING, CONNECTED, ERROR_STATE]  # reporter firmware: connectivity states only
    uptime_s:
      type: integer
    free_ram:
      type: integer
    count:
      type: integer
      description: Occurrences since last report

AutoDJErrorLevel:
  type: string
  enum: [warning, error, fatal]

AutoDJErrorCode:
  type: string
  enum:
    - HTTP_TIMEOUT
    - JSON_PARSE
    - WIFI_DISCONNECT
    - WS_DISCONNECT
    - TLS_HANDSHAKE
    - NTP_FAIL
    - KVSTORE_WRITE
    - FLOWSHEET_POST
    - AZURACAST_POLL
```

#### 5.2.7 AutoDJDeviceStatus

For the admin API -- aggregates the latest heartbeat with connection state and device identity.

```yaml
AutoDJDeviceStatus:
  type: object
  required:
    - connected
    - transport
    - last_heartbeat_at
    - firmware_version
  properties:
    connected:
      type: boolean
    transport:
      type: string
      enum: [ethernet, wifi, none]
    last_heartbeat_at:
      type: string
      format: date-time
      nullable: true
    last_heartbeat:
      $ref: '#/components/schemas/AutoDJHeartbeat'
    pending_commands:
      type: integer
      description: Number of unacknowledged commands in the queue
    firmware_version:
      type: string
    device_id:
      type: string
      description: MAC address or other unique identifier
```

#### 5.2.8 AutoDJCommandAction Enum

```yaml
AutoDJCommandAction:
  type: string
  enum:
    - set_config
    - pause
    - resume
    - end_show
    - restart
    - ping
```

#### 5.2.9 AutoDJButtonToggle

```yaml
AutoDJButtonToggle:
  type: object
  required:
    - type
    - timestamp
  properties:
    type:
      type: string
      enum: [button_toggle]
    timestamp:
      type: integer
      description: Unix timestamp of the button press (from NTP)
```

#### 5.2.10 AutoDJStatus (Virtual Switch API)

Response type for `GET /api/auto-dj/status` and `POST /api/auto-dj/activate` ([Section 3.10](#310-virtual-switch-api)).

```yaml
AutoDJStatus:
  type: object
  required:
    - active
  properties:
    active:
      type: boolean
    activatedBy:
      $ref: '#/components/schemas/AutoDJActivationSource'
    activatedAt:
      type: string
      format: date-time
    showId:
      type: integer
    currentTrack:
      $ref: '#/components/schemas/AutoDJCurrentTrack'
      nullable: true
    lastDeactivatedAt:
      type: string
      format: date-time
    lastDeactivatedBy:
      $ref: '#/components/schemas/AutoDJActivationSource'
    device:
      $ref: '#/components/schemas/AutoDJDeviceSummary'
      nullable: true

AutoDJActivationSource:
  type: object
  required:
    - source
  properties:
    source:
      type: string
      enum: [virtual_switch, button, relay]
    userId:
      type: string
      description: Better Auth user ID (only for virtual_switch source)
    userName:
      type: string
      description: Display name (only for virtual_switch source)
    detail:
      type: string
      description: Additional context (e.g., "Live DJ detected" for relay source)

AutoDJCurrentTrack:
  type: object
  required:
    - artist
    - title
    - album
    - detectedAt
  properties:
    artist:
      type: string
    title:
      type: string
    album:
      type: string
    detectedAt:
      type: string
      format: date-time

AutoDJDeviceSummary:
  type: object
  required:
    - online
    - transport
    - lastHeartbeat
    - relayState
  properties:
    online:
      type: boolean
    transport:
      type: string
      enum: [ethernet, wifi]
    lastHeartbeat:
      type: string
      format: date-time
    relayState:
      type: string
      enum: [auto_dj_active, dj_live]
```

#### 5.2.11 AutoDJDeactivateResponse

Response type for `POST /api/auto-dj/deactivate` ([Section 3.10](#310-virtual-switch-api)).

```yaml
AutoDJDeactivateResponse:
  type: object
  required:
    - active
    - deactivatedBy
    - deactivatedAt
  properties:
    active:
      type: boolean
      enum: [false]
    deactivatedBy:
      $ref: '#/components/schemas/AutoDJActivationSource'
    deactivatedAt:
      type: string
      format: date-time
```

### 5.3 TypeScript Extensions

The new schemas live in `api.yaml` as `components/schemas` and are code-generated into `src/generated/models/`. Hand-written TypeScript utilities go in a new `src/auto-dj/` directory, following the pattern of `src/dtos/extensions.ts`.

#### New files

**`src/auto-dj/extensions.ts`**:

```typescript
import type {
    AutoDJHeartbeat,
    AutoDJCommand,
    AutoDJAck,
    AutoDJNowPlaying,
    AutoDJErrorReport,
    AutoDJButtonToggle,
} from '../generated/models';

// Discriminated union of all WebSocket message types
export type AutoDJWebSocketMessage =
    | AutoDJHeartbeat
    | AutoDJCommand
    | AutoDJAck
    | AutoDJNowPlaying
    | AutoDJErrorReport
    | AutoDJButtonToggle;

// Type guards
export function isHeartbeat(msg: AutoDJWebSocketMessage): msg is AutoDJHeartbeat {
    return msg.type === 'heartbeat';
}

export function isCommand(msg: AutoDJWebSocketMessage): msg is AutoDJCommand {
    return msg.type === 'command';
}

export function isAck(msg: AutoDJWebSocketMessage): msg is AutoDJAck {
    return msg.type === 'ack';
}

export function isNowPlaying(msg: AutoDJWebSocketMessage): msg is AutoDJNowPlaying {
    return msg.type === 'now_playing';
}

export function isErrorReport(msg: AutoDJWebSocketMessage): msg is AutoDJErrorReport {
    return msg.type === 'error';
}

export function isButtonToggle(msg: AutoDJWebSocketMessage): msg is AutoDJButtonToggle {
    return msg.type === 'button_toggle';
}
```

**`src/auto-dj/index.ts`**:

```typescript
// Re-export generated schemas
export type {
    AutoDJHeartbeat,
    AutoDJCommand,
    AutoDJAck,
    AutoDJNowPlaying,
    AutoDJErrorReport,
    AutoDJButtonToggle,
    AutoDJDeviceStatus,
    AutoDJCommandAction,
    AutoDJErrorLevel,
    AutoDJErrorCode,
    AutoDJLastTrack,
    AutoDJStatus,
    AutoDJActivationSource,
    AutoDJCurrentTrack,
    AutoDJDeviceSummary,
    AutoDJDeactivateResponse,
    AutoDJWebSocketMessage as AutoDJWebSocketMessageSchema,
} from '../generated/models';

// Re-export extensions (union type + type guards)
export {
    type AutoDJWebSocketMessage,
    isHeartbeat,
    isCommand,
    isAck,
    isNowPlaying,
    isErrorReport,
    isButtonToggle,
} from './extensions';
```

**New entry point** in `tsup.config.ts`:

```typescript
// Add to the entry array:
'src/auto-dj/index.ts'
```

**New export** in `package.json`:

```json
"./auto-dj": {
    "import": "./dist/auto-dj/index.js",
    "types": "./dist/auto-dj/index.d.ts"
}
```

Consumers import via `@wxyc/shared/auto-dj`.

### 5.4 Arduino Contract

The Arduino cannot consume npm packages. ArduinoJson code must manually match the schemas defined in `api.yaml`. This is a manual contract, not an automated import.

**Rule**: If you change a schema in `api.yaml`, you must update the corresponding ArduinoJson filter documents and struct definitions in the Arduino code.

| api.yaml Schema | Arduino File | What to Update |
|----------------|-------------|----------------|
| `AutoDJHeartbeat` | `management_client.cpp` | `sendHeartbeat()` JSON construction |
| `AutoDJCommand` | `management_client.cpp` | `processCommand()` JSON parsing + filter document |
| `AutoDJAck` | `management_client.cpp` | `sendAck()` JSON construction |
| `AutoDJNowPlaying` | `management_client.cpp` | `processNowPlaying()` JSON parsing + filter document |
| `AutoDJErrorReport` | `management_client.cpp` | `sendError()` JSON construction |
| (AzuraCast response) | `azuracast_client.cpp` | `poll()` filter document: `now_playing.sh_id`, `now_playing.song.*`, `live.is_live` |
| (tubafrenzy request) | `flowsheet_client.cpp` | `startShow()`, `addEntry()`, `endShow()` form body construction |
| `FlowsheetCreateSongFreeform` | `backend_service_client.cpp` | `addEntry()` JSON body construction |

### 5.5 Consumer Matrix

| Consumer | Language | Types Used |
|----------|---------|------------|
| Orchestrator | TypeScript | All message types (`AutoDJWebSocketMessage` union), `AutoDJStatus`, `AutoDJDeactivateResponse`, `AutoDJActivationSource` |
| Management server | TypeScript | All message types (`AutoDJWebSocketMessage` union) |
| Backend-Service | TypeScript | `AutoDJDeviceStatus`, `AutoDJCommandAction` (if hosting management endpoints) |
| dj-site | TypeScript | `AutoDJStatus`, `AutoDJDeactivateResponse`, `AutoDJActivationSource`, `AutoDJCurrentTrack`, `AutoDJDeviceSummary` |
| Admin UI | TypeScript | `AutoDJDeviceStatus`, `AutoDJHeartbeat` |
| Arduino | C++ (ArduinoJson) | All message types (manual contract, not import) |
| tubafrenzy | Java | None (uses `X-Auto-DJ-Key` only; no management types) |

The `is_automation` field on `DJ`/`NewDJ` schemas will also propagate to:
- **Swift** (wxyc-ios-64) via existing code generation
- **Kotlin** (WXYC-Android) via existing code generation

A follow-up PR to each mobile app is needed to handle this field (e.g., filtering Auto DJ from DJ lists, displaying automated shows differently). See [Open Question 16](#8-open-questions).

### 5.6 AsyncAPI Consideration

OpenAPI 3.0 doesn't natively describe WebSocket protocols. The schemas are added to `api.yaml` as `components/schemas` only (no path definitions for WebSocket messages). The message direction and lifecycle are documented in prose with Mermaid sequence diagrams ([Section 3.6](#36-websocket-management-channel)).

If a formal WebSocket contract is needed later, [AsyncAPI](https://www.asyncapi.com/) 2.x can reference these same schemas. For now, the WebSocket has exactly one consumer (the Arduino), and the prose documentation is sufficient.

---

## 6. Flowsheet Client (historical)

> **This entire section is historical.** It documents the firmware's original on-device tubafrenzy flowsheet client (`flowsheet_client.cpp` / `TubafrenzyBackend`), which was **deleted** in the reporter re-architecture (§1). The current firmware writes no flowsheets; the orchestrator performs every flowsheet write against Backend-Service. The material below is retained as a record of the removed client and as reference for the orchestrator's equivalent operations.

### 6.1 Architecture (historical)

The pre-re-architecture firmware wrote to tubafrenzy only. There was no on-device dual-backend selector. Writing to Backend-Service is the responsibility of the [auto-dj-orchestrator](https://github.com/WXYC/auto-dj-orchestrator), which was built Backend-only — there is no `FLOWSHEET_BACKEND` flag (see [auto-dj-orchestrator#1](https://github.com/WXYC/auto-dj-orchestrator/issues/1)). See [Section 2.3](#23-flowsheet-write-architecture).

| Setting | Value |
|---------|-------|
| **Host** | `www.wxyc.info` |
| **Port** | `443` |
| **Auth header** | `X-Auto-DJ-Key: <key>` |
| **DJ ID** | `"0"` (string, no DJ table) |
| **Content type** | `application/x-www-form-urlencoded` |

### 6.2 tubafrenzy Client (removed)

Was implemented in `flowsheet_client.cpp` / `flowsheet_client.h`, both deleted in the reporter re-architecture. See [Section 3.3](#33-outbound-http-tubafrenzy-flowsheet-operations) for the historical protocol specification.

Three operations:

1. **`startShow(startingHourMs)`** → `int radioShowID`
   - POST form-encoded body to `/playlists/startRadioShow`
   - Parse `radioShowID` from 302 Location header
   - Return -1 on failure

2. **`addEntry(radioShowID, workingHourMs, artist, title, album)`** → `bool`
   - POST form-encoded body to `/playlists/flowsheetEntryAdd`
   - Includes `autoBreakpoint=true` (server handles hourly breakpoints)
   - Return true on 302

3. **`endShow(radioShowID)`** → `bool`
   - POST form-encoded body to `/playlists/finishRadioShow`
   - Includes `mode=signoffConfirm`
   - Return true on 302

### 6.3 Backend-Service Client (orchestrator)

The Backend-Service client is implemented in the [auto-dj-orchestrator](https://github.com/WXYC/auto-dj-orchestrator), not on the Arduino. See [Section 3.4](#34-backend-service-flowsheet-operations-via-orchestrator) for the full protocol specification.

The orchestrator implements the same four logical operations:

1. **`startShow(showName)`** → POST JSON to `/flowsheet/join` (Backend-Service resolves `dj_id` server-side)
2. **`addEntry(artist, title, album)`** → POST JSON to `/flowsheet`
3. **`endShow()`** → POST JSON to `/flowsheet/end`
4. **`addBreakpoint()`** → POST JSON to `/flowsheet` with `{ "message": "BREAKPOINT" }`

### 6.4 Request/Response Format Comparison

#### Start Show

| | tubafrenzy | Backend-Service |
|--|-----------|----------------|
| **URL** | `/playlists/startRadioShow` | `/flowsheet/join` |
| **Method** | POST | POST |
| **Content-Type** | `application/x-www-form-urlencoded` | `application/json` |
| **Auth** | `X-Auto-DJ-Key: <key>` | `Authorization: Bearer <JWT>` (orchestrator) |
| **Body** | `djID=0&djName=Auto+DJ&djHandle=AutoDJ&showName=Auto+DJ&startingHour=1708300800000` | `{"show_name": "Auto DJ"}` (orchestrator; `dj_id` resolved server-side) |
| **Success response** | 302 with Location header | 200 JSON: `{"id": 789, ...}` |
| **Show ID extraction** | Parse from Location header path | `response.id` |

#### Add Entry

| | tubafrenzy | Backend-Service |
|--|-----------|----------------|
| **URL** | `/playlists/flowsheetEntryAdd` | `/flowsheet` |
| **Method** | POST | POST |
| **Content-Type** | `application/x-www-form-urlencoded` | `application/json` |
| **Auth** | `X-Auto-DJ-Key: <key>` | `Authorization: Bearer <JWT>` (orchestrator) |
| **Body** | `radioShowID=123&workingHour=1708300800000&artistName=...&songTitle=...&releaseTitle=...&releaseType=otherRelease&autoBreakpoint=true` | `{"artist_name": "...", "album_title": "...", "track_title": "...", "request_flag": false}` |
| **Success response** | 302 | 200 JSON |

#### End Show

| | tubafrenzy | Backend-Service |
|--|-----------|----------------|
| **URL** | `/playlists/finishRadioShow` | `/flowsheet/end` |
| **Method** | POST | POST |
| **Content-Type** | `application/x-www-form-urlencoded` | `application/json` |
| **Auth** | `X-Auto-DJ-Key: <key>` | `Authorization: Bearer <JWT>` (orchestrator) |
| **Body** | `radioShowID=123&mode=signoffConfirm` | (empty; orchestrator identified by service JWT) |
| **Success response** | 302 | 200 JSON |

### 6.5 Client Architecture on Arduino

The pre-re-architecture firmware used a single `TubafrenzyBackend` implementation behind a `FlowsheetBackend` interface. Both were removed with the on-device flowsheet client; the current firmware has no flowsheet backend.

```mermaid
classDiagram
    class FlowsheetBackend {
        <<interface>>
        +startShow(showName: String) int
        +addEntry(artist: String, title: String, album: String) bool
        +endShow() bool
        +addBreakpoint() bool
    }

    class TubafrenzyBackend {
        -host: char*
        -port: int
        -apiKey: char*
        -radioShowID: int
        +startShow(showName: String) int
        +addEntry(artist: String, title: String, album: String) bool
        +endShow() bool
        +addBreakpoint() bool
    }

    class NetworkManager {
        +createClient() Client&
    }

    FlowsheetBackend <|.. TubafrenzyBackend
    TubafrenzyBackend --> NetworkManager : uses
```

The state machine code calls the `FlowsheetBackend` interface. `TubafrenzyBackend` accepts `NetworkManager&` for transport-agnostic HTTP. The `BackendServiceBackend` equivalent lives in the orchestrator (Node.js, not Arduino C++).

### 6.6 Show Lifecycle Differences

| Aspect | tubafrenzy | Backend-Service |
|--------|-----------|----------------|
| **Show ID source** | `radioShowID` from Location header redirect | `Show.id` from JSON response body |
| **Hourly breakpoints** | Server auto-inserts via `autoBreakpoint=true` | Client must explicitly POST `{ "message": "BREAKPOINT" }` |
| **DJ identity** | `djID=0` (string, no DJ table lookup) | Resolved server-side from orchestrator service identity |

The `FlowsheetBackend` interface normalizes these differences:

- **`startShow()`** returns an `int` show ID regardless of source.
- **`addBreakpoint()`** is a no-op in `TubafrenzyBackend` (the server handles it via `autoBreakpoint=true`). In `BackendServiceBackend`, it POSTs the breakpoint entry explicitly.
- The Arduino's `loop()` tracks hour boundaries and calls `addBreakpoint()` when the hour changes. This is a no-op for the tubafrenzy client (server handles breakpoints via `autoBreakpoint=true`). The orchestrator handles breakpoints explicitly when writing to Backend-Service.

### 6.7 Testing Strategy

Testing networking code requires injecting fake network responses without real connections. The same `Client&` dependency injection that enables the `NetworkManager` abstraction ([Section 7.3](#73-phase-2-ethernet-shield-integration)) also enables desktop testing with pre-loaded HTTP responses.

#### Arduino-side: FakeClient pattern

The [Phase B.1 DI refactor](https://github.com/WXYC/auto-dj-arduino-switch) introduces a `FakeClient` -- a concrete `Client` subclass that stores a pre-loaded HTTP response buffer and captures all written bytes (the request) for assertion. The real `ArduinoHttpClient` and `ArduinoJson` libraries compile on desktop against a minimal Arduino shim and parse `FakeClient` responses identically to real network responses.

Each protocol in [Section 3](#3-protocol-reference) maps to specific `FakeClient` test fixtures:

| Protocol (Section) | FakeClient Response | Key Assertions |
|--------------------|--------------------|----------------|
| AzuraCast polling (3.2) | 200 + JSON body with `sh_id`, `song.*`, `live.is_live` | Track change detection, field parsing, `isLiveDJ()` |
| tubafrenzy start show (3.3.1) | 302 + `Location: .../radioShowID=12345` | `radioShowID` extraction from Location header |
| tubafrenzy add entry (3.3.2) | 302 | Request body contains `autoBreakpoint=true`, URL-encoded fields, `X-Auto-DJ-Key` header |
| tubafrenzy end show (3.3.3) | 302 | Request body contains `mode=signoffConfirm` |
| Backend-Service join (3.4.1) | 200 + JSON `{"id": 789, ...}` | `Show.id` extraction from JSON body |
| Backend-Service add entry (3.4.2) | 200 + JSON | Request body is valid `FlowsheetCreateSongFreeform` JSON, `Authorization: Bearer` header |
| Backend-Service end show (3.4.3) | 200 + JSON | Request body contains `dj_id` |
| Backend-Service breakpoint (3.4.4) | 200 + JSON | Request body is `{"message": "BREAKPOINT"}` |
| Mgmt server heartbeat fallback (3.7) | 200 OK | Request body matches `AutoDJHeartbeat` schema |
| Mgmt server command poll (3.7) | 200 + JSON array of commands | Command parsing, ack generation |

The `FakeClient` infrastructure is built once and reused across all Arduino networking tests. Error cases (HTTP 500, malformed JSON, missing fields, timeouts) are tested by loading the appropriate bad response into `FakeClient`.

The `FlowsheetBackend` interface ([Section 6.5](#65-client-abstraction-on-arduino)) enables a second layer of testing: the state machine can be tested against a mock `FlowsheetBackend` without any HTTP parsing at all. This complements the `FakeClient` tests, which verify the HTTP layer in isolation.

#### Arduino-side: WebSocket message testing

The `ManagementClient` module ([Section 7.4](#74-phase-3-websocket-management--azuracast-direct-websocket)) serializes heartbeats, acks, and error reports, and deserializes commands and now-playing messages. These tests use a `FakeWebSocket` -- a test double that captures sent frames and plays back pre-loaded received frames, similar to how `FakeClient` works for HTTP.

| Direction | Message Type | Test Focus |
|-----------|-------------|------------|
| Arduino → Server | `AutoDJHeartbeat` | All fields populated correctly; telemetry counters increment; `config_hash` matches active config; `last_track` is null when no track has been posted |
| Arduino → Server | `AutoDJAck` | `id` matches the command `id`; `status` reflects actual outcome (`ok`, `error`, `unknown_command`); `error` field populated on failure |
| Arduino → Server | `AutoDJErrorReport` | `level`/`code`/`module` populated correctly; `count` accumulates repeat errors; `free_ram` matches actual heap query |
| Server → Arduino | `AutoDJCommand` | Unknown `action` values produce `unknown_command` ack; `set_config` writes to KVStore (mock); `pause`/`resume` update state machine; `restart` triggers reset; string length limits enforced |
| Server → Arduino | `AutoDJNowPlaying` | `sh_id` change detection (same logic as AzuraCast polling); fields populate the track data used by flowsheet posting; `is_live` flag is surfaced |

Error cases: malformed JSON frames, missing required fields, oversized messages (ArduinoJson memory limits), and connection drops mid-frame.

#### Server-side: HTTP endpoint testing

The management server and Backend-Service endpoints need their own tests, using their native frameworks.

**Backend-Service** (Jest):

| Endpoint | Test Focus |
|----------|-----------|
| `POST /flowsheet/join` | Accepts Auto DJ orchestrator service account (Bearer JWT); returns `Show` with `id`; resolves `dj_id` server-side from service identity; rejects expired or invalid tokens |
| `POST /flowsheet` | Accepts `FlowsheetCreateSongFreeform` from Auto DJ; creates `FlowsheetSongEntry` linked to active show; accepts breakpoint message entry (`{"message": "BREAKPOINT"}`) |
| `POST /flowsheet/end` | Ends the Auto DJ's active show; returns `Show` with `end_time` populated |
| `GET /djs` | `is_automation` filter: `?is_automation=false` excludes Auto DJ; `?is_automation=true` returns only Auto DJ; unfiltered returns all |

**tubafrenzy** (JUnit, existing): `isAutoDJRequest()` is already tested. No new server-side tests needed for the Arduino client refactoring -- the server's behavior doesn't change.

#### Server-side: WebSocket and management testing

The management server's WebSocket handling needs dedicated tests that exercise the same message types the Arduino produces and consumes. These are the server's analog to the Arduino's `FakeWebSocket` tests -- but from the opposite direction.

**WebSocket message handling** (Jest or Vitest):

| Scenario | Test Focus |
|----------|-----------|
| **Heartbeat ingestion** | Server receives `AutoDJHeartbeat` JSON → updates `AutoDJDeviceStatus` → last heartbeat timestamp updates → admin API reflects new status |
| **Command delivery** | Admin POSTs `{"action": "pause"}` → server enqueues `AutoDJCommand` with unique `id` → command appears on WebSocket as valid `AutoDJCommand` JSON → `pending_commands` count increments |
| **Ack processing** | Server receives `AutoDJAck` with matching `id` → command dequeued → `pending_commands` decrements → ack with `status: "error"` triggers alert/log |
| **Error report relay** | Server receives `AutoDJErrorReport` → relayed to Sentry (mock) → `level: "fatal"` triggers alert |
| **Connection lifecycle** | WebSocket upgrade with valid `X-Auto-DJ-Key` → accepted; invalid key → 401; connection drop → device status changes to `connected: false`; reconnect → status restores |
| **Stale heartbeat detection** | No heartbeat for >60s → device marked offline; heartbeat resumes → device marked online |

**AzuraCast Centrifugo WebSocket parsing** (Arduino-side, GoogleTest):

The Arduino subscribes directly to AzuraCast's Centrifugo WebSocket ([Section 3.9](#39-azuracast-centrifugo-direct-websocket)). The `AzuraCastClient` must parse both the initial `connect` response and subsequent `pub` messages. These use `FakeWebSocket` with pre-loaded Centrifugo JSON:

| Scenario | Test Focus |
|----------|-----------|
| **Initial connect** | Parse `connect.subs.station:*.publications[0].data.np` → extract `sh_id`, `artist`, `title`, `album`, `is_live` |
| **Subsequent update** | Parse `pub.data.np` → same field extraction |
| **Track change detection** | Two messages with different `sh_id` values → both trigger new track; same `sh_id` → no trigger |
| **Missing fields** | `null` song fields → graceful handling (empty strings or skip) |
| **Live DJ flag** | `live.is_live: true` → `isLiveDJ()` true |
| **Oversized payload** | Centrifugo response exceeding ArduinoJson memory budget → graceful failure, fall back to HTTP poll |

**Centrifugo relay transform** (management server, Jest or Vitest -- only if relay architecture is used, see [Appendix B](#appendix-b-azuracast-centrifugo-integration-details)):

If the direct WebSocket proves impractical and the management server relays now-playing data, the transform from the full Centrifugo payload to the flat `AutoDJNowPlaying` schema ([Section 3.6.2](#362-message-types)) needs its own tests:

| Scenario | Test Focus |
|----------|-----------|
| **Normal transform** | Full AzuraCast now-playing JSON (fixture) → extract `sh_id`, `artist`, `title`, `album`, `is_live` → output matches `AutoDJNowPlaying` schema |
| **Missing fields** | AzuraCast JSON with `null` song fields → graceful handling |
| **Relay to Arduino** | Transformed message sent on WebSocket → Arduino's `FakeWebSocket` receives valid `AutoDJNowPlaying` |

#### Shared test fixtures: wxyc-shared as the contract

The `api.yaml` schemas ([Section 5.2](#52-new-types-for-apiyaml)) serve as the contract between Arduino and server. Both sides test against the same type definitions, but from opposite directions.

**How the types flow**:

```
api.yaml (source of truth)
    |
    ├── openapi-generator-cli ──► TypeScript types ──► Management server, Backend-Service, Admin UI
    |                                                   (compile-time type checking)
    |
    ├── Type guards ([Section 5.3](#53-typescript-extensions)) ──► isHeartbeat(), isCommand(), etc.
    |                                  (runtime validation in TypeScript)
    |
    └── Manual contract ([Section 5.4](#54-arduino-contract)) ──► Arduino ArduinoJson code
                                          (human-verified against schema)
```

**Canonical JSON fixtures** for each message type should be maintained as shared test data files. Each fixture is the single source of truth for "what does a valid message of this type look like":

| Fixture | Arduino Test Uses It As | Server Test Uses It As |
|---------|------------------------|----------------------|
| `heartbeat.json` | `FakeWebSocket` outbound: assert serialized output matches | Inbound: parse and assert device status updates |
| `command.json` | `FakeWebSocket` inbound: assert parsed fields and side effects | Outbound: assert serialization matches when admin issues command |
| `ack.json` | `FakeWebSocket` outbound: assert serialized output matches | Inbound: assert command dequeue and status tracking |
| `now_playing.json` | `FakeWebSocket` inbound: assert track data extraction | Outbound: assert Centrifugo transform output matches |
| `error_report.json` | `FakeWebSocket` outbound: assert serialized output matches | Inbound: assert Sentry relay and alert logic |

In practice, the Arduino test fixtures live in `test/fixtures/` in the Arduino repo, and the server test fixtures live in the management server's test directory. They are not literally the same files (different repos, different languages), but they **must represent the same JSON shapes**. When a schema changes in `api.yaml`:

1. **TypeScript consumers** get compile errors from generated types (automatic)
2. **Arduino code** must be manually updated (see [Section 5.4](#54-arduino-contract) contract table)
3. **Test fixtures** on both sides must be updated to match the new schema
4. **Type guards** ([Section 5.3](#53-typescript-extensions)) catch runtime mismatches in TypeScript consumers

A CI check in `wxyc-shared` (`scripts/check-breaking-changes.js`) detects breaking schema changes before they reach downstream consumers.

---

## 7. Implementation Roadmap

Protocol details, message formats, and credential specs live in Sections 3-5 and are referenced by section number.

### 7.1 Phase 0: Automatic DST

**No remote infrastructure required.** Firmware-only change for human-readable local times.

**What this does NOT affect**: Flowsheet timestamps (`startingHour`, `workingHour`) are UTC epoch milliseconds and are correct year-round without any timezone logic. Breakpoint insertion works correctly because UTC hour boundaries align with Eastern hour boundaries (the offset is always a whole number of hours). `currentHourMs()` is unaffected.

**What this does affect**: Serial debug logs, heartbeat telemetry, and any future admin UI display that wants to show human-readable local times (e.g., "show started at 3:00 PM" rather than a raw epoch value).

Add `isDST(epochSeconds)` implementing the US Eastern time rule (Energy Policy Act of 2005, unchanged since 2007):

- DST begins: second Sunday of March at 2:00 AM EST
- DST ends: first Sunday of November at 2:00 AM EDT

Pure function of epoch seconds -- no network dependency, no calendar service, testable on desktop with GoogleTest.

Add `localEpoch(utcEpochSeconds)` that applies `UTC_OFFSET_SECONDS + (isDST ? 3600 : 0)` for formatting local times. `currentHourMs()` continues to operate on raw UTC.

| File | Change |
|------|--------|
| [`utils.h`](../auto-dj-arduino-switch/utils.h) / `utils.cpp` | Add `isDST()` and `localEpoch()`; `currentHourMs()` unchanged |
| `config.h` | Optionally add `DST_ENABLED` flag (default `true`) |
| `test/test_dst.cpp` | Parameterized boundary tests |

### 7.2 Phase 1: Persistent Storage

**Prerequisite for all remote configuration.** Can be developed in parallel with Phase 2.

Use `KVStore` (TDBStore on QSPI flash) for key-value persistence with wear leveling and power-loss safety.

**Keys to persist**:

| Key | Type | Purpose |
|-----|------|---------|
| `radioShowID` | `int32_t` | Recover in-progress show after power cycle |
| `wifi_ssid` | `char[64]` | Remotely updatable WiFi SSID |
| `wifi_pass` | `char[128]` | Remotely updatable WiFi password |
| `api_key` | `char[128]` | Remotely updatable tubafrenzy API key |
| `poll_interval_ms` | `uint32_t` | Remotely tunable polling interval |
| `utc_offset` | `int32_t` | Manual timezone override for human-readable display |
| `flowsheet_backend` | `uint8_t` | Reserved for future use (currently always tubafrenzy) |

**RuntimeConfig struct** (replaces scattered `#define` usage):

```cpp
struct RuntimeConfig {
    char wifiSsid[64];
    char wifiPass[128];
    char apiKey[128];
    uint32_t pollIntervalMs;
    int32_t utcOffsetSeconds;
    int32_t radioShowID;           // -1 = no active show
};
```

**Architecture**:

```mermaid
flowchart TD
    subgraph Boot["Boot Sequence"]
        KV["KVStore\n(QSPI flash)"]
        Defaults["config.h / secrets.h\n(compile-time defaults)"]
        Config["Runtime Config\n(RAM struct)"]

        KV -- "key exists?" --> Config
        Defaults -- "fallback\n(first boot)" --> KV
        KV -- "write default" --> KV
    end

    subgraph Runtime["Runtime"]
        Config --> Net["Network Manager"]
        Config --> HTTP["HTTP Clients"]
        Config --> SM["State Machine"]
    end

    subgraph Remote["Remote Update"]
        Server["Management Server"] -- "new value" --> Arduino
        Arduino -- "write to KVStore" --> KV
        Arduino -- "update RAM struct" --> Config
    end
```

At boot, the firmware reads from KVStore. If a key is missing (first boot), it falls back to the compile-time `#define` from `config.h` / `secrets.h` and writes the default to KVStore. Subsequent boots use the stored value. Remote config updates write new values to KVStore; the firmware picks them up on the next boot or immediately if the parameter is hot-reloadable ([Section 3.6.4](#364-hot-reload-behavior)).

| File | Change |
|------|--------|
| `config_store.h` / `config_store.cpp` | New module: KVStore wrapper with `load()`, `save(key)`, `reset()` |
| `config.h` | Compile-time values become defaults only |
| [`auto-dj-arduino-switch.ino`](../auto-dj-arduino-switch/auto-dj-arduino-switch.ino) | Load config at boot; pass `RuntimeConfig` to modules |
| [`wifi_manager.h`](../auto-dj-arduino-switch/wifi_manager.h) / `flowsheet_client.h` / [`azuracast_client.h`](../auto-dj-arduino-switch/azuracast_client.h) | Accept config struct instead of raw strings |

### 7.3 Phase 2: Ethernet Shield Integration

**Adds the primary network transport.** Can be developed in parallel with Phase 1.

**Hardware**: Arduino Ethernet Shield 2 (W5500, SPI). Mounts directly on the Giga R1's Mega-compatible headers.

| Pin | Function | Notes |
|-----|----------|-------|
| D10 | Ethernet CS (chip select) | Default for Ethernet Shield 2; no conflict with relay (D2) or LED (D3) |
| D11 | SPI MOSI | Shared SPI bus |
| D12 | SPI MISO | Shared SPI bus |
| D13 | SPI SCK | Shared SPI bus (also LED_BUILTIN on some boards, but not on Giga R1) |

The shield also has an SD card slot (CS on D4), which can be ignored or used for local logging.

**Software TLS**: The W5500 handles TCP but not TLS. Two options:

| Library | Approach | Tradeoffs |
|---------|----------|-----------|
| **SSLClient** (OPEnSLab-NGO) | BearSSL wrapper over any Arduino `Client` | Drop-in replacement for `WiFiSSLClient`; well-tested; needs trust anchors (root CA certs) compiled in |
| **Mbed TLS** (native) | `mbedtls_ssl_*` API directly | Already in [Mbed OS](https://os.mbed.com/mbed-os/); more flexible; lower-level API, more code to write |

`SSLClient` is the pragmatic choice. It wraps `EthernetClient` the same way `WiFiSSLClient` wraps the WiFi module's TLS:

```cpp
// WiFi transport (existing)
WiFiSSLClient ssl;
HttpClient http(ssl, host, 443);

// Ethernet transport (new, same API)
EthernetClient eth;
SSLClient ssl(eth, TAs, NUM_TAs, A0);  // TAs = trust anchors, A0 = entropy pin
HttpClient http(ssl, host, 443);
```

**Network abstraction** (`NetworkManager`):

```mermaid
classDiagram
    class NetworkManager {
        -EthernetTransport ethernet
        -WifiTransport wifi
        -Transport* active
        +setUp()
        +update()
        +isConnected() bool
        +getClient() Client&
        +getTransportName() const char*
        +getTime() unsigned long
    }

    class EthernetTransport {
        +begin() bool
        +isLinked() bool
        +createSSLClient() SSLClient
    }

    class WifiTransport {
        +begin(ssid, pass) bool
        +isConnected() bool
        +createSSLClient() WiFiSSLClient
        +getTime() unsigned long
    }

    NetworkManager --> EthernetTransport
    NetworkManager --> WifiTransport
```

**Failover**: `update()` checks the active transport; if disconnected, tries Ethernet first, then WiFi. See [Section 2.2](#22-transport-strategy-ethernet-primary-wifi-fallback).

**NTP**: See [Section 3.5](#35-outbound-udp-ntp-time-sync).

**Migrating HTTP clients**: `AzuraCastClient` and `FlowsheetClient` accept `NetworkManager&` instead of creating `WiFiSSLClient` directly:

```cpp
// Before (WiFi-only)
bool AzuraCastClient::poll() {
    WiFiSSLClient ssl;
    HttpClient http(ssl, host, port);
    // ...
}

// After (transport-agnostic)
bool AzuraCastClient::poll(NetworkManager& net) {
    Client& client = net.createClient();  // returns SSLClient or WiFiSSLClient
    HttpClient http(client, host, port);
    // ...
}
```

The per-call client creation pattern is preserved. Over Ethernet this is unnecessary (the W5500 is stable), but it maintains a uniform interface and avoids creating a separate code path per transport.

**Studio prerequisites**:

1. **Verify that the WXYC studio has a live Ethernet jack.** University buildings typically have wall jacks, but they may be deactivated. Contact UNC ITS to activate one if needed.
2. **Register the Ethernet shield's MAC address** with UNC ITS (same process as WiFi: [UNC network runbook](unc-network-runbook.md#register-the-board)). The W5500's MAC is printed on the shield or can be set in software.
3. **Confirm outbound access on port 443** from the wired VLAN. Campus wired networks sometimes have different firewall rules than WiFi.

| File | Change |
|------|--------|
| `network_manager.h` / `network_manager.cpp` | New: dual-transport manager with failover |
| `ethernet_transport.h` / `ethernet_transport.cpp` | New: W5500 + SSLClient setup |
| `wifi_manager.h` / [`wifi_manager.cpp`](../auto-dj-arduino-switch/wifi_manager.cpp) | Refactor into `wifi_transport.h/.cpp` |
| `azuracast_client.h/.cpp` | Accept `NetworkManager&` |
| `flowsheet_client.h/.cpp` | Accept `NetworkManager&` |
| `auto-dj-arduino-switch.ino` | Replace `WifiManager` with `NetworkManager` |
| `config.h` | Add `ETHERNET_CS_PIN`, `ETHERNET_MAC` defaults |

### 7.4 Phase 3: WebSocket Management + AzuraCast Direct WebSocket

**Depends on Phases 1 + 2.** Adds real-time remote visibility and control.

**Arduino-side `ManagementClient`**:

```mermaid
classDiagram
    class ManagementClient {
        -WebSocketClient wsClient
        -bool wsConnected
        -unsigned long lastHeartbeat
        +setUp(NetworkManager&)
        +update(NetworkManager&, RuntimeConfig&)
        -sendHeartbeatWS()
        -processCommandWS()
        -sendHeartbeatHTTP()
        -pollCommandsHTTP()
    }
```

`update()` checks the active transport:
- **Ethernet**: Maintain WebSocket connection. `wsClient.poll()` (non-blocking) for commands. Heartbeats every 30s.
- **WiFi**: Per-call HTTPS. POST heartbeat + GET commands every 60s.

**Protocol**: See [Section 3.6](#36-websocket-management-channel) (WebSocket), [Section 3.7](#37-http-fallback-management-polling-wifi) (HTTP fallback), [Section 3.8](#38-server-side-endpoints) (server endpoints).

**Message types**: See [Section 3.6.2](#362-message-types) and [Section 5.2](#52-new-types-for-apiyaml) (OpenAPI schemas).

**AzuraCast now-playing**: The Arduino subscribes directly to AzuraCast's Centrifugo WebSocket over Ethernet and falls back to HTTP polling over WiFi. See [Section 3.9](#39-azuracast-centrifugo-direct-websocket). This is independent of the management server -- the now-playing feed and the management channel are separate WebSocket connections.

**`loop()` integration**:

```mermaid
flowchart TD
    Loop["loop()"] --> Relay["relayMonitor.update()"]
    Relay --> Net["networkManager.update()"]
    Net --> Mgmt["managementClient.update()"]
    Mgmt --> SM["State machine<br>switch(currentState)"]
```

| Component | Change |
|-----------|--------|
| **Arduino** | New `management_client.h/.cpp` |
| **Server** | WebSocket endpoint, HTTP fallback endpoints, command queue, admin API |
| **Arduino** | WebSocket client in `ws_protocol` and `ws_client` |

### 7.5 Phase 4: Remote Credential Rotation

**Depends on Phase 3.** With Ethernet as the primary transport, the urgency is reduced -- WiFi password is only used by the fallback.

| Credential | Before (WiFi-only) | After (Ethernet primary) |
|-----------|--------------------|-----------------------|
| `wifi_pass` | **Critical.** Annual rotation bricks the device. | **Low urgency.** Only affects fallback transport. |
| `api_key` | Critical. | **Still critical.** Used for flowsheet writes and management auth. |

**Protocol**: See Sections 4.6 (rotation protocol) and 4.7 (fallback and recovery).

### 7.6 Phase 5: OTA Firmware Updates

**Depends on Phases 1 + 3.** For changes that can't be expressed as config updates. Ethernet makes this significantly more reliable: downloading a multi-hundred-KB binary over a stable wired connection is far safer than over WiFi.

```mermaid
sequenceDiagram
    participant Arduino
    participant Server as Firmware Host

    Arduino->>Server: GET /auto-dj/firmware/manifest.json
    Server-->>Arduino: {"version": "1.3.0", "url": "/.../v1.3.0.bin", "sha256": "abcd..."}

    alt version > running version
        Arduino->>Server: GET /auto-dj/firmware/v1.3.0.bin
        Server-->>Arduino: (binary stream over Ethernet)
        Note over Arduino: Stage to QSPI flash,<br/>verify SHA-256,<br/>write to boot flash
        Arduino->>Arduino: NVIC_SystemReset()
        Note over Arduino: Boots new firmware
    else up to date
        Note over Arduino: No action
    end
```

**Safeguards** (OTA is the riskiest operation -- a bad update bricks the device until physical reflash):

| Safeguard | Purpose |
|-----------|---------|
| **SHA-256 verification** | Reject corrupted or tampered binaries. Mbed OS includes `mbedtls` for this. |
| **Version check** | Never downgrade unless explicitly commanded |
| **QSPI staging** | Download to the 16 MB QSPI flash first, verify, then copy to boot flash. Avoids partial writes to the boot partition. |
| **Dual-bank boot** | The STM32H747 has two flash banks; write to the inactive bank and swap on success (if supported by the Mbed OS bootloader) |
| **Watchdog timer** | If the new firmware crashes in a boot loop, the watchdog resets to the previous bank after N failures |
| **Manual trigger** | OTA is initiated by a `check_update` command, not automatically |
| **Rollback command** | A `rollback_firmware` command reverts to the previous version |
| **Ethernet preferred** | OTA downloads only proceed over Ethernet. Downloading a large binary over the unstable WiFi stack is too risky. If only WiFi is available, the `check_update` command returns an error suggesting the operator restore Ethernet first. |

**Prerequisites**: Phase 1 (persistent storage for firmware version and boot state), Phase 3 (management channel for triggering update checks), and a CI pipeline that builds and publishes `.bin` artifacts on tagged releases.

**Complexity note**: This phase is the most complex and is explicitly deferred. It requires understanding the Giga R1's bootloader and dual-bank flash layout, implementing a streaming HTTP download with QSPI flash write, SHA-256 verification, a watchdog timer, and CI changes. Hardware research ([Open Question 7](#8-open-questions)) must be completed before this phase can be scoped concretely.

### 7.7 Phase Summary

Phases 1 and 2 are independent and can be developed in parallel. Phase 3 depends on both. Phases 4 and 5 build on Phase 3.

```mermaid
gantt
    title Implementation Phases
    dateFormat YYYY-MM-DD
    axisFormat %b %Y

    section Phase 0
    Automatic DST                          :p0, 2026-03-01, 14d

    section Phase 1
    KVStore integration                    :p1a, after p0, 14d
    RuntimeConfig struct refactor          :p1b, after p0, 14d
    Persist radioShowID                    :p1c, after p1a, 7d

    section Phase 2
    Ethernet shield hardware setup         :p2a, after p0, 7d
    Software TLS (SSLClient)               :p2b, after p2a, 7d
    NetworkManager + failover              :p2c, after p2b, 14d
    NTP over Ethernet                      :p2d, after p2c, 7d
    Migrate HTTP clients                   :p2e, after p2c, 7d
    AzuraCast direct WebSocket             :p2f, after p2e, 7d

    section wxyc-shared + Backend-Service
    Auto DJ schemas in api.yaml            :ws1, after p2e, 7d
    is_automation column + DJ record       :bs1, after ws1, 3d
    Service account auth                   :bs2, after bs1, 7d

    section Arduino Dual-Backend
    FlowsheetBackend abstraction           :db1, after p2e, 14d
    Backend-Service client                 :db2, after db1, 7d

    section Phase 3
    Management server endpoints            :p3a, after p2e, 21d
    WebSocket management client            :p3b, after p2e, 14d
    HTTP short-poll fallback               :p3c, after p3b, 7d
    Admin UI / dashboard                   :p3d, after p3a, 14d
    Pause/resume + force end show          :p3e, after p3c, 7d

    section Phase 4
    Credential rotation protocol           :p4a, after p3e, 14d
    Credential fallback logic              :p4b, after p4a, 7d

    section Phase 5
    OTA research + bootloader analysis     :p5a, after p4b, 14d
    OTA implementation                     :p5b, after p5a, 28d
    CI binary publishing                   :p5c, after p5a, 7d
```

```mermaid
flowchart LR
    P0["Phase 0<br>Automatic DST"] --> P1["Phase 1<br>Persistent Storage"]
    P0 --> P2["Phase 2<br>Ethernet Shield"]
    P1 --> P3["Phase 3<br>WebSocket Mgmt"]
    P2 --> P3
    P2 --> WS["wxyc-shared<br>Auto DJ schemas"]
    WS --> BS["Backend-Service<br>is_automation + service auth"]
    BS --> ORCH["Orchestrator<br>Backend-Service client"]
    P3 --> P4["Phase 4<br>Credential Rotation"]
    P3 --> P5["Phase 5<br>OTA Updates"]
```

| Phase | Outcome | Depends on |
|-------|---------|-----------|
| **0: Automatic DST** | Human-readable local times in logs and telemetry (flowsheet timestamps are already correct as UTC epoch) | Nothing |
| **1: Persistent Storage** | Survive power cycles; runtime config struct replaces `#define` soup | Phase 0 (should land first, but no hard dependency) |
| **2: Ethernet Shield** | Stable primary transport; WiFi becomes fallback; network abstraction layer | Phase 0 (should land first, but no hard dependency) |
| **wxyc-shared schemas** | Auto DJ types in `api.yaml`; `@wxyc/shared/auto-dj` entry point | Phase 2 (needs network abstraction for dual-backend) |
| **Backend-Service setup** | `is_automation` column, Auto DJ DJ record, orchestrator service account auth | wxyc-shared schemas |
| **Orchestrator Backend-Service client** | Orchestrator flowsheet write pipeline (JWT auth, dual-backend targeting) | Backend-Service setup |
| **3: WebSocket Management** | Real-time remote visibility and control | Phases 1 + 2 |
| **4: Credential Rotation** | Remotely update credentials without reflashing | Phase 3 |
| **5: OTA Updates** | Remotely deploy new firmware over Ethernet | Phases 1 + 3 |

---

## 8. Open Questions

1. **Studio Ethernet jack:** Is there a live Ethernet jack in the WXYC studio? If not, request activation from UNC ITS. Hard prerequisite for Phase 2.

2. **Ethernet VLAN firewall rules:** Does the wired campus VLAN allow persistent outbound TCP on port 443? Does it have longer NAT idle timeouts than UNC-PSK WiFi? Affects WebSocket viability.

3. **Server choice:** With WebSocket in the picture, Backend-Service (Express/Node.js) is a more natural fit than tubafrenzy (Java 8/Tomcat). Alternatively, a standalone lightweight service (Hono or Fastify on Railway) could host just the management endpoints. See [Appendix A](#appendix-a-server-choice-analysis).

4. **Admin UI scope:** A full dashboard, or just an API that station managers can query via `curl` / a simple status page? Initial implementation should be minimal.

5. **Heartbeat storage:** How long to retain heartbeat history? A rolling window (e.g., 7 days) is sufficient for debugging.

6. **KVStore vs. LittleFS:** Mbed OS offers both. KVStore is simpler (flat key-value), LittleFS is a full filesystem. KVStore is sufficient unless Phase 5 needs a filesystem for QSPI staging.

7. **Giga R1 OTA bootloader support:** Does the Arduino Mbed OS GIGA board package support dual-bank booting and safe firmware swaps? Hardware research needed before Phase 5.

8. **SSLClient trust anchors:** BearSSL requires compiled-in root CA certificates. Which CAs sign the certs for `remote.wxyc.org`, `www.wxyc.info`, and the management server?

### New questions

9. **Centrifugo channel name:** The channel format is `station:<shortcode>` where the shortcode is the station's URL-safe identifier in AzuraCast ([source](https://www.azuracast.com/docs/developers/now-playing-data/)). For WXYC this is likely `station:main` or `station:wxyc` -- verify by inspecting the AzuraCast admin panel or the station's shortcode in the API response at `/api/stations`. **Partially resolved**: format confirmed, exact shortcode needs verification.

10. ~~**Centrifugo authentication:**~~ **Resolved.** The now-playing WebSocket endpoint (`/api/live/nowplaying/websocket`) is public -- no authentication token is required ([source](https://www.azuracast.com/docs/developers/now-playing-data/)). The Arduino subscribes by sending `{"subs": {"station:<shortcode>": {}}}` after connecting. This eliminates the need for the management server as a relay for the now-playing feed. See [Section 3.9](#39-azuracast-centrifugo-direct-websocket).

11. **Centrifugo reconnection:** The Arduino must handle WebSocket reconnection itself (`WsClient` does not reconnect by itself). Implement exponential backoff in the `AzuraCastClient` -- e.g., 1s, 2s, 4s, 8s, capped at 60s. During reconnection, fall back to HTTP polling. The `recover: true` subscription flag tells Centrifugo to replay missed messages on reconnect ([source](https://gist.github.com/Moonbase59/d42f411e10aff6dc58694699010307aa)).

12. **Backend-Service `show_id` tracking:** Does Backend-Service track the active show per DJ internally (so the orchestrator doesn't need to pass `show_id` on every `POST /flowsheet` call), or does the orchestrator need to include it? The current `api.yaml` schema for `FlowsheetCreateSongFreeform` does not include `show_id`, which suggests the server tracks it.

13. ~~**Backend-Service `autoBreakpoint` equivalent**~~: **Resolved.** Backend-Service supports `entry_type: 'breakpoint'` (type code 8, "hour marker") but has no automatic insertion like tubafrenzy's `autoBreakpoint=true`. When targeting Backend-Service, the orchestrator must explicitly POST a breakpoint entry at the top of each hour. [Section 6.6](#66-show-lifecycle-differences) documents this.

14. ~~**wxyc-shared entry point**~~: **Decided** -- new entry point `@wxyc/shared/auto-dj`. Keeps import footprint small for consumers that don't need Auto DJ types. Requires a new entry in `tsup.config.ts` and `package.json` exports.

15. ~~**AsyncAPI**~~: **Decided** -- OpenAPI component schemas only. Protocol direction and lifecycle documented in prose with Mermaid sequence diagrams ([Section 3.6](#36-websocket-management-channel)). No AsyncAPI spec needed.

16. **`is_automation` flag in mobile apps:** The `is_automation` column on `DJ`/`NewDJ` in `api.yaml` will propagate to Swift (wxyc-ios-64) and Kotlin (WXYC-Android) via existing code generation. A follow-up PR to each mobile app is needed to handle this field (e.g., filtering Auto DJ from DJ lists). Track as a separate task.

17. **Button debounce edge:** Should the `ButtonMonitor` trigger on the falling edge (button pressed, D5 goes LOW) or the rising edge (button released, D5 goes HIGH)? Triggering on press feels more responsive, but triggering on release prevents accidental double-fires if the button bounces differently than the relay. The relay triggers on stable state rather than edges. Decision should be made during `ButtonMonitor` implementation and validated with the specific mushroom head button hardware.

18. **Orchestrator URL for dj-site:** The orchestrator is a standalone service on Railway, separate from Backend-Service. dj-site needs a new environment variable (e.g., `NEXT_PUBLIC_ORCHESTRATOR_URL` or equivalent for the build tool in use) to route virtual switch API calls to the orchestrator. The exact env var prefix depends on dj-site's build tool (Vite uses `VITE_`, Next.js uses `NEXT_PUBLIC_`).

---

## Appendix A: Server Choice Analysis

| | tubafrenzy | Backend-Service | Standalone (Hono/Fastify) |
|--|-----------|----------------|--------------------------|
| **WebSocket support** | Possible via Tomcat 9's JSR 356, but no existing WebSocket usage | Native with `ws` package; Express is already async | Native; lightweight |
| **Auth** | `X-Auto-DJ-Key` already checked | Better Auth for admin; can add API key check for Arduino | Needs its own auth |
| **Centrifugo client** | Java client exists (`centrifuge-java`) | `centrifuge-js` works in Node.js | `centrifuge-js` works in Node.js |
| **Pro** | Already the Arduino's primary target | Actively maintained; modern stack; WebSocket is natural fit | Decoupled; independently deployable |
| **Con** | Legacy Java 8; WebSocket in a JSP app is awkward | Arduino would need a second server dependency | Another service to deploy and maintain |
| **Deployment** | Kattare shared hosting (limited) | EC2 (existing) | Railway (easy, but another bill) |

**Conclusion**: Backend-Service is the strongest candidate. WebSocket is idiomatic in Node.js, Better Auth provides admin authentication, and the service is already deployed on EC2 with CI/CD. A standalone service on Railway is a reasonable alternative if the management concern should remain decoupled from the flowsheet API.

## Appendix B: AzuraCast Centrifugo Integration Details

AzuraCast embeds [Centrifugo](https://centrifugal.dev/) for real-time updates. It exposes two public endpoints for now-playing data ([source](https://www.azuracast.com/docs/developers/now-playing-data/)):

| Protocol | Endpoint | Direction |
|----------|---------|-----------|
| **WebSocket** | `wss://<host>/api/live/nowplaying/websocket` | Bidirectional (subscribe + receive) |
| **SSE** | `https://<host>/api/live/nowplaying/sse?cf_connect=<JSON>` | Server → client only |

The Arduino uses the WebSocket endpoint ([Section 3.9](#39-azuracast-centrifugo-direct-websocket)). SSE is not suitable for Arduino (no `EventSource` API).

### Protocol Details

**Subscription format** ([source](https://www.azuracast.com/docs/developers/now-playing-data/)):

```json
{"subs": {"station:<shortcode>": {"recover": true}}}
```

The `recover: true` flag enables Centrifugo's [history recovery](https://centrifugal.dev/docs/server/history_and_recovery) -- on reconnect, the server replays messages missed during the disconnection window.

**Initial data on connect**: Centrifugo sends cached publications immediately on subscription. The `connect` message includes the current now-playing state, so the Arduino has accurate data from the moment of connection -- no need to wait for the next track change or make a separate HTTP request ([source](https://gist.github.com/Moonbase59/d42f411e10aff6dc58694699010307aa)).

**Channel naming**: The channel format is `station:<shortcode>` where the shortcode is the station's URL-safe identifier in AzuraCast. For WXYC, this needs to be verified by inspecting the AzuraCast admin panel or querying `/api/stations` (see [Open Question 9](#8-open-questions)).

**Authentication**: The now-playing WebSocket endpoint is public. No JWT token, API key, or other authentication is required.

**Centrifugo version note**: AzuraCast updated to Centrifugo v5 in early 2024, which changed the SSE/WebSocket message format. The current format sends initial cached publications in the `connect` response. Older AzuraCast installations may use a different format. The examples in this document and in [Section 3.9](#39-azuracast-centrifugo-direct-websocket) reflect the current (post-2024) format.

### Relay Alternative

If the direct WebSocket connection ([Section 3.9](#39-azuracast-centrifugo-direct-websocket)) proves impractical -- for example, if the Centrifugo payload exceeds ArduinoJson's memory budget, or if reconnection logic is too complex for the Arduino -- the management server can act as a relay:

1. Management server subscribes to `station:<shortcode>` using `centrifuge-js` (works in Node.js) or a [Go/Python Centrifugo client](https://centrifugal.dev/docs/transports/client_api).
2. Management server extracts `sh_id`, `artist`, `title`, `album`, `is_live` from the full payload.
3. Management server sends a flat `AutoDJNowPlaying` message (~200 bytes) to the Arduino over the management WebSocket ([Section 3.6.2](#362-message-types)).

This adds a dependency on the management server (Phase 3) and an extra network hop, but guarantees a small, predictable payload for the Arduino to parse. The decision between direct and relay can be deferred until Phase 2 implementation, when the actual Centrifugo payload size from `remote.wxyc.org` can be measured.

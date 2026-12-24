# Wiring Guide

## Hardware

- **Board:** Arduino Giga R1 WiFi
- **Relay:** Dry contact from mixing board AUX channel
- **Button:** Industrial 22mm mushroom head, momentary (spring return), 1NO+1NC, in control station enclosure
- **LED:** Standard LED + 220 ohm resistor (optional status indicator)

## Pin Assignments

| Pin | Function | Mode | Wiring |
|-----|----------|------|--------|
| D2 | Relay contact input | `INPUT_PULLUP` | Relay terminal -> D2, other terminal -> GND |
| D3 | Status LED | `OUTPUT` | D3 -> 220 ohm -> LED anode, cathode -> GND |
| D5 | Manual toggle button | `INPUT_PULLUP` | Button NO terminal -> D5, common terminal -> GND |
| GND | Common ground | -- | Shared with relay, button, and LED |

## Wiring Diagrams

**These drawings have not been tested on hardware.** Pin numbers match [`config.h`](../auto-dj-arduino-switch/config.h), and header positions follow [Arduino's Giga R1 pinout](https://docs.arduino.cc/resources/pinouts/ABX00063-full-pinout.pdf). If a pin changes, update the drawings too.

### Before you start

- Disconnect USB and power.
- Attach the external WiFi antenna. Arduino's pinout says WiFi does not work without it.
- Confirm which mixing board terminals carry the AUX relay contact, and that they are a dry (voltage-free) contact. Neither has been checked. Never connect a voltage to D2 or D5.

### Hookup

![Hookup diagram: Arduino, five-position connector, button, status LED and mixing board relay](diagrams/hookup.svg)

### Schematic

![Schematic: button on D5 and relay on D2 switch to ground, D3 drives the LED through 220 ohms](diagrams/schematic.svg)

### Connector and harness

![Connector positions and the wire at each one](diagrams/connector.svg)

| Position | Signal | Wire | Connects to |
|----------|--------|------|-------------|
| 1 | GND | Black | Splice to relay, LED and button |
| 2 | D2 | White | Relay Terminal A |
| 3 | D3 | Green | 220 ohm resistor, then LED |
| 4 | +5V | None | Reserved, leave empty |
| 5 | D5 | Blue | Button NO contact |

The five-position connector is proposed. The [enclosure specification](enclosure-specification.md), its OpenSCAD files and its parts list still describe a four-position connector with no place for the button. Before printing, they need a wider opening and bracket, a five-position plug and receptacle, and separate header pins in place of the single 1x4 housing, because the header sockets used are not next to each other.

## How It Works

The mixing board has an AUX relay contact that reflects whether the AUX channel is enabled:

- **Relay open** (D2 reads HIGH via internal pullup): AUX is enabled, a live DJ is broadcasting.
- **Relay closed** (D2 reads LOW, pulled to GND): AUX is disabled, auto DJ is active.

The status LED shows whether auto DJ is active:
- **Connected to the orchestrator:** the LED follows the state the orchestrator reports.
- **Not connected:** the LED follows the relay, on when closed and off when open.

## Manual Toggle Button

A 22mm industrial mushroom head button (momentary, spring return) in a control station enclosure box provides a physical toggle for the auto-DJ system. Pressing the button sends a toggle command to the orchestrator via the management channel. The orchestrator decides whether to activate or deactivate based on its current state.

The button uses the NO (normally open) contact. At rest, D5 reads HIGH (internal pullup). When pressed, the contact closes and D5 reads LOW (pulled to GND). The `ButtonMonitor` class detects this transition using the same 50ms debounce pattern as the relay.

The button does NOT directly control the Arduino's state machine. All activation logic lives in the orchestrator. Before the orchestrator is deployed, the button is wired and debounced but has no effect -- the Arduino continues to operate in relay-only mode.

**Pin choice:** D5 is used because D4 is the Ethernet Shield Rev2's SD card chip select (the shield's PCB connects D4 to the SD card slot even when unused). D10-D13 are reserved for the Ethernet Shield SPI bus.

## Debouncing

Both the relay and the button use 50ms software debounce. The pin state must remain stable for 50ms before a state change is registered. The relay debounce is in `relay_monitor.cpp`; the button debounce follows the same pattern in `button_monitor.cpp`.

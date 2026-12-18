# Crow Alarm Panel - ESPHome Custom Component

ESPHome custom component for integrating Crow/Arrowhead alarm panels with Home Assistant.

## Features

- **Auto-created diagnostics**: Panel hardware, firmware, ready, mains power, battery state, alarm bus connected
- **Optional YAML**: zones, armed state, ACP, buttons
- **Full Alarm Control Panel Entity**: Expose a Home Assistant alarm panel while keeping button/switch entities
- **Keypad Bus Logging**: `on_message` trigger exposes raw bus frames
- **Output State**: Switch entities reflect output states (read-only today)
- **Keypress/Arm/Disarm Buttons**: Sends keypad keypress sequences to arm away/stay or disarm
- **Interrupt-Driven**: ISR-based clocked serial decoding

## Credits

This repo builds on the work done by [jesserockz](https://github.com/jesserockz/esphome-components/tree/main/components/crow_alarm_panel). 
I have added the transmission code, but the bulk of the work is thanks to them.

## Installation

### Method 1: External Components (Recommended)

See [here](https://esphome.io/components/external_components/) for the full reference on external components

Add to your ESPHome YAML configuration:

```yaml
external_components:
  - source: github://yourusername/esphome-crow-alarm@main
    components: [ crow_alarm_panel ]
```

### Method 2: Local Components

1. Clone this repository:
   ```bash
   cd /config  # Your ESPHome config directory
   git clone https://github.com/yourusername/esphome-crow-alarm.git
   ```

2. Reference in your YAML:
   ```yaml
   external_components:
     - source:
         type: local
         path: esphome-crow-alarm
       components: [ crow_alarm_panel ]
   ```

## Configuration

### Basic Setup

```yaml
crow_alarm_panel:
  id: alarm_panel
  clock_pin: 32
  data_pin: 33
  address: 0               # keypad address the ESP uses when it sends keypresses

  keypads:                 # optional: names for keypads in the logs
    - name: "Main Keypad"
      address: 0

  # Optional: on_message runs for every frame (type, data) if you want your own automation.

alarm_control_panel:
  - platform: crow_alarm_panel
    name: "Crow Alarm"
    code: !secret alarm_code      # only used when requires_code: false
    requires_code: true           # default: HA must send the code to disarm (the panel checks it)
    requires_code_to_arm: false
    trigger_outputs: [1, 2]       # optional: siren outputs; on while armed = TRIGGERED

binary_sensor:
  - platform: crow_alarm_panel
    type: zone
    zone: 1
    name: "Front Door"
    device_class: door
    include_bypass_sensor: true   # default true: adds "<name> Bypassed"

  - platform: crow_alarm_panel    # read-only panel output (siren, PGM)
    type: output
    output: 1
    name: "Siren"

text_sensor:
  - platform: crow_alarm_panel
    type: armed_state
    name: "Alarm Status"
```

### Alarm panel states

| State | When |
|-------|------|
| Disarmed / Armed away | Panel `0x11` frame (`00.00` / `01.00`) |
| Arming | Panel `0x11` `00.01` (exit delay), or right after an arm request from HA |
| Disarming | After a disarm request unless Triggered is still active |
| Pending | A zone reports "alarmed" while armed (entry delay) |
| Triggered | A configured siren output is active while armed, in either report order |

- The last disarmed/armed state is saved to flash and restored on boot (the panel only sends its arm state when it changes).
- Zone activity never changes the arm state (PIRs move while armed Stay).
- Away and Stay can retry twice, 350 ms apart, only if the bus was busy or synchronization failed before any bit went out. No attempt starts after 1.5 seconds. Partial sends and missing confirmations never cause an automatic resend.
- The 20-second confirmation timeout discards any remaining keypad sequence and restores the most recent panel report. A genuine Arming report can outlast the request. Local cancellation cannot undo keys the physical panel has received.
- A disarm request cancels a pending unsent arm. Physical keypad activity, missing clock or dropped frames cancel pending sends. Disarm keys are spaced 500 ms apart and expire if blocked for another 500 ms.
- Armed Stay is not decoded yet: the `0x11` payload for Stay is logged as "Armed state unknown".

### One device per zone (sub-devices)

Put a zone on its own Home Assistant device with ESPHome's `devices:`; its Bypassed sensor follows it and is named just "Bypassed".

```yaml
esphome:
  devices:
    - id: dev_hall_pir
      name: Hall PIR
      relation: via            # separate sensor reached through this ESP (ESPHome 2026.11+)

binary_sensor:
  - platform: crow_alarm_panel
    type: zone
    zone: 2
    device_id: dev_hall_pir
    name: "Motion"
    device_class: motion
```

### Auto-created entities

Created without YAML: Panel hardware, Panel firmware, Panel ready, Mains power (problem class: ON = AC failed),
Battery state (battery class: ON = low), Alarm bus connected. They stay unknown until the panel reports them.

Two read-only text entities are also created automatically.

- **Panel clock** displays weekday, day-month-year and time including seconds from the panel's own clock every 15 seconds. It follows the panel even if its date is incorrect. Invalid calendar or time values are discarded.
- **Keypad MEM display** shows the most recent recognized MEM report. Current faults appear separately from historical events, which have a slot and an estimated time where available. The only confirmed fault-screen layouts are No current faults and AC-fuse-O/P Fail. Other layouts are marked unrecognized. The sensor shows MEM closed on exit.

Both sensors wait for panel traffic. Neither sends keypad commands, reads arbitrary LCD text or changes the clock. Stale values are marked after a minute without a new report. Use the dedicated mains and battery sensors for ongoing power status.

### Buttons (optional)

`type: arm_away`, `arm_stay`, `disarm` (with `code:`) send keypad keypresses. The alarm panel entity does the same, so most setups do not need them.

## Hardware Setup

### Wiring

Connect your ESP32 to the alarm panel keypad bus:

- **Clock Pin (GPIO18)**: Connect to alarm panel clock line through a 5v <-> 3.3v level shifter
- **Data Pin (GPIO19)**: Connect to alarm panel data line through the level shifter
- **Ground**: Common ground between ESP32 and alarm panel
- **Power**: The arrowhead esl panel uses 13v for its power line. You can use a buck converter to step this down to 5v to make it useable by the esp32.

### Recommended Hardware

- ESP32 development board
- Bidirectional Logic level converter
- Buck converter

## Known Limitations

- Sending (arm/disarm keypresses) worked on the original author's panel but is untested on the Elite-S here.
- The ESP shares keypad address 0 with the real keypad; a different address made the keypad reset (cause unknown).
- Output switches are read-only; `set_output` is not implemented.
- Armed Stay remains undecoded. Historical timestamps are estimates. Some recorded LCD labels disagree with their assigned slots.

## Protocol

- Clock-synchronous serial, ~1.2 kHz, data sampled on the clock's falling edge, LSB first.
- HDLC-style framing: `0x7E` flags, and a `0` bit inserted after five `1` bits inside a frame
  (removed on receive, added on send).
- Frame = type byte + payload; the receiver drops the closing flag.

### Logging

Every frame is logged by the component in plain words with its raw hex at the end, e.g.
`Panel status: AC ok, battery ok, ready [00.00.C1.00.00]`. Frames that repeat (outputs, zones,
status, panel info, keypad state) log at DEBUG only when their content changes and at VERBOSE
otherwise; the clock logs hourly. Unknown frame types log as `Unknown frame type 0x.., not decoded yet`
so they can be studied later. Keypress digits are never logged.

### Message types

| Type | Meaning | Handling |
|------|---------|----------|
| 0x10 | Panel status: byte1 bit1 = AC fail, bit0 = battery low; byte2 `C1` ready / `C0` not ready | Entities |
| 0x11 | Arm state: `00.01` arming, `01.00` armed away, `00.00` disarmed | Alarm panel |
| 0x12 | Zones: data[1] triggered, data[2] alarmed, data[3] bypassed (bit = zone) | Zone entities |
| 0x14 | Beep / buzzer command to a keypad | Log |
| 0x15 | Keypad state: normal / installer / programming | Log |
| 0x16–0x18 | Programming values shown on the keypad | Log |
| 0x19 | Entry/exit delay setting | Log |
| 0x1E | Chime on/off reply (data[3]) | Log |
| 0x20 | Event log entry while scrolling MEM (see below) | Keypad MEM display and log |
| 0x23 | Panel info: hardware (BE16 bytes 1–2, e.g. v908), firmware (bytes 3–4) | Entities |
| 0x50 | Output bitmask (bit = output) | Output entities |
| 0x54 | Panel clock every 15 s: day of week (1 = Sun), minutes since midnight (BE16), seconds, day, month, year — e.g. `07.01.1B.0F.0C.0C.1A` = Sat 04:43:15 12-12-2026 | Panel clock and hourly log |
| 0xA0 | Keypad left the event log | Log |
| 0xA1 | Keypress (keypad → panel; also what the ESP sends) | Log (key names only, digits masked) |
| 0xA9 | Keypad asks for an event log entry (data[1] = slot) | Log |

### Event log (`0x20`) codes

The payload contains the slot at index 1 and event code at index 2. The current-fault screen has no event time. For history, bytes 3–4 appear to start with 11 bits of minutes since midnight in big-endian order. The remaining date fields in bytes 5–6 are provisional. Seconds are omitted.

| Code | Event |
|------|-------|
| `6E` / `6F` | AC power failed / restored |
| `4E` / `4F` | Battery low / OK |
| `2B` | Armed by button |
| `5C` | Opened (disarmed) by user |
| `70` | Current-faults screen; byte 4 = fault bits (`02` = AC fuse / output fail) |
| `19`, `1A` | Seen, not identified |

### Crow keypad key bytes (`0xA1`)

| Button | Byte |
|--------|------|
| 0–9 | `0x00`–`0x09` |
| ARM / STAY | `0x0D` / `0x0E` (unconfirmed on Elite-S) |
| PROGRAM / ENTER | `0x10` / `0x11` |
| CHIME / MEM / CONTROL | `0x14` / `0x15` / `0x16` |
| A / B (Crow LCD keypad) | probably `0x23` / `0x24` |
| PANIC | `0x20` on Crow Runner (MadDoct), unconfirmed here |

### Sending

The ESP acts as a keypad: it sends `7E A1 <keypad addr> <key> 7E FE`. There is no known
"direct command" on this bus — the panel only accepts keypresses from keypads; direct
control is done by the panel's RS232 serial board with Crow's Upload/Download software
(a separate, undocumented protocol). Before sending, the line must have shown at least
10 idle `1` bits (HDLC idle), the same rule as the working Crow Runner interface
[MadDoct/ESP-CrowAlarmInterface](https://github.com/MadDoct/ESP-CrowAlarmInterface),
which uses the same `A1 00 <key>` frame.

Outputs can be switched by keypresses too, if the installer enabled it for that output
(P34E option 7 and P83E): hold CONTROL 2 s, press the output number, then ENTER.

## Development

### Local Development Setup

Follow the esphome development guide to set up a local environment. You can use this to test that your code compiles.
I then set up the custom component on my regular esphome install via git and pulled it in that to test on a live device.

## Troubleshooting

### Component Not Found

If ESPHome can't find the component:
- Check the `external_components` path is correct
- Verify the component name is `crow_alarm_panel`
- Try adding `refresh: 0s` to always fetch latest version

### No Data Received

If no messages are received from the alarm panel:
- Verify wiring (clock and data pins)
- Check ground connection
- Ensure keypad address is correct

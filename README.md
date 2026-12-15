# Crow Alarm Panel - ESPHome Custom Component

ESPHome custom component for integrating Crow/Arrowhead alarm panels with Home Assistant.

## Features

- **Auto-created diagnostics**: Panel hardware, firmware, ready, mains power, battery state, alarm bus connected (no YAML)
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

## Configuration and protocol

See [`crow_alarm_panel/README.md`](crow_alarm_panel/README.md) for configuration, alarm states, sub-devices and the decoded bus protocol.

#pragma once

#include <map>

#include "crow_alarm_panel_zone_binary_sensor.h"
#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/switch/switch.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/core/component.h"
#include "esphome/core/hal.h"
#include "esphome/components/alarm_control_panel/alarm_control_panel.h"
#include "esphome/components/alarm_control_panel/alarm_control_panel_state.h"

#include <bitset>
#include <string>
#include <vector>

namespace esphome {
namespace crow_alarm_panel {

// ESPHome 2026.11 removed the std::string format_hex_pretty() helper.
// Own copy so logging works on every ESPHome version.
inline std::string hex_pretty(const std::vector<uint8_t> &data) {
  static const char HEX_CHARS[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(data.size() * 3);
  for (size_t i = 0; i < data.size(); i++) {
    if (i)
      out += '.';
    out += HEX_CHARS[data[i] >> 4];
    out += HEX_CHARS[data[i] & 0x0F];
  }
  return out;
}

// 0x10 panel status (payload after address byte):
//   byte1 bitfield: bit1 = AC mains fail, bit0 = battery low
//     (0x00 ok, 0x02 AC lost, 0x03 AC lost + batt low, 0x01 AC back / batt still low).
//   byte2: 0xC1=ready, 0xC0=not ready (zone open). C2/C3 flicker with zones.
// The bus is HDLC-style: 0x7E flags and a 0 bit stuffed after five 1s (removed in the ISR).
static const uint8_t PANEL_STATUS = 0x10;    // panel status — byte1 AC power, byte2 ready (C1/C0)
static const uint8_t ARMED_STATE = 0x11;     // armed_away, arming, disarmed, pending
static const uint8_t ZONE_STATE = 0x12;      // zone triggered / alarmed / bypassed bitmasks
static const uint8_t KEYPAD_COMMAND = 0x14;  // panel -> keypad: beep / buzzer command
static const uint8_t KEYPAD_STATE = 0x15;    // normal, installer, programming mode

static const uint8_t SETTING_VALUE = 0x16;   // for locking LEDs
static const uint8_t SETTING_VALUE2 = 0x17;  // for flashing LEDs < 255
static const uint8_t SETTING_VALUE3 = 0x18;  // for flashing LEDs > 255

static const uint8_t RESPONSE_TIME = 0x19;  // entry/exit delay setting (minutes BE16)
static const uint8_t MEMORY_EVENT = 0x20;   // MEM log broadcast (panel → bus)
// MEM 0x70 shows current faults. Other codes can carry an estimated event time in bytes 3-6.
static const uint8_t CHIME_STATUS = 0x1E;    // chime on/off reply: data[3] 01 = on, 00 = off
static const uint8_t MEMORY_EXIT = 0xA0;     // keypad left the event log (MEM) display
static const uint8_t MEMORY_DISPLAY = 0xA9;  // keypad asks for an event log entry: data[1] = slot

static const uint8_t OUTPUT_STATE = 0x50;  // PGM/output relay bitmask
// 0x54 panel clock, every 15 s: DOW.MM_hi.MM_lo.SS.DD.MO.YY
//   data[0] = day of week (1 = Sunday ... 7 = Saturday), data[1..2] = minutes since midnight (BE16),
//   data[3] = seconds, data[4..6] = day, month, year (2000+). Example 07.01.1B.0F.0C.0C.1A = Sat 04:43:15 12-12-2026.
static const uint8_t PANEL_CLOCK = 0x54;
// 0x23 panel info — stable on Elite-S v908.3: 00.03.8C.02.01.00.23.03
//   bytes 1-2 BE16 → hardware (0x038C=908). PCB sticker reads V908.3; bus reports v908 only.
//   byte 7 is always 0x03 on valid frames (protocol tail) — may or may not be the ".3" revision.
//   bytes 3-4 published as firmware v2.1 (field guess, not protocol-confirmed).
static const uint8_t PANEL_INFO = 0x23;  // hardware/firmware version
static const uint8_t BOUNDARY = 0x7E;    // frame delimiter between bus packets
// static const uint8_t KEYPRESS = 0xD1; // This is from upstream, but doesn't get sent by arrowhead panels that I can
// see
static const uint8_t KEYPRESS = 0xA1;      // keypad button press (keypad → panel)
static const uint8_t MEMORY_CLEAR = 0xD2;  // memory log cleared
static const uint8_t PACKET_COMPLETE_MARKER =
    0xFE;  // This gets added after the boundary for keypad packets - signaling end of packet?

// Keys 0 - 9 are 0-9
static const uint8_t KEY_MEMORY = 11;
static const uint8_t KEY_BYPASS = 15;
static const uint8_t KEY_PROGRAM = 16;
static const uint8_t KEY_ENTER = 17;
static const uint8_t KEY_STAY = 0x0E;  // Untested
static const uint8_t KEY_ARM = 0x0D;

static const uint8_t BUFFER_LENGTH = 20;
static const uint8_t MAX_ZONES = 8;    // 0x12 masks are one byte each
static const uint8_t MAX_OUTPUTS = 8;  // 0x50 mask is one byte

static const char *KEYS[18] = {"0", "1",     "2",      "3",       "4",   "5",    "6",      "7",       "8",
                               "9", "PANIC", "MEMORY", "CONTROL", "ARM", "STAY", "BYPASS", "PROGRAM", "ENTER"};

struct CrowAlarmPanelMessage {
  uint8_t type;
  uint8_t data_buffer[BUFFER_LENGTH];
  uint8_t data_len;
};

struct CrowAlarmPanelKeypad {
  std::string name;
  uint8_t address;
};

// static const CrowAlarmPanelKeypad UNKNOWN_KEYPAD{
//   .address = 0xFF,
//   .name = "Unknown"
// };

class CrowAlarmPanelStore {
 public:
  void setup(InternalGPIOPin *clock_pin, InternalGPIOPin *data_pin);
  static void interrupt(CrowAlarmPanelStore *arg);

  static const uint8_t FRAME_QUEUE_SIZE = 8;  // frames often arrive back to back (e.g. 0x54 then 0x23)

  uint8_t buffer[BUFFER_LENGTH];
  // Single-producer (ISR) / single-consumer (loop) ring of finished frames.
  uint8_t frames_[FRAME_QUEUE_SIZE][BUFFER_LENGTH];
  uint8_t frame_lengths_[FRAME_QUEUE_SIZE];
  volatile uint8_t frame_head_{0};  // written by ISR
  volatile uint8_t frame_tail_{0};  // written by loop
  volatile uint32_t frames_dropped_{0};

  volatile bool data{false};
  volatile uint32_t last_clock_time_{0};         // Track last clock edge
  volatile uint32_t last_transmission_time_{0};  // Track last TX completion
  uint32_t prev_falling_edge_time_us_{0};        // Track last falling edge for glitch filtering

  volatile bool inside_{false};
  // Consecutive 1 bits seen on the line (any frame state). HDLC idle = steady 1s, so a long run
  // means nobody is sending. Same rule as the working Crow Runner interface (MadDoct): >= 10.
  volatile uint8_t idle_ones_{0};
  static const uint8_t IDLE_ONES_REQUIRED = 10;

 protected:
  ISRInternalGPIOPin clock_pin_;
  ISRInternalGPIOPin data_pin_;
  uint8_t num_bits_{0};
  uint8_t boundary_buffer_{0};
  uint8_t ones_{0};  // consecutive 1 bits, for HDLC un-stuffing

 public:
  static const uint32_t BUS_IDLE_TIMEOUT_US = 5000;                // 5ms idle = bus free
  static const uint32_t PANEL_BUS_CONNECTED_TIMEOUT_US = 2000000;  // 2s without clock = disconnected
  static const uint32_t MIN_TX_INTERVAL_MS = 50;                   // Min 50ms between TX
  /**
   * Minimum interval between falling edges to avoid glitches. The clock runs at ~1.2kHz,
   * so we expect ~833μs between edges. Setting this to 700μs filters out most glitches while
   * still allowing normal operation.
   */
  static const uint32_t MIN_FALLING_EDGE_INTERVAL_US = 700;  // Min 700μs between falling edges
  static const uint32_t TX_START_TIMEOUT_US =
      20000;  // 20 ms per sync edge (3 waits stay far below the 300 ms interrupt WDT)
  static const uint32_t TX_BIT_TIMEOUT_US = 10000;  // 10ms between bits
};

struct CrowAlarmPanelZone {
  CrowAlarmPanelZoneBinarySensor *motion_binary_sensor;
  binary_sensor::BinarySensor *bypass_binary_sensor;
  uint8_t zone;
};

struct CrowAlarmPanelOutput {
  binary_sensor::BinarySensor *binary_sensor{nullptr};
  switch_::Switch *the_switch{nullptr};
  uint8_t number;
};

class CrowAlarmControlPanel;

class CrowAlarmPanel : public Component {
 public:
  void setup() override;
  void dump_config() override;
  void loop() override;

  void set_output(uint8_t output, bool state);

  void set_clock_pin(InternalGPIOPin *clock) { this->clock_pin_ = clock; }
  void set_data_pin(InternalGPIOPin *data) { this->data_pin_ = data; }
  void set_keypad_address(uint8_t address) { this->keypad_address_ = address; }
  void add_keypad(const std::string &name, uint8_t address) {
    this->keypads_.push_back(std::move(CrowAlarmPanelKeypad{
        .name = name,
        .address = address,
    }));
  }

  void register_zone(CrowAlarmPanelZoneBinarySensor *binary_sensor, uint8_t zone) {
    for (auto &z : this->zones_) {
      if (z.zone == zone) {
        z.motion_binary_sensor = binary_sensor;
        return;
      }
    }
    this->zones_.push_back(CrowAlarmPanelZone{
        .motion_binary_sensor = binary_sensor,
        .bypass_binary_sensor = nullptr,
        .zone = zone,
    });
  }
  void register_zone_bypass(binary_sensor::BinarySensor *binary_sensor, uint8_t zone) {
    for (auto &z : this->zones_) {
      if (z.zone == zone) {
        z.bypass_binary_sensor = binary_sensor;
        return;
      }
    }
    this->zones_.push_back(CrowAlarmPanelZone{
        .motion_binary_sensor = nullptr,
        .bypass_binary_sensor = binary_sensor,
        .zone = zone,
    });
  }

  void register_armed_state(text_sensor::TextSensor *armed_state_sensor) { this->armed_state_ = armed_state_sensor; }
  void register_panel_ready(binary_sensor::BinarySensor *sensor) { this->panel_ready_ = sensor; }
  /// Mains fault (ON = AC failed) when 0x10 byte1 bit1 is set (0x02|0x03); clears on 0x00 or 0x01.
  void register_mains_power(binary_sensor::BinarySensor *sensor) { this->mains_power_ = sensor; }
  /// Battery low when 0x10 byte1 bit0 is set (0x01|0x03); clears on 0x00 or 0x02.
  void register_battery_state(binary_sensor::BinarySensor *sensor) { this->battery_state_ = sensor; }
  /// ON when clock edges seen within PANEL_BUS_CONNECTED_TIMEOUT_US (panel bus alive / ESP wired).
  void register_panel_bus_connected(binary_sensor::BinarySensor *sensor) { this->panel_bus_connected_ = sensor; }
  void register_panel_clock(text_sensor::TextSensor *sensor) { this->panel_clock_ = sensor; }
  void register_mem_display(text_sensor::TextSensor *sensor) { this->mem_display_ = sensor; }
  void register_hardware_version(text_sensor::TextSensor *sensor) { this->hardware_version_ = sensor; }
  void register_firmware_version(text_sensor::TextSensor *sensor) { this->firmware_version_ = sensor; }
  void register_output_binary_sensor(binary_sensor::BinarySensor *sensor, uint8_t output_number) {
    for (auto &output : this->outputs_) {
      if (output.number == output_number) {
        output.binary_sensor = sensor;
        return;
      }
    }
    this->outputs_.push_back(CrowAlarmPanelOutput{
        .binary_sensor = sensor,
        .the_switch = nullptr,
        .number = output_number,
    });
  }
  void register_output_switch(switch_::Switch *output_switch, uint8_t output_number) {
    for (auto &output : this->outputs_) {
      if (output.number == output_number) {
        output.the_switch = output_switch;
        return;
      }
    }
    this->outputs_.push_back(CrowAlarmPanelOutput{
        .binary_sensor = nullptr,
        .the_switch = output_switch,
        .number = output_number,
    });
  }
  void register_alarm_control_panel(CrowAlarmControlPanel *acp) { this->alarm_control_panel_ = acp; }
  void update_status_text(alarm_control_panel::AlarmControlPanelState state);
  void set_trigger_outputs_mask(uint8_t mask) { this->trigger_outputs_mask_ = mask; }

  /// Return true when the request was accepted (queued/sent), false when refused.
  bool arm_away();
  bool arm_stay();
  bool disarm(const std::string &code);
  bool is_disarm_in_progress() const { return this->request_ == Request::DISARM; }
  bool is_arm_in_progress() const { return this->request_ == Request::ARM; }
  bool is_armed() const;

  Trigger<uint8_t, std::vector<uint8_t>> *get_on_message_trigger() const { return this->on_message_trigger_; }

  bool send_packet(uint8_t type, const std::vector<uint8_t> &data);

  bool keypress(uint8_t key);

 protected:
  void handle_frame_(uint8_t type, const std::vector<uint8_t> &data);
  void publish_armed_state_(const char *text, alarm_control_panel::AlarmControlPanelState acp_state);
  void publish_text_sensor_if_changed_(text_sensor::TextSensor *sensor, std::string *last_state,
                                       const std::string &state);
  void update_panel_bus_connected_();
  CrowAlarmPanelKeypad find_keypad_(uint8_t address);
  bool is_bus_idle_();

  enum class Request : uint8_t { NONE, ARM, DISARM };
  enum class TxResult : uint8_t { NOT_STARTED, INCOMPLETE, SENT };
  bool arm_(uint8_t key);
  bool try_arm_();
  bool arm_window_closed_() const;
  TxResult transmit_(uint8_t type, const std::vector<uint8_t> &data);
  uint8_t pending_arm_key_{0};
  uint8_t arm_attempts_{0};
  uint32_t last_arm_attempt_ms_{0};
  bool clock_present_() const;
  bool request_expired_() const;
  void clear_request_();
  void cancel_request_(const char *reason);
  void service_request_();
  TxResult send_packet_blocking_(const std::vector<uint8_t> &packet);
  bool wait_for_clock_edge_(bool wait_for_high, uint32_t timeout_us);
  Request request_{Request::NONE};
  uint32_t request_started_ms_{0};
  uint32_t last_keypress_sent_ms_{0};
  std::vector<uint8_t> keypress_queue_;

  CrowAlarmPanelStore store_;
  InternalGPIOPin *clock_pin_{nullptr};
  InternalGPIOPin *data_pin_{nullptr};
  uint8_t keypad_address_{0};
  uint32_t frames_dropped_logged_{0};
  // Last payload per frame type: repeating frames log at DEBUG only when they change.
  std::map<uint8_t, std::vector<uint8_t>> last_frame_;
  uint32_t last_clock_log_ms_{0};
  bool clock_logged_{false};
  text_sensor::TextSensor *panel_clock_{nullptr};
  text_sensor::TextSensor *mem_display_{nullptr};
  uint32_t last_clock_ms_{0};
  uint32_t last_mem_ms_{0};
  bool clock_fresh_{false};
  bool mem_open_{false};
  void update_display_age_();
  void handle_mem_display_(const std::vector<uint8_t> &data);
  bool frame_changed_(uint8_t type, const std::vector<uint8_t> &data);
  text_sensor::TextSensor *armed_state_{nullptr};
  binary_sensor::BinarySensor *panel_ready_{nullptr};
  binary_sensor::BinarySensor *mains_power_{nullptr};
  binary_sensor::BinarySensor *battery_state_{nullptr};
  binary_sensor::BinarySensor *panel_bus_connected_{nullptr};
  bool panel_bus_connected_published_{false};
  bool panel_bus_connected_known_{false};
  text_sensor::TextSensor *hardware_version_{nullptr};
  text_sensor::TextSensor *firmware_version_{nullptr};
  std::string last_hardware_state_;
  std::string last_firmware_state_;
  std::string last_armed_state_;
  CrowAlarmControlPanel *alarm_control_panel_{nullptr};
  uint8_t trigger_outputs_mask_{0};
  Trigger<uint8_t, std::vector<uint8_t>> *on_message_trigger_{new Trigger<uint8_t, std::vector<uint8_t>>()};

  std::vector<CrowAlarmPanelZone> zones_;
  std::vector<CrowAlarmPanelKeypad> keypads_;
  std::vector<CrowAlarmPanelOutput> outputs_;
};

class CrowAlarmControlPanel : public alarm_control_panel::AlarmControlPanel, public Component {
 public:
  void setup() override;
  void dump_config() override;

  // State reported by the panel. Disarmed/armed states are saved to flash and
  // restored on boot (like ESPHome's template alarm panel), since the panel only
  // sends its armed state when it changes.
  void publish_panel_state(alarm_control_panel::AlarmControlPanelState state);
  // Siren outputs changed: armed + siren on = TRIGGERED; siren off = back to armed.
  void set_siren_active(bool active);
  void refresh_state();
  uint32_t get_supported_features() const override {
    return alarm_control_panel::ACP_FEAT_ARM_AWAY | alarm_control_panel::ACP_FEAT_ARM_HOME;
  }
  bool get_requires_code() const override { return this->requires_code_; }
  bool get_requires_code_to_arm() const override { return this->requires_code_to_arm_; }

  void set_parent(CrowAlarmPanel *parent) { this->parent_ = parent; }
  void set_code(const std::string &code) { this->code_ = code; }
  void set_requires_code(bool requires_code) { this->requires_code_ = requires_code; }
  void set_requires_code_to_arm(bool requires_code_to_arm) { this->requires_code_to_arm_ = requires_code_to_arm; }

 protected:
  void control(const alarm_control_panel::AlarmControlPanelCall &call) override;

  CrowAlarmPanel *parent_{nullptr};
  std::string code_;
  bool requires_code_{true};
  bool requires_code_to_arm_{false};
  // Last disarmed/armed state the panel confirmed.
  alarm_control_panel::AlarmControlPanelState stable_state_{alarm_control_panel::ACP_STATE_DISARMED};
  bool siren_active_{false};
  alarm_control_panel::AlarmControlPanelState reported_state_{alarm_control_panel::ACP_STATE_DISARMED};
};

}  // namespace crow_alarm_panel
}  // namespace esphome

#include "crow_alarm_panel.h"
#include "esphome/core/alloc_helpers.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

namespace esphome {
namespace crow_alarm_panel {

static const char *const TAG = "crow_alarm_panel";
static constexpr uint32_t REQUEST_TIMEOUT_MS = 20000;
static constexpr uint32_t ARM_RETRY_WINDOW_MS = 1500;
static constexpr uint32_t ARM_RETRY_SPACING_MS = 350;
static constexpr uint8_t ARM_MAX_ATTEMPTS = 3;
static constexpr uint32_t KEY_INTERVAL_MS = 500;
static constexpr uint32_t KEY_GRACE_MS = 500;

// Name for a key code without revealing digits (digits are user codes).
static std::string key_name(uint8_t key) {
  if (key <= 9)
    return "digit";
  switch (key) {
    case 0x10:
      return "PROGRAM";
    case 0x11:
      return "ENTER";
    case 0x15:
      return "MEM";
    case 0x16:
      return "CONTROL";
    default:
      break;
  }
  if (key < sizeof(KEYS) / sizeof(KEYS[0]))
    return KEYS[key];
  char buf[8];
  snprintf(buf, sizeof(buf), "0x%02X", key);
  return buf;
}

static bool panel_info_frame_valid_(const std::vector<uint8_t> &data) {
  if (data.size() < 8) {
    return false;
  }
  if (data[6] != 0x23 || data[7] != 0x03) {
    return false;
  }
  return true;
}

static bool panel_info_values_sane_(int hw_rev, int fw_major, int fw_minor) {
  if (hw_rev < 100 || hw_rev > 9999) {
    return false;
  }
  if (fw_major < 0 || fw_major > 20) {
    return false;
  }
  if (fw_minor < 0 || fw_minor > 99) {
    return false;
  }
  return true;
}

void CrowAlarmPanelStore::setup(InternalGPIOPin *clock_pin, InternalGPIOPin *data_pin) {
  clock_pin->setup();
  data_pin->setup();
  this->clock_pin_ = clock_pin->to_isr();
  this->data_pin_ = data_pin->to_isr();
  memset(this->buffer, 0, sizeof(this->buffer));
  memset(this->frames_, 0, sizeof(this->frames_));
  memset(this->frame_lengths_, 0, sizeof(this->frame_lengths_));
  this->frame_head_ = 0;
  this->frame_tail_ = 0;
  this->num_bits_ = 0;
  this->boundary_buffer_ = 0;
  clock_pin->attach_interrupt(CrowAlarmPanelStore::interrupt, this, gpio::INTERRUPT_FALLING_EDGE);
}

// Event codes from the panel's event log (0x20). Pairs differ in bit 0 (0 = fault, 1 = restore).
// Decoded from LCD-annotated MEM scrolls; 0x19/0x1A are seen but not yet identified.
static const char *memory_event_name(uint8_t code) {
  switch (code) {
    case 0x2B:
      return "Armed by button";
    case 0x4E:
      return "Battery low";
    case 0x4F:
      return "Battery OK";
    case 0x5C:
      return "Opened (disarmed) by user";
    case 0x6E:
      return "AC power failed";
    case 0x6F:
      return "AC power restored";
    default:
      return "unknown";
  }
}

// The panel year is an offset from 2000. Validate before indexing the table.
static bool valid_date(unsigned year, unsigned month, unsigned day) {
  static constexpr uint8_t LENGTHS[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (year > 99 || month < 1 || month > 12 || day == 0)
    return false;
  const unsigned leap_day = month == 2 && year % 4 == 0;
  return day <= LENGTHS[month - 1] + leap_day;
}

static std::string binary_indices(uint8_t byte) {
  std::string str;
  for (uint8_t i = 0; i < 8; i++) {
    if ((byte >> i) & 0x01) {
      if (str.length() > 0) {
        str += ",";
      }
      str += to_string(i + 1);
    }
  }
  return str;
}

void IRAM_ATTR HOT CrowAlarmPanelStore::interrupt(CrowAlarmPanelStore *arg) {
  uint32_t now = micros();
  arg->last_clock_time_ = now;  // Track last clock edge for bus idle detection

  // Clock glitch filtering - ignore edges that are too close together
  if (now - arg->prev_falling_edge_time_us_ < MIN_FALLING_EDGE_INTERVAL_US) {
    return;  // Glitch detected, ignore this edge
  }
  arg->prev_falling_edge_time_us_ = now;

  // Handle receive mode
  bool data_bit = arg->data_pin_.digital_read();
  if (!data_bit) {
    arg->idle_ones_ = 0;
  } else if (arg->idle_ones_ < 255) {
    arg->idle_ones_ = arg->idle_ones_ + 1;
  }

  if (!arg->data && data_bit)
    return;

  arg->data = true;

  // Check for boundary
  arg->boundary_buffer_ = (uint8_t) ((arg->boundary_buffer_ << 1) | data_bit);

  if (arg->inside_) {
    // HDLC bit-stuffing: the sender inserts a 0 after five consecutive 1s so data never
    // looks like the 0x7E flag. Drop that 0, otherwise every later bit in the frame is
    // shifted (e.g. 0x9F read as 0x1F, 0x0C.0C.1A read as 0x18.18.34).
    // A flag ends with six 1s then 0, so ones_ is 6 there and the flag is not affected.
    if (!data_bit && arg->ones_ == 5) {
      arg->ones_ = 0;
      return;
    }
    arg->ones_ = data_bit ? (uint8_t) (arg->ones_ + 1) : 0;

    uint8_t idx = arg->num_bits_ / 8;
    arg->buffer[idx] = (arg->buffer[idx] >> 1) | ((data_bit ? 1 : 0) << 7);
    arg->num_bits_++;

    if (arg->boundary_buffer_ == BOUNDARY) {
      //  Save data into the frame queue (drop and count if the loop has fallen behind)
      const uint8_t head = arg->frame_head_;
      const uint8_t next = (uint8_t) ((head + 1) % FRAME_QUEUE_SIZE);
      if (next == arg->frame_tail_) {
        arg->frames_dropped_ = arg->frames_dropped_ + 1;
      } else {
        const uint8_t len = arg->num_bits_ / 8;
        memcpy(arg->frames_[head], arg->buffer, len);
        arg->frame_lengths_[head] = len;
        arg->frame_head_ = next;
      }
      //  Reset
      memset(arg->buffer, 0, BUFFER_LENGTH);
      arg->boundary_buffer_ = 0;
      arg->inside_ = false;
      arg->num_bits_ = 0;
      arg->data = false;
      return;
    } else if (arg->num_bits_ >= BUFFER_LENGTH * 8) {
      // Wrong side of boundary.
      arg->inside_ = false;
      arg->num_bits_ = 0;
      memset(arg->buffer, 0, BUFFER_LENGTH);
      arg->boundary_buffer_ = 0;
      arg->data = false;  // clear data flag on overflow
    }
  }

  if (arg->boundary_buffer_ == BOUNDARY) {
    arg->inside_ = true;
    arg->ones_ = 0;
    return;
  }
}

void CrowAlarmPanel::setup() {
  this->store_.setup(this->clock_pin_, this->data_pin_);

  // Ensure our configured keypad address is present for logging/lookup
  bool have_self = false;
  for (const auto &kp : this->keypads_) {
    if (kp.address == this->keypad_address_) {
      have_self = true;
      break;
    }
  }
  if (!have_self) {
    this->keypads_.push_back(CrowAlarmPanelKeypad{
        .name = "Virtual Keypad",
        .address = this->keypad_address_,
    });
  }

  if (this->armed_state_ != nullptr && this->alarm_control_panel_ == nullptr) {
    this->publish_text_sensor_if_changed_(this->armed_state_, &this->last_armed_state_, "disarmed");
  }
  // Panel ready / mains / battery / versions stay unknown until the panel reports them,
  // so a reboot during an AC fail does not show a false "OK".
  if (this->panel_bus_connected_ != nullptr) {
    this->panel_bus_connected_->publish_state(false);
    this->panel_bus_connected_published_ = false;
    this->panel_bus_connected_known_ = true;
  }
};

void CrowAlarmPanel::dump_config() {
  ESP_LOGCONFIG(TAG, "Crow Alarm Panel:");
  LOG_PIN("  Clock Pin: ", this->clock_pin_);
  LOG_PIN("  Data Pin: ", this->data_pin_);
  ESP_LOGCONFIG(TAG, "  Keypad address: %u", this->keypad_address_);
  ESP_LOGCONFIG(TAG, "  Zones: %u, outputs: %u, keypads: %u", (unsigned) this->zones_.size(),
                (unsigned) this->outputs_.size(), (unsigned) this->keypads_.size());
  for (const auto &zone : this->zones_) {
    if (zone.motion_binary_sensor != nullptr) {
      LOG_BINARY_SENSOR("  ", "Zone", zone.motion_binary_sensor);
      ESP_LOGCONFIG(TAG, "    Zone number: %u", zone.zone);
    }
  }
}

void CrowAlarmPanel::publish_text_sensor_if_changed_(text_sensor::TextSensor *sensor, std::string *last_state,
                                                     const std::string &state) {
  if (sensor == nullptr || last_state == nullptr) {
    return;
  }
  if (state == *last_state) {
    return;
  }
  *last_state = state;
  sensor->publish_state(state);
}

CrowAlarmPanelKeypad CrowAlarmPanel::find_keypad_(uint8_t address) {
  for (const auto &keypad : this->keypads_) {
    if (keypad.address == address) {
      return keypad;
    }
  }
  return {};
}

void CrowAlarmPanel::update_panel_bus_connected_() {
  if (this->panel_bus_connected_ == nullptr) {
    return;
  }
  const bool connected = this->clock_present_();
  if (!this->panel_bus_connected_known_ || connected != this->panel_bus_connected_published_) {
    this->panel_bus_connected_published_ = connected;
    this->panel_bus_connected_known_ = true;
    this->panel_bus_connected_->publish_state(connected);
  }
}

// Repeating frames: a plain-words line at DEBUG when the payload changes, VERBOSE when it repeats.
// The raw hex stays at the end of each line so undecoded bytes can be studied later.
#define CROW_LOG_FRAME(changed, ...) \
  do { \
    if (changed) { \
      ESP_LOGD(TAG, __VA_ARGS__); \
    } else { \
      ESP_LOGV(TAG, __VA_ARGS__); \
    } \
  } while (0)

static std::string bit_list(uint8_t mask) { return mask ? binary_indices(mask) : std::string("none"); }

bool CrowAlarmPanel::frame_changed_(uint8_t type, const std::vector<uint8_t> &data) {
  auto &last = this->last_frame_[type];
  if (last == data) {
    return false;
  }
  last = data;
  return true;
}

void CrowAlarmPanel::handle_frame_(uint8_t type, const std::vector<uint8_t> &data) {
  ESP_LOGV(TAG, "Received data: [%02x.%s]", type, type == KEYPRESS ? "(keypress)" : hex_pretty(data).c_str());
  const bool changed = type != KEYPRESS && this->frame_changed_(type, data);

  if (this->pending_arm_key_ &&
      (type == MEMORY_DISPLAY || type == MEMORY_EVENT || (type == KEYPAD_STATE && data.size() >= 2 && data[1] != 0))) {
    this->cancel_request_("Keypad menu activity");
  }

  switch (type) {
    case OUTPUT_STATE:
      if (data.size() < 1) {
        ESP_LOGW(TAG, "Output state too short, discarding");
        break;
      }
      CROW_LOG_FRAME(changed, "Outputs on: %s [%s]", bit_list(data[0]).c_str(), hex_pretty(data).c_str());
      for (const auto &output : this->outputs_) {
        bool on = ((data[0] >> (output.number - 1)) & 0x01);
        if (output.binary_sensor != nullptr) {
          output.binary_sensor->publish_state(on);
        }
        if (output.the_switch != nullptr) {
          output.the_switch->publish_state(on);
        }
      }
      if (this->alarm_control_panel_ != nullptr && this->trigger_outputs_mask_ != 0) {
        this->alarm_control_panel_->set_siren_active((data[0] & this->trigger_outputs_mask_) != 0);
      }
      break;
    case ZONE_STATE: {
      if (data.size() < 6) {
        ESP_LOGW(TAG, "Zone state invalid length, discarding");
        break;
      }
      CROW_LOG_FRAME(changed, "Zones open: %s | alarmed: %s | bypassed: %s [%s]", bit_list(data[1]).c_str(),
                     bit_list(data[2]).c_str(), bit_list(data[3]).c_str(), hex_pretty(data).c_str());
      for (const auto &zone : this->zones_) {
        bool triggered = ((data[1] >> (zone.zone - 1)) & 0x01);
        bool triggered_alarmed = ((data[2] >> (zone.zone - 1)) & 0x01);
        bool bypassed = ((data[3] >> (zone.zone - 1)) & 0x01);

        if (zone.motion_binary_sensor != nullptr) {
          zone.motion_binary_sensor->publish_zone_state(triggered | triggered_alarmed, bypassed);
        }
        if (zone.bypass_binary_sensor != nullptr) {
          zone.bypass_binary_sensor->publish_state(bypassed);
        }

        // Zone activity says nothing about the arm state (PIRs move while armed Stay),
        // so the arm state only follows the panel's 0x11 frames.
        if (triggered_alarmed && this->is_armed()) {
          if (this->alarm_control_panel_ != nullptr) {
            this->alarm_control_panel_->publish_panel_state(alarm_control_panel::ACP_STATE_PENDING);
          } else {
            this->update_status_text(alarm_control_panel::ACP_STATE_PENDING);
          }
          ESP_LOGD(TAG, "Alarm pending from zone %d", zone.zone);
        }
      }
      break;
    }
    case ARMED_STATE: {
      // A panel response takes precedence over any unsent attempt.
      const bool cancel_unsent = this->pending_arm_key_ != 0;
      if (cancel_unsent)
        this->clear_request_();
      if (data.size() < 2) {
        if (cancel_unsent && this->alarm_control_panel_)
          this->alarm_control_panel_->refresh_state();
        ESP_LOGW(TAG, "Armed state too short, discarding");
        break;
      }
      if (data[0] == 0x00 && data[1] == 0x01) {
        ESP_LOGD(TAG, "Arming [%02x.%s]", type, hex_pretty(data).c_str());
        this->publish_armed_state_("arming", alarm_control_panel::ACP_STATE_ARMING);
      } else if (data[0] == 0x01 && data[1] == 0x00) {
        ESP_LOGD(TAG, "Armed Away [%02x.%s]", type, hex_pretty(data).c_str());
        this->publish_armed_state_("armed_away", alarm_control_panel::ACP_STATE_ARMED_AWAY);
      } else if (data[0] == 0x00 && data[1] == 0x00) {
        ESP_LOGD(TAG, "Disarmed [%02x.%s]", type, hex_pretty(data).c_str());
        this->publish_armed_state_("disarmed", alarm_control_panel::ACP_STATE_DISARMED);
      } else {
        if (cancel_unsent && this->alarm_control_panel_)
          this->alarm_control_panel_->refresh_state();
        ESP_LOGI(TAG, "Armed state unknown [%02x.%s]", type, hex_pretty(data).c_str());
      }
      break;
    }
    case PANEL_STATUS: {
      if (data.size() < 3) {
        ESP_LOGW(TAG, "Panel status (0x10) too short, discarding");
        break;
      }
      {
        const uint8_t b1 = data[1];
        const uint8_t b2 = data[2];
        const char *ready = b2 == 0xC1 ? "ready" : b2 == 0xC0 ? "not ready (zone open)" : "ready byte unknown";
        CROW_LOG_FRAME(changed, "Panel status: AC %s, battery %s, %s [%s]", (b1 & 0x02) ? "FAILED" : "ok",
                       (b1 & 0x01) ? "LOW" : "ok", ready, hex_pretty(data).c_str());
      }
      if (this->panel_ready_ != nullptr) {
        uint8_t b = data[2];
        if (b == 0xC1 || b == 0xC0 || b == 0x60) {
          this->panel_ready_->publish_state(b == 0xC1);
        }
      }
      if (data[0] == 0x00) {
        // byte1 is a bitfield: bit1 = AC mains fail, bit0 = battery low.
        // 0x00 AC ok, 0x02 AC lost (battery fine), 0x03 AC lost + battery low,
        // 0x01 AC back but battery still low (seen briefly on restore, also a failing battery).
        const uint8_t b1 = data[1];
        if (b1 <= 0x03) {
          if (this->mains_power_ != nullptr) {
            this->mains_power_->publish_state((b1 & 0x02) != 0);
          }
          if (this->battery_state_ != nullptr) {
            this->battery_state_->publish_state((b1 & 0x01) != 0);
          }
        } else {
          ESP_LOGD(TAG, "Panel status (0x10) unknown power byte 0x%02X [%s]", b1, hex_pretty(data).c_str());
        }
      }
      break;
    }
    case PANEL_INFO: {
      if (this->hardware_version_ == nullptr && this->firmware_version_ == nullptr) {
        break;
      }
      const bool frame_valid = panel_info_frame_valid_(data);
      if (data.size() < 5) {
        ESP_LOGW(TAG, "Panel info (0x23) too short for HW/FW");
      } else if (!frame_valid) {
        ESP_LOGW(TAG, "Panel info (0x23) ignored (bad tail): [%s]", hex_pretty(data).c_str());
      } else {
        int main = (int) ((uint16_t(data[1]) << 8) | data[2]);
        int s1 = data[3];
        int s2 = data[4];
        if (!panel_info_values_sane_(main, s1, s2)) {
          ESP_LOGW(TAG, "Panel info (0x23) ignored (out of range): hw=%d fw=%d.%d [%s]", main, s1, s2,
                   hex_pretty(data).c_str());
        } else {
          if (this->hardware_version_ != nullptr) {
            char hw[16];
            snprintf(hw, sizeof(hw), "v%d", main);
            this->publish_text_sensor_if_changed_(this->hardware_version_, &this->last_hardware_state_, hw);
          }
          if (this->firmware_version_ != nullptr) {
            char fw[16];
            snprintf(fw, sizeof(fw), "v%d.%d", s1, s2);
            this->publish_text_sensor_if_changed_(this->firmware_version_, &this->last_firmware_state_, fw);
          }
        }
      }
      CROW_LOG_FRAME(changed, "Panel info (hardware/firmware) [%s]", hex_pretty(data).c_str());
      break;
    }
    case KEYPRESS: {
      if (data.size() < 2) {
        ESP_LOGW(TAG, "Keypress too short, discarding");
        break;
      }
      if (this->pending_arm_key_ || !this->keypress_queue_.empty())
        this->cancel_request_("Physical keypad activity");
      CrowAlarmPanelKeypad keypad = this->find_keypad_(data[0]);
      ESP_LOGD(TAG, "Key %s pressed on %s", key_name(data[1]).c_str(), keypad.name.c_str());
      break;
    }
    case PANEL_CLOCK: {
      if (data.size() < 7) {
        ESP_LOGW(TAG, "Panel clock (0x54) too short, discarding");
        break;
      }
      {
        static const char *const DAYS[] = {"?", "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
        const char *dow = data[0] <= 7 ? DAYS[data[0]] : "?";
        const unsigned minutes = (unsigned(data[1]) << 8) | data[2];
        if (data[0] == 0 || data[0] > 7 || minutes >= 1440 || data[3] >= 60 || !valid_date(data[6], data[5], data[4])) {
          ESP_LOGW(TAG, "Ignoring invalid panel clock");
          break;
        }
        if (this->panel_clock_ != nullptr) {
          this->last_clock_ms_ = millis();
          this->clock_fresh_ = true;
          char stamp[32];
          snprintf(stamp, sizeof(stamp), "%s %02u-%02u-%04u %02u:%02u:%02u", dow, data[4], data[5], 2000U + data[6],
                   minutes / 60, minutes % 60, data[3]);
          if (this->panel_clock_->state != stamp)
            this->panel_clock_->publish_state(stamp);
        }
        // A clock line every hour (and the first after boot) at DEBUG; the 15 s ticks in between at VERBOSE.
        const uint32_t now = millis();
        const bool show = !this->clock_logged_ || now - this->last_clock_log_ms_ > 3600000;
        if (show) {
          this->clock_logged_ = true;
          this->last_clock_log_ms_ = now;
        }
        CROW_LOG_FRAME(show, "Panel clock: %s %02u:%02u:%02u %02u-%02u-%04u [%s]", dow, minutes / 60, minutes % 60,
                       data[3], data[4], data[5], 2000 + data[6], hex_pretty(data).c_str());
      }
      break;
    }
    case RESPONSE_TIME:
      if (data.size() < 3) {
        ESP_LOGW(TAG, "Entry/exit delay setting too short, discarding");
        break;
      }
      ESP_LOGD(TAG, "Entry/exit delay setting: %d [%s]", (data[1] << 8) | data[2], hex_pretty(data).c_str());
      break;
    case CHIME_STATUS:
      if (data.size() < 4) {
        ESP_LOGD(TAG, "Chime status [%s]", hex_pretty(data).c_str());
        break;
      }
      ESP_LOGD(TAG, "Chime %s [%s]", data[3] ? "on" : "off", hex_pretty(data).c_str());
      break;
    case MEMORY_DISPLAY:
      ESP_LOGD(TAG, "Keypad showing event log entry (slot 0x%02X) [%s]", data.size() > 1 ? data[1] : 0,
               hex_pretty(data).c_str());
      break;
    case MEMORY_EXIT:
      this->mem_open_ = false;
      if (this->mem_display_ && this->mem_display_->state != "MEM closed")
        this->mem_display_->publish_state("MEM closed");
      ESP_LOGD(TAG, "Keypad left the event log [%s]", hex_pretty(data).c_str());
      break;
    case KEYPAD_COMMAND: {
      if (data.empty()) {
        ESP_LOGW(TAG, "Keypad command too short, discarding");
        break;
      }
      CrowAlarmPanelKeypad keypad = this->find_keypad_(data[0]);
      ESP_LOGD(TAG, "%s beep/buzzer command [%02x.%s]", keypad.name.c_str(), type, hex_pretty(data).c_str());
      break;
    }
    case KEYPAD_STATE: {
      if (data.size() < 2) {
        ESP_LOGW(TAG, "Keypad state too short, discarding");
        break;
      }
      CrowAlarmPanelKeypad keypad = this->find_keypad_(data[0]);
      if (data[1] == 0x00) {
        CROW_LOG_FRAME(changed, "%s in normal state [%02x.%s]", keypad.name.c_str(), type, hex_pretty(data).c_str());
      } else if (data[1] == 0x02) {
        ESP_LOGD(TAG, "%s in installer mode [%02x.%s]", keypad.name.c_str(), type, hex_pretty(data).c_str());
      } else if (data[1] == 0x03) {
        if (data.size() < 3) {
          ESP_LOGW(TAG, "Keypad programming state too short, discarding");
          break;
        }
        ESP_LOGD(TAG, "%s programming %d [%02x.%s]", keypad.name.c_str(), data[2], type, hex_pretty(data).c_str());
      } else {
        ESP_LOGD(TAG, "%s state unknown [%02x.%s]", keypad.name.c_str(), type, hex_pretty(data).c_str());
      }
      break;
    }
    case SETTING_VALUE: {
      if (data.size() < 5) {
        ESP_LOGW(TAG, "Setting value too short, discarding");
        break;
      }
      ESP_LOGD(TAG, "Address %d-%d has options: %s [%02x.%s]", data[3], data[4], binary_indices(data[2]).c_str(), type,
               hex_pretty(data).c_str());
      break;
    }
    case SETTING_VALUE2: {
      if (data.size() < 4) {
        ESP_LOGW(TAG, "Setting value 2 too short, discarding");
        break;
      }
      ESP_LOGD(TAG, "Address %d-%d has value %d [%02x.%s]", data[2], data[3], data[1], type, hex_pretty(data).c_str());
      break;
    }
    case SETTING_VALUE3: {
      if (data.size() < 5) {
        ESP_LOGW(TAG, "Setting value 3 too short, discarding");
        break;
      }
      ESP_LOGD(TAG, "Address %d-%d has value %d [%02x.%s]", data[3], data[4], (data[1] << 8) | data[2], type,
               hex_pretty(data).c_str());
      break;
    }
    case MEMORY_EVENT: {
      this->handle_mem_display_(data);
      break;
    }
    default:
      CROW_LOG_FRAME(changed, "Unknown frame type 0x%02X, not decoded yet [%s]", type, hex_pretty(data).c_str());
      break;
  }
  this->on_message_trigger_->trigger(type, data);
}

void CrowAlarmPanel::handle_mem_display_(const std::vector<uint8_t> &data) {
  if (data.size() < 3 || data[0] != 0) {
    ESP_LOGW(TAG, "Ignoring invalid MEM report");
    return;
  }
  char line[112];
  if (data[2] == 0x70) {
    // Only these two complete current-fault patterns have LCD annotations.
    // Include the other fields in the check to avoid reporting a false all-clear.
    const bool known_layout =
        data.size() == 9 && data[3] == 0 && data[5] == 0 && data[6] == 0 && data[7] == 1 && data[8] == data[4];
    const char *description = "Current faults - unrecognized report";
    if (known_layout && data[4] == 0)
      description = "No current faults";
    else if (known_layout && data[4] == 2)
      description = "Current faults - AC-fuse-O/P Fail";
    snprintf(line, sizeof(line), "%s", description);
  } else {
    char when[40] = "time unknown";
    if (data.size() >= 7) {
      // Historical records use a packed timestamp, distinct from the live clock.
      const unsigned minutes = (unsigned(data[3]) << 3) | (data[4] >> 5);
      const unsigned year = (data[5] >> 1) & 63;
      const unsigned month = ((data[5] & 1) << 3) | (data[6] >> 5);
      const unsigned day = data[6] & 31;
      if (minutes < 1440 && valid_date(year, month, day))
        snprintf(when, sizeof(when), "est. %02u-%02u-%04u %02u:%02u", day, month, 2000U + year, minutes / 60,
                 minutes % 60);
    }
    snprintf(line, sizeof(line), "History #%u - %s - %s", data[1], memory_event_name(data[2]), when);
    ESP_LOGD(TAG, "Memory event #%u: %s (code 0x%02X, %s) [%s]", data[1], memory_event_name(data[2]), data[2], when,
             hex_pretty(data).c_str());
  }
  if (data[2] == 0x70)
    ESP_LOGD(TAG, "%s [%s]", line, hex_pretty(data).c_str());
  if (this->mem_display_) {
    this->last_mem_ms_ = millis();
    this->mem_open_ = true;
    if (this->mem_display_->state != line)
      this->mem_display_->publish_state(line);
  }
}

void CrowAlarmPanel::update_display_age_() {
  const uint32_t now = millis();
  if (this->clock_fresh_ && now - this->last_clock_ms_ >= 60000) {
    this->clock_fresh_ = false;
    this->panel_clock_->publish_state("No recent clock report");
  }
  if (this->mem_open_ && now - this->last_mem_ms_ >= 60000) {
    this->mem_open_ = false;
    this->mem_display_->publish_state("No recent MEM report");
  }
}

void CrowAlarmPanel::loop() {
  // Drain every finished frame (several can arrive between two loop() calls).
  for (uint8_t n = 0; n < CrowAlarmPanelStore::FRAME_QUEUE_SIZE; n++) {
    uint8_t frame[BUFFER_LENGTH];
    uint8_t len;
    {
      InterruptLock lock;
      const uint8_t tail = this->store_.frame_tail_;
      if (tail == this->store_.frame_head_) {
        break;
      }
      len = this->store_.frame_lengths_[tail];
      memcpy(frame, this->store_.frames_[tail], len);
      this->store_.frame_tail_ = (uint8_t) ((tail + 1) % CrowAlarmPanelStore::FRAME_QUEUE_SIZE);
    }
    if (len < 2) {
      ESP_LOGW(TAG, "Discarding short frame (%d bytes)", len);
      continue;
    }
    // Last byte is the closing 0x7E flag.
    this->handle_frame_(frame[0], std::vector<uint8_t>(frame + 1, frame + len - 1));
  }
  const uint32_t dropped = this->store_.frames_dropped_;
  if (dropped != this->frames_dropped_logged_) {
    ESP_LOGW(TAG, "Dropped %u bus frame(s): loop fell behind", (unsigned) (dropped - this->frames_dropped_logged_));
    this->frames_dropped_logged_ = dropped;
    if (this->pending_arm_key_ || !this->keypress_queue_.empty())
      this->cancel_request_("Lost a panel report");
  }

  this->service_request_();
  this->update_display_age_();
  this->update_panel_bus_connected_();
}

bool CrowAlarmPanel::clock_present_() const {
  const uint32_t last = this->store_.last_clock_time_;
  return last != 0 && micros() - last < CrowAlarmPanelStore::PANEL_BUS_CONNECTED_TIMEOUT_US;
}

bool CrowAlarmPanel::request_expired_() const {
  return this->request_ != Request::NONE && millis() - this->request_started_ms_ >= REQUEST_TIMEOUT_MS;
}

void CrowAlarmPanel::clear_request_() {
  this->pending_arm_key_ = 0;
  this->arm_attempts_ = 0;
  this->keypress_queue_.clear();
  this->request_ = Request::NONE;
}

void CrowAlarmPanel::cancel_request_(const char *reason) {
  this->clear_request_();
  ESP_LOGW(TAG, "%s. Request cancelled, no retry", reason);
  if (this->alarm_control_panel_ != nullptr)
    this->alarm_control_panel_->refresh_state();
}

void CrowAlarmPanel::service_request_() {
  if (this->request_ == Request::NONE)
    return;
  if (this->request_expired_() || !this->clock_present_()) {
    this->cancel_request_("No panel confirmation or bus clock");
    return;
  }
  if (this->pending_arm_key_) {
    if (this->arm_window_closed_())
      this->cancel_request_("Arm retry window closed");
    else if (millis() - this->last_arm_attempt_ms_ >= ARM_RETRY_SPACING_MS)
      this->try_arm_();
    return;
  }
  if (this->keypress_queue_.empty())
    return;  // Waiting for the panel. Never resend a completed sequence.

  // Preserve 500 ms spacing, allowing at most another 500 ms for a busy bus.
  const uint32_t elapsed = millis() - this->last_keypress_sent_ms_;
  if (elapsed >= KEY_INTERVAL_MS + KEY_GRACE_MS) {
    this->cancel_request_("Missed keypad send window");
    return;
  }
  if (elapsed < KEY_INTERVAL_MS || !this->is_bus_idle_())
    return;
  if (!this->keypress(this->keypress_queue_.front())) {
    this->cancel_request_("Keypad transmission failed");
    return;
  }
  this->keypress_queue_.erase(this->keypress_queue_.begin());
  this->last_keypress_sent_ms_ = millis();
}

bool CrowAlarmPanel::is_bus_idle_() {
  // Check if we're currently inside a message
  if (this->store_.inside_) {
    ESP_LOGV(TAG, "Bus not idle: inside message boundary");
    return false;
  }

  // Line must have been steady 1s for a while (HDLC idle), not just high at this instant.
  if (this->store_.idle_ones_ < CrowAlarmPanelStore::IDLE_ONES_REQUIRED) {
    ESP_LOGV(TAG, "Bus not idle: only %u idle bits", (unsigned) this->store_.idle_ones_);
    return false;
  }

  // Check if data line is pulled low (someone is transmitting)
  // Data line pulls high when idle, so low means active transmission
  if (!this->data_pin_->digital_read()) {
    ESP_LOGV(TAG, "Bus not idle: data line is low (active transmission)");
    return false;
  }

  // Check minimum interval since last transmission (anti-spam)
  uint32_t now_ms = millis();
  uint32_t time_since_tx = now_ms - this->store_.last_transmission_time_;

  if (time_since_tx < CrowAlarmPanelStore::MIN_TX_INTERVAL_MS) {
    ESP_LOGV(TAG, "Bus not idle: only %ums since last TX (need %ums)", time_since_tx,
             CrowAlarmPanelStore::MIN_TX_INTERVAL_MS);
    return false;
  }

  ESP_LOGV(TAG, "Bus is idle: not inside message, data line high, %ums since last TX", time_since_tx);
  return true;
}

/**
 * @brief Wait for the clock pin to reach the desired state, with timeout.
 * @return true if the desired state was reached, false on timeout.
 */
bool CrowAlarmPanel::wait_for_clock_edge_(bool wait_for_state, uint32_t timeout_us) {
  const uint32_t start = micros();
  while (this->clock_pin_->digital_read() != wait_for_state) {
    if (micros() - start >= timeout_us) {
      return false;
    }
    delayMicroseconds(10);  // Yield to watchdog/WiFi
  }
  return true;
}

/**
 * @brief Send a packet over the Crow alarm panel bus, blocking until complete.
 */
CrowAlarmPanel::TxResult CrowAlarmPanel::send_packet_blocking_(const std::vector<uint8_t> &packet) {
  // Bytes to bits, LSB first. HDLC rule: between the 0x7E flags, after five 1s in a
  // row insert a 0 (the panel removes it again). Flags themselves are sent as-is.
  static const uint16_t MAX_BITS = 256;
  bool bits[MAX_BITS];
  uint16_t bit_count = 0;
  uint8_t ones = 0;  // run of 1s since the last flag, counted across bytes
  for (size_t b = 0; b < packet.size(); b++) {
    const uint8_t byte = packet[b];
    // packet = 7E, payload..., 7E, end marker: only the payload is stuffed.
    const bool is_flag = (b == 0) || (b + 2 >= packet.size());
    if (is_flag) {
      ones = 0;
    }
    for (uint8_t j = 0; j < 8; j++) {
      if (bit_count >= MAX_BITS - 1) {
        ESP_LOGW(TAG, "Packet too long to send");
        return TxResult::NOT_STARTED;
      }
      const bool bit = (byte >> j) & 1;
      bits[bit_count++] = bit;
      if (is_flag) {
        continue;
      }
      ones = bit ? ones + 1 : 0;
      if (ones == 5) {
        bits[bit_count++] = false;  // stuffed 0
        ones = 0;
      }
    }
  }

  // Interrupts stay off while the bits go out. This is deliberate: the original
  // author's working TX (jallier 42765ed "checkpoint for working code") polls the
  // clock with interrupts disabled, so no task or ISR can delay us past a clock edge
  // and the RX interrupt does not decode our own frame. The lock covers only the
  // bit-banging (bits are prepared above) and every wait is bounded well under the
  // ESP32 interrupt watchdog (300 ms).
  InterruptLock lock;

  // Wait for a full clock cycle to hopefully synchronize better
  if (!this->wait_for_clock_edge_(true, CrowAlarmPanelStore::TX_START_TIMEOUT_US) ||
      !this->wait_for_clock_edge_(false, CrowAlarmPanelStore::TX_START_TIMEOUT_US) ||
      !this->wait_for_clock_edge_(true, CrowAlarmPanelStore::TX_START_TIMEOUT_US)) {
    // Release data pin back to input (idle high via panel pull-up) before bailing
    this->data_pin_->pin_mode(gpio::FLAG_INPUT);
    return TxResult::NOT_STARTED;
  }

  if (this->request_expired_() || this->arm_window_closed_()) {
    this->data_pin_->pin_mode(gpio::FLAG_INPUT);
    return TxResult::NOT_STARTED;
  }

  // Transmit each bit on clock falling edge
  for (uint16_t i = 0; i < bit_count; i++) {
    // Drive the next bit before the falling edge so the panel samples the correct value.
    // Use open-drain style: pull low for 0, release (input) for 1 to avoid fighting the panel.
    if (bits[i]) {
      this->data_pin_->pin_mode(gpio::FLAG_INPUT);  // release line for logic high
    } else {
      this->data_pin_->pin_mode(gpio::FLAG_OUTPUT);
      this->data_pin_->digital_write(false);  // actively pull low for 0
    }

    if (!this->wait_for_clock_edge_(false, CrowAlarmPanelStore::TX_BIT_TIMEOUT_US) ||
        !this->wait_for_clock_edge_(true, CrowAlarmPanelStore::TX_BIT_TIMEOUT_US)) {
      this->data_pin_->pin_mode(gpio::FLAG_INPUT);
      this->store_.last_transmission_time_ = millis();
      return TxResult::INCOMPLETE;
    }
  }

  // Release data pin back to input (idle high via panel pull-up)
  this->data_pin_->pin_mode(gpio::FLAG_INPUT);

  // Track last transmission time
  this->store_.last_transmission_time_ = millis();
  return TxResult::SENT;
}

bool CrowAlarmPanel::arm_away() { return this->arm_(KEY_ARM); }

bool CrowAlarmPanel::arm_stay() { return this->arm_(KEY_STAY); }

bool CrowAlarmPanel::arm_(uint8_t key) {
  if (this->request_ != Request::NONE || !this->clock_present_() || this->is_armed()) {
    ESP_LOGW(TAG, "Cannot arm: busy, missing clock or already armed");
    return false;
  }
  this->request_ = Request::ARM;
  this->request_started_ms_ = millis();
  this->pending_arm_key_ = key;
  this->arm_attempts_ = 0;
  if (!this->try_arm_())
    return false;
  if (this->alarm_control_panel_ != nullptr)
    this->alarm_control_panel_->refresh_state();
  return true;
}

bool CrowAlarmPanel::arm_window_closed_() const {
  return this->pending_arm_key_ && millis() - this->request_started_ms_ >= ARM_RETRY_WINDOW_MS;
}

bool CrowAlarmPanel::try_arm_() {
  // Retry only when no bit was transmitted. Replaying an ambiguous send
  // could duplicate an action the panel already accepted.
  this->last_arm_attempt_ms_ = millis();
  ++this->arm_attempts_;
  const auto result = this->transmit_(KEYPRESS, {this->pending_arm_key_});
  if (result == TxResult::SENT) {
    this->pending_arm_key_ = 0;
    return true;
  }
  if (result == TxResult::NOT_STARTED && this->arm_attempts_ < ARM_MAX_ATTEMPTS && !this->arm_window_closed_()) {
    ESP_LOGD(TAG, "Arm not sent, retry pending (%u/%u)", this->arm_attempts_, ARM_MAX_ATTEMPTS);
    return true;
  }
  this->cancel_request_(result == TxResult::INCOMPLETE ? "Arm delivery uncertain" : "Arm not sent");
  return false;
}

bool CrowAlarmPanel::disarm(const std::string &code) {
  if (this->pending_arm_key_) {
    this->cancel_request_("Unsent arm cancelled by disarm");
    return true;
  }
  // Reject a sequence that could not finish even at the minimum spacing.
  if (code.empty() || code.size() >= REQUEST_TIMEOUT_MS / KEY_INTERVAL_MS ||
      code.find_first_not_of("0123456789") != std::string::npos) {
    ESP_LOGW(TAG, "Invalid disarm code format");
    return false;
  }
  if (!this->is_armed() || this->is_disarm_in_progress() || !this->clock_present_()) {
    ESP_LOGW(TAG, "Cannot disarm: busy, missing clock or not armed");
    return false;
  }
  // An explicit disarm may supersede an already transmitted arm request.
  // Never append to a prior sequence.
  this->clear_request_();
  this->request_ = Request::DISARM;
  this->request_started_ms_ = millis();
  this->last_keypress_sent_ms_ = this->request_started_ms_ - KEY_INTERVAL_MS;
  for (char c : code)
    this->keypress_queue_.push_back(c - '0');
  this->keypress_queue_.push_back(KEY_ENTER);
  if (this->alarm_control_panel_ != nullptr)
    this->alarm_control_panel_->refresh_state();
  return true;
}

void CrowAlarmPanel::set_output(uint8_t output, bool state) {}

bool CrowAlarmPanel::send_packet(uint8_t type, const std::vector<uint8_t> &data) {
  return this->transmit_(type, data) == TxResult::SENT;
}

CrowAlarmPanel::TxResult CrowAlarmPanel::transmit_(uint8_t type, const std::vector<uint8_t> &data) {
  // Build packet with boundaries
  std::vector<uint8_t> packet;
  packet.push_back(BOUNDARY);  // Start boundary
  packet.push_back(type);
  packet.push_back(this->keypad_address_);
  packet.insert(packet.end(), data.begin(), data.end());
  packet.push_back(BOUNDARY);                // End boundary
  packet.push_back(PACKET_COMPLETE_MARKER);  // Explicit end marker

  if (!this->clock_present_() || this->request_expired_() || this->arm_window_closed_() || !this->is_bus_idle_())
    return TxResult::NOT_STARTED;
  return this->send_packet_blocking_(packet);
}

bool CrowAlarmPanel::keypress(uint8_t key) { return this->send_packet(KEYPRESS, {key}); }

bool CrowAlarmPanel::is_armed() const {
  if (this->alarm_control_panel_ != nullptr) {
    return this->alarm_control_panel_->get_state() != alarm_control_panel::ACP_STATE_DISARMED;
  }
  if (this->armed_state_ != nullptr) {
    return this->armed_state_->state != "disarmed";
  }
  return false;
}

void CrowAlarmPanel::publish_armed_state_(const char *text, alarm_control_panel::AlarmControlPanelState acp_state) {
  using namespace alarm_control_panel;
  if (acp_state == ACP_STATE_DISARMED || (this->is_arm_in_progress() && acp_state != ACP_STATE_ARMING))
    this->clear_request_();
  if (this->alarm_control_panel_ != nullptr) {
    this->alarm_control_panel_->publish_panel_state(acp_state);
  } else {
    this->publish_text_sensor_if_changed_(this->armed_state_, &this->last_armed_state_, text);
  }
}

void CrowAlarmPanel::update_status_text(alarm_control_panel::AlarmControlPanelState state) {
  if (this->armed_state_ == nullptr)
    return;
  const auto text = str_lower_case(LOG_STR_ARG(alarm_control_panel::alarm_control_panel_state_to_string(state)));
  this->publish_text_sensor_if_changed_(this->armed_state_, &this->last_armed_state_, text);
}

}  // namespace crow_alarm_panel
}  // namespace esphome

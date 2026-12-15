#include "esphome/core/log.h"
#include "crow_alarm_panel_switch.h"

namespace esphome {
namespace crow_alarm_panel {

static const char *const TAG = "crow_alarm_panel.switch";

void CrowAlarmPanelSwitch::dump_config() { LOG_SWITCH("", "Crow Alarm Panel Switch", this); }

void CrowAlarmPanelOutputSwitch::write_state(bool state) {
  // Not implemented on the bus: keep the real state (from 0x50) instead of faking it.
  ESP_LOGW(TAG, "Output %u control is not supported yet; state follows the panel", this->output_number_);
  this->publish_state(this->state);
}

void CrowAlarmPanelOutputSwitch::dump_config() {
  LOG_SWITCH("", "Crow Alarm Panel Output Switch", this);
  ESP_LOGCONFIG(TAG, "  Output number %d", this->output_number_);
}

}  // namespace crow_alarm_panel
}  // namespace esphome

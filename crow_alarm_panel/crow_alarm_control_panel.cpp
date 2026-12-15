#include "crow_alarm_panel.h"
#include "esphome/core/log.h"

namespace esphome {
namespace crow_alarm_panel {

static const char *const TAG_ACP = "crow_alarm_panel.acp";

using namespace alarm_control_panel;

static const uint32_t PANEL_ANSWER_TIMEOUT_MS = 20000;

static bool is_stable(AlarmControlPanelState s) {
  return s == ACP_STATE_DISARMED || s == ACP_STATE_ARMED_AWAY || s == ACP_STATE_ARMED_HOME ||
         s == ACP_STATE_ARMED_NIGHT || s == ACP_STATE_ARMED_VACATION || s == ACP_STATE_ARMED_CUSTOM_BYPASS;
}

void CrowAlarmControlPanel::setup() {
  this->current_state_ = ACP_STATE_DISARMED;
  uint8_t value;
  this->pref_ = this->make_entity_preference<uint8_t>();
  if (this->pref_.load(&value) && is_stable(static_cast<AlarmControlPanelState>(value))) {
    this->current_state_ = static_cast<AlarmControlPanelState>(value);
  }
  this->stable_state_ = this->current_state_;
  this->desired_state_ = this->current_state_;
}

void CrowAlarmControlPanel::loop() {
  if (this->awaiting_panel_ && millis() - this->request_started_ms_ > PANEL_ANSWER_TIMEOUT_MS) {
    this->awaiting_panel_ = false;
    ESP_LOGW(TAG_ACP, "Panel did not confirm the request, back to %s",
             LOG_STR_ARG(alarm_control_panel_state_to_string(this->stable_state_)));
    this->publish_state(this->stable_state_);
  }
}

void CrowAlarmControlPanel::begin_request(AlarmControlPanelState transitional) {
  this->awaiting_panel_ = true;
  this->request_started_ms_ = millis();
  this->publish_state(transitional);
}

void CrowAlarmControlPanel::publish_panel_state(AlarmControlPanelState state) {
  this->awaiting_panel_ = false;
  if (is_stable(state)) {
    this->stable_state_ = state;
    // A repeated armed report while the siren runs keeps TRIGGERED.
    if (this->current_state_ == ACP_STATE_TRIGGERED && this->siren_active_ && state != ACP_STATE_DISARMED) {
      return;
    }
    this->desired_state_ = state;  // saved to flash by publish_state()
  }
  this->publish_state(state);
}

void CrowAlarmControlPanel::set_siren_active(bool active) {
  if (active == this->siren_active_) {
    return;
  }
  this->siren_active_ = active;
  const auto cur = this->current_state_;
  if (active && (this->is_state_armed(cur) || cur == ACP_STATE_PENDING)) {
    ESP_LOGI(TAG_ACP, "Siren on while armed: TRIGGERED");
    this->publish_state(ACP_STATE_TRIGGERED);
  } else if (!active && cur == ACP_STATE_TRIGGERED) {
    ESP_LOGI(TAG_ACP, "Siren off: back to %s", LOG_STR_ARG(alarm_control_panel_state_to_string(this->stable_state_)));
    this->publish_state(this->stable_state_);
  }
}

void CrowAlarmControlPanel::dump_config() {
  ESP_LOGCONFIG(TAG_ACP,
                "Crow Alarm Control Panel:\n"
                "  Requires code to disarm: %s\n"
                "  Requires code to arm: %s\n"
                "  Restored state: %s",
                YESNO(this->requires_code_), YESNO(this->requires_code_to_arm_),
                LOG_STR_ARG(alarm_control_panel_state_to_string(this->stable_state_)));
}

void CrowAlarmControlPanel::control(const alarm_control_panel::AlarmControlPanelCall &call) {
  if (this->parent_ == nullptr) {
    ESP_LOGE(TAG_ACP, "Parent not set, ignoring control call");
    return;
  }

  const auto target_state = call.get_state();
  if (!target_state.has_value()) {
    ESP_LOGW(TAG_ACP, "No target state in control call");
    return;
  }

  switch (*target_state) {
    case alarm_control_panel::ACP_STATE_ARMED_AWAY:
      if (this->requires_code_to_arm_ && !call.get_code().has_value() && this->code_.empty()) {
        this->status_momentary_warning("Code required to arm", 2000);
        return;
      }
      if (this->parent_->arm_away()) {
        this->begin_request(alarm_control_panel::ACP_STATE_ARMING);
      }
      break;
    case alarm_control_panel::ACP_STATE_ARMED_HOME:
      if (this->requires_code_to_arm_ && !call.get_code().has_value() && this->code_.empty()) {
        this->status_momentary_warning("Code required to arm", 2000);
        return;
      }
      if (this->parent_->arm_stay()) {
        this->begin_request(alarm_control_panel::ACP_STATE_ARMING);
      }
      break;
    case alarm_control_panel::ACP_STATE_DISARMED: {
      // With requires_code the caller must supply the code (the panel checks it);
      // the configured code is only a fallback when requires_code is false.
      std::string code;
      if (call.get_code().has_value() && !call.get_code().value().empty()) {
        code = call.get_code().value();
      } else if (!this->requires_code_) {
        code = this->code_;
      }
      if (code.empty()) {
        this->status_momentary_warning("Code required to disarm", 2000);
        return;
      }
      if (this->parent_->disarm(code)) {
        this->begin_request(alarm_control_panel::ACP_STATE_DISARMING);
      }
      break;
    }
    default:
      ESP_LOGW(TAG_ACP, "Unsupported alarm control panel request");
      break;
  }
}
}  // namespace crow_alarm_panel
}  // namespace esphome

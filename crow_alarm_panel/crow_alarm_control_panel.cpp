#include "crow_alarm_panel.h"
#include "esphome/core/log.h"

namespace esphome {
namespace crow_alarm_panel {

static const char *const TAG_ACP = "crow_alarm_panel.acp";

using namespace alarm_control_panel;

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
  this->reported_state_ = this->current_state_;
  this->refresh_state();
}

void CrowAlarmControlPanel::publish_panel_state(AlarmControlPanelState state) {
  if (state == ACP_STATE_PENDING && !this->is_state_armed(this->stable_state_))
    return;
  if (is_stable(state)) {
    // A siren report may arrive first. Persist the confirmed mode even if the
    // only state published to HA is TRIGGERED.
    if (state != this->stable_state_ && this->siren_active_ && this->is_state_armed(state))
      this->pref_.save(&state);
    this->stable_state_ = state;
    this->desired_state_ = state;
  }
  this->reported_state_ = state;
  this->refresh_state();
}

void CrowAlarmControlPanel::set_siren_active(bool active) {
  if (active == this->siren_active_)
    return;
  this->siren_active_ = active;
  if (!active && this->reported_state_ == ACP_STATE_PENDING)
    this->reported_state_ = this->stable_state_;
  this->refresh_state();
}

void CrowAlarmControlPanel::refresh_state() {
  auto next = this->reported_state_;
  if (this->siren_active_ && this->is_state_armed(this->stable_state_)) {
    next = ACP_STATE_TRIGGERED;
  } else if (this->parent_ != nullptr && this->parent_->is_disarm_in_progress()) {
    next = ACP_STATE_DISARMING;
  } else if (this->parent_ != nullptr && this->parent_->is_arm_in_progress()) {
    next = ACP_STATE_ARMING;
  }
  if (next != this->current_state_)
    this->publish_state(next);
  if (this->parent_ != nullptr)
    this->parent_->update_status_text(this->current_state_);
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
        ESP_LOGW(TAG_ACP, "Code required to arm");
        this->status_momentary_warning(2000);
        return;
      }
      this->parent_->arm_away();
      break;
    case alarm_control_panel::ACP_STATE_ARMED_HOME:
      if (this->requires_code_to_arm_ && !call.get_code().has_value() && this->code_.empty()) {
        ESP_LOGW(TAG_ACP, "Code required to arm");
        this->status_momentary_warning(2000);
        return;
      }
      this->parent_->arm_stay();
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
        ESP_LOGW(TAG_ACP, "Code required to disarm");
        this->status_momentary_warning(2000);
        return;
      }
      this->parent_->disarm(code);
      break;
    }
    default:
      ESP_LOGW(TAG_ACP, "Unsupported alarm control panel request");
      break;
  }
}
}  // namespace crow_alarm_panel
}  // namespace esphome

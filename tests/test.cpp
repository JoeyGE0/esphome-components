#include "esphome/components/crow_alarm_panel/crow_alarm_panel.h"
#include "esphome/components/host/preferences.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>

using namespace esphome;
using namespace esphome::alarm_control_panel;
using namespace esphome::crow_alarm_panel;
static uint64_t ticks = 100000;
static bool idle = true;
static int edges = -1;
static unsigned writes = 0;

namespace esphome {
uint32_t millis() { return ticks / 1000; }
uint64_t millis_64() { return ticks / 1000; }
uint32_t micros() { return ticks; }
void delay(uint32_t ms) { ticks += ms * 1000ULL; }
void delayMicroseconds(uint32_t us) { ticks += us; }
void arch_restart() { std::abort(); }
uint32_t arch_get_cpu_cycle_count() { return micros(); }
bool ISRInternalGPIOPin::digital_read() { return true; }
namespace host {
void HostGPIOPin::pin_mode(gpio::Flags) {}
void HostGPIOPin::digital_write(bool) { ++writes; }
bool HostGPIOPin::digital_read() {
  if (this->get_pin() == 33)
    return idle;
  if (edges == 0)
    return false;
  if (edges > 0)
    --edges;
  return ((ticks / 400) % 2) == 0;
}
size_t HostGPIOPin::dump_summary(char *, size_t) const { return 0; }
void HostGPIOPin::attach_interrupt_(void (*)(void *), void *, gpio::InterruptType) const {}
ISRInternalGPIOPin HostGPIOPin::to_isr() const { return {}; }
}  // namespace host
}  // namespace esphome

struct Panel : CrowAlarmPanel {
  CrowAlarmControlPanel ac{};
  text_sensor::TextSensor status{}, panel_time{}, screen{};
  InternalGPIOPin clock{}, data{};
  Panel(bool restore = false) {
    ticks = 100000;
    writes = 0;
    idle = true;
    edges = -1;
    if (!restore)
      host::get_preferences()->reset();
    clock.set_pin(32);
    data.set_pin(33);
    set_clock_pin(&clock);
    set_data_pin(&data);
    set_trigger_outputs_mask(3);
    register_zone(nullptr, 2);
    register_armed_state(&status);
    register_panel_clock(&panel_time);
    register_mem_display(&screen);
    ac.set_parent(this);
    register_alarm_control_panel(&ac);
    setup();
    ac.setup();
    beat();
  }
  void report(uint8_t type, const std::vector<uint8_t> &bytes) { handle_frame_(type, bytes); }
  void beat() {
    store_.last_clock_time_ = micros();
    // No ISR in the host build: an idle line has shown a long run of 1 bits.
    store_.idle_ones_ = idle ? 255 : 0;
  }
  void step(uint32_t ms) {
    delay(ms);
    beat();
    loop();
  }
  void armed() { handle_frame_(ARMED_STATE, {1, 0}); }
  void disarmed() { handle_frame_(ARMED_STATE, {0, 0}); }
  void arming() { handle_frame_(ARMED_STATE, {0, 1}); }
  void output(uint8_t mask) { handle_frame_(OUTPUT_STATE, {mask}); }
  void zone() { handle_frame_(ZONE_STATE, {0, 0, 2, 0, 0, 0}); }
  void dropped() {
    store_.frames_dropped_ = 1;
    loop();
  }
  void local_key() { handle_frame_(KEYPRESS, {0, KEY_ENTER}); }
  size_t queued() const { return keypress_queue_.size(); }
  void check(AlarmControlPanelState state, const char *label) {
    assert(ac.get_state() == state && status.state == label);
  }
  void check_cancelled() {
    assert(!is_disarm_in_progress() && !is_arm_in_progress() && queued() == 0);
    unsigned previous = writes;
    idle = true;
    edges = -1;
    step(31000);
    step(500);
    assert(writes == previous);
  }
};

int main() {
  host::setup_preferences();
  for (bool siren_first : {true, false}) {
    Panel p;
    int count = 0;
    p.ac.add_on_state_callback([&count](AlarmControlPanelState state) {
      if (state == ACP_STATE_TRIGGERED)
        ++count;
    });
    p.output(4);
    if (siren_first) {
      p.output(5);
      p.check(ACP_STATE_DISARMED, "disarmed");
      p.armed();
    } else {
      p.armed();
      p.check(ACP_STATE_ARMED_AWAY, "armed_away");
      p.output(6);
    }
    p.check(ACP_STATE_TRIGGERED, "triggered");
    p.armed();
    p.output(7);
    p.zone();
    p.check(ACP_STATE_TRIGGERED, "triggered");
    assert(count == 1);
    Panel reboot(true);
    reboot.check(ACP_STATE_ARMED_AWAY, "armed_away");
    p.output(4);
    p.check(ACP_STATE_ARMED_AWAY, "armed_away");
    p.zone();
    p.check(ACP_STATE_PENDING, "pending");
    p.output(1);
    p.check(ACP_STATE_TRIGGERED, "triggered");
    p.disarmed();
    p.check(ACP_STATE_DISARMED, "disarmed");
    p.output(0);
    assert(count == 2);
  }
  puts("PASS report order, output mask, duplicate reports, pending, restore and clear");
  {
    Panel p;
    p.armed();
    p.output(1);
    p.ac.disarm("2345");
    p.check(ACP_STATE_TRIGGERED, "triggered");
    assert(p.queued() == 5);
    assert(!p.arm_away() && !p.disarm("1111"));
    p.step(20000);
    p.check_cancelled();
    assert(writes == 0);
    p.check(ACP_STATE_TRIGGERED, "triggered");
  }
  {
    Panel p;
    p.armed();
    p.ac.disarm("2345");
    p.step(0);
    assert(p.queued() == 4 && writes > 0);
    p.output(1);
    p.check(ACP_STATE_TRIGGERED, "triggered");
    p.step(20001);
    p.check_cancelled();
    p.check(ACP_STATE_TRIGGERED, "triggered");
  }
  puts("PASS exact timeout, partial sequence, no overlap, active siren preserved");
  for (int failure : {0, 1, 2, 3, 4, 5, 6}) {
    Panel p;
    p.armed();
    assert(!p.disarm("") && !p.disarm("2x34") && !p.disarm(std::string(60, '1')));
    assert(p.disarm("2345"));
    if (failure == 0) {
      idle = false;
      p.step(500);
    }
    if (failure == 1) {
      edges = 0;
      p.step(0);
    }
    if (failure == 2) {
      edges = 320;
      p.step(0);
      assert(writes > 0);
    }
    if (failure == 3) {
      delay(2100);
      p.loop();
    }
    if (failure == 4)
      p.disarmed();
    if (failure == 5)
      p.local_key();
    if (failure == 6)
      p.dropped();
    p.check_cancelled();
    if (failure != 2)
      assert(writes == 0);
  }
  puts("PASS busy bus, clock sync failure, mid-packet failure, clock loss, external disarm, keypad activity and "
       "dropped frames");
  {
    Panel p;
    p.armed();
    assert(p.disarm("2345"));
    p.step(0);
    assert(p.queued() == 4);
    p.step(499);
    assert(p.queued() == 4);
    for (int n = 3; n >= 0; --n) {
      p.step(n == 3 ? 1 : 500);
      assert(p.queued() == static_cast<size_t>(n));
    }
    assert(p.is_disarm_in_progress());
    unsigned before = writes;
    p.step(2000);
    assert(writes == before);
    p.disarmed();
    p.check_cancelled();
    p.check(ACP_STATE_DISARMED, "disarmed");
  }
  puts("PASS 500 ms spacing, no resend while awaiting confirmation");
  {
    Panel p;
    idle = false;
    assert(p.arm_away());
    p.step(350);
    p.step(350);
    p.check_cancelled();
    edges = 0;
    assert(p.arm_stay());
    p.step(350);
    p.step(350);
    p.check_cancelled();
    assert(writes == 0);
    p.check(ACP_STATE_DISARMED, "disarmed");
    p.ac.arm_away();
    assert(writes > 0 && p.queued() == 0 && p.is_arm_in_progress());
    p.check(ACP_STATE_ARMING, "arming");
    p.step(20000);
    p.check_cancelled();
    p.check(ACP_STATE_DISARMED, "disarmed");
  }
  {
    Panel p;
    assert(p.arm_away());
    p.arming();
    p.step(20000);
    p.check_cancelled();
    p.check(ACP_STATE_ARMING, "arming");  // actual report outlives local request
    p.armed();
    p.check(ACP_STATE_ARMED_AWAY, "armed_away");
  }
  {
    Panel p;
    ticks = uint64_t(UINT32_MAX - 200) * 1000;
    p.beat();
    p.armed();
    assert(p.disarm("2345"));
    p.step(20000);
    p.check_cancelled();
    assert(writes == 0);
  }
  puts("PASS exhausted arm retries, authoritative arming, timer rollover");
  {
    Panel p;
    p.armed();
    assert(p.disarm("2345"));
    p.step(0);
    idle = false;
    p.step(500);
    assert(p.queued() == 4);
    idle = true;
    p.step(500);
    p.check_cancelled();
    assert(p.disarm("2345"));
    assert(p.queued() == 5);
    p.disarmed();
    p.check_cancelled();
  }
  {
    Panel p;
    p.set_trigger_outputs_mask(0);
    p.armed();
    p.output(3);
    p.check(ACP_STATE_ARMED_AWAY, "armed_away");
    p.disarmed();
    p.ac.arm_home();
    assert(p.is_arm_in_progress());
    assert(p.disarm("2345"));
    assert(!p.is_arm_in_progress() && p.is_disarm_in_progress());
    p.disarmed();
    p.check_cancelled();
  }
  puts("PASS late bus recovery, fresh request isolation, disabled mask and cancellation of arm wait");

  for (bool stay : {false, true}) {
    Panel p;
    idle = false;
    assert(stay ? p.arm_stay() : p.arm_away());
    assert(writes == 0);
    idle = true;
    p.step(349);
    assert(writes == 0);
    p.step(1);
    assert(writes > 0);
    const auto sent = writes;
    p.step(400);
    p.step(1600);
    p.step(20000);
    assert(writes == sent);
    p.check_cancelled();
  }
  {
    Panel p;
    edges = 0;
    assert(p.arm_stay());
    p.step(350);
    edges = -1;
    p.step(350);
    assert(writes > 0);
    p.arming();
    p.armed();
    p.check_cancelled();
  }
  for (int stop : {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}) {
    Panel p;
    idle = false;
    assert(p.arm_away());
    idle = true;
    if (stop == 0)
      p.step(1500);
    if (stop == 1)
      p.step(180000);
    if (stop == 2)
      p.local_key();
    if (stop == 3)
      p.arming();
    if (stop == 4)
      p.armed();
    if (stop == 5)
      p.disarmed();
    if (stop == 6)
      p.dropped();
    if (stop == 7)
      p.ac.disarm("2345");
    if (stop == 8)
      p.report(ARMED_STATE, {9, 9});
    if (stop == 10)
      p.report(MEMORY_DISPLAY, {0, 1});
    if (stop == 11)
      p.report(KEYPAD_STATE, {0, 2});
    if (stop == 9)
      p.step(1499);  // clock sync would cross the deadline
    p.check_cancelled();
    assert(writes == 0);
  }
  {
    Panel p;
    edges = 320;
    assert(!p.arm_away() && writes > 0);
    p.check_cancelled();
  }
  {
    Panel p;
    ticks = uint64_t(UINT32_MAX - 200) * 1000;
    p.beat();
    idle = false;
    assert(p.arm_stay());
    idle = true;
    p.step(1500);
    p.check_cancelled();
    assert(writes == 0);
  }
  puts("PASS bounded arm retries, cancellation, no duplicate after partial or complete send, no late replay");
  {
    Panel p;
    assert(!p.panel_time.has_state() && !p.screen.has_state());
    p.report(PANEL_CLOCK, {5, 5, 159, 45, 29, 2, 24});
    assert(p.panel_time.state == "Thu 29-02-2024 23:59:45");
    p.report(PANEL_CLOCK, {5, 5, 160, 0, 29, 2, 24});
    p.report(PANEL_CLOCK, {5, 5, 159, 60, 29, 2, 24});
    p.report(PANEL_CLOCK, {5, 5, 159, 15, 29, 2, 25});
    p.report(PANEL_CLOCK, {5, 5, 159, 15, 31, 4, 24});
    p.report(PANEL_CLOCK, {5, 5, 159, 15, 30, 4, 100});
    p.report(PANEL_CLOCK, {2, 0, 0});
    assert(p.panel_time.state == "Thu 29-02-2024 23:59:45");
    p.report(PANEL_CLOCK, {6, 0, 0, 0, 1, 3, 24});
    assert(p.panel_time.state == "Fri 01-03-2024 00:00:00");
    p.report(MEMORY_EVENT, {0, 1, 0x70, 0, 0, 0, 0, 1, 0});
    assert(p.screen.state == "No current faults");
    p.report(MEMORY_EVENT, {0, 2, 0x70, 0, 2, 0, 0, 1, 2});
    assert(p.screen.state == "Current faults - AC-fuse-O/P Fail");
    p.report(MEMORY_EVENT, {0, 2, 0x70, 0, 0, 0, 0, 1, 8});
    assert(p.screen.state == "Current faults - unrecognized report");
    p.report(MEMORY_EVENT, {0, 3, 0x6e, 0x3c, 0, 0x30, 0x61, 1, 0});
    assert(p.screen.state == "History #3 - AC power failed - est. 01-03-2024 08:00");
    assert(p.panel_time.state == "Fri 01-03-2024 00:00:00");
    p.report(MEMORY_EXIT, {0, 1});
    assert(p.screen.state == "MEM closed");
    p.report(MEMORY_EVENT, {0, 3, 0x19, 0, 0, 0, 0, 0, 0});
    assert(p.screen.state.find("time unknown") != std::string::npos);
    p.step(60000);
    assert(p.panel_time.state == "No recent clock report");
    assert(p.screen.state == "No recent MEM report");
    assert(writes == 0);
  }
  puts("PASS live date and time, bounds, leap day, fault display, estimated history, exit and stale data");
}

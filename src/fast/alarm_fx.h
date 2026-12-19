// alarm_fx.h — alarm screens: editor (two dot-bezels), repeat sheet, ringing, "snoozed" confirmation.
#pragma once
#include <stdint.h>

namespace alarmui {

// ---------------------------------------------------------------- editor
struct EditView {
  float t = 0;                         // animation clock, seconds since the screen opened
  float vis_h = 7, vis_m = 30;         // wheel positions in value units (Wheel::vis_h/vis_m)
  int   hour = 7, minute = 30;
  float act_h = 0, act_m = 0;          // ring activity 0..1
  float roll_h = 0, roll_m = 0;        // digit drop-in offsets -1..1
  int   ramp_level = 0, ramp_dir = 1;  // hold-to-ramp feedback
  bool  enabled = false;
  uint8_t days = 0x7F;
  int   minutes_until = -1;            // minutes to the next ring, -1 = none
  float sw = 0;                        // switch animation 0..1 (follow `enabled` with ~120 ms)
  float press_pill = 0, press_sw = 0, press_back = 0;   // press feedback 0..1
};
// Hit zones of the buttons (check these BEFORE feeding the touch to the wheel)
enum Hit : uint8_t { HIT_NONE, HIT_BACK, HIT_SWITCH, HIT_DAYS };
Hit edit_hit(float x, float y);
void edit_draw(const EditView &v, float dy = 0);
const char *days_label(uint8_t days, char *buf, int n);

// ---------------------------------------------------------------- repeat + snooze sheet
struct SheetView { float t = 0; uint8_t days = 0x7F; uint8_t snooze_min = 10; int press = -1; };   // press: index of the pressed element, -1 none
enum SheetHit : int8_t { SH_NONE = -1, SH_DAY0 = 0 /*..6*/, SH_ONCE = 7, SH_WEEKDAYS = 8, SH_DAILY = 9, SH_SNZ5 = 10, SH_SNZ10 = 11, SH_SNZ15 = 12, SH_BACK = 13 };
SheetHit sheet_hit(float x, float y);
void sheet_draw(const SheetView &v, float dy = 0);

// ---------------------------------------------------------------- ringing
struct RingView {
  float t = 0;                         // seconds since the ring started
  int   minutes = 450;                 // alarm time (0..1439)
  uint8_t days = 0x7F;
  int   snooze_min = 10, snooze_count = 0;
  float auto_left = 1;                 // 1 -> 0 over the 90 s auto-snooze window
  int   press = 0;                     // 0 none, 1 snooze, 2 dismiss
};
enum RingHit : uint8_t { RH_NONE, RH_SNOOZE, RH_DISMISS };
RingHit ringing_hit(float x, float y);
void ringing_draw(const RingView &v, float dy = 0);
constexpr float RING_PERIOD_S = 0.8f;  // keep the haptic pulse in step with this

// ---------------------------------------------------------------- "snoozed" confirmation (sleeping orb with dotted z's)
struct ToastView { float t = 0; int until_minutes = 0; };
void toast_draw(const ToastView &v, float dy = 0);

void init();
}  // namespace jetalarmui

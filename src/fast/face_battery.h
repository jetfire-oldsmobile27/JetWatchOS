// face_battery.h — permanent battery indicator of the main watch face ("badge"), reference implementation.
//
// One element, two poses, ONE anchor (120, 54):
//   Rest   (on battery)  small, quiet: battery capsule + "55%" (16/12 px), colour by level, optional eco leaf
//   Charge (USB present) the big green number that the charge animation lands on: cfx_draw_pct(120, 54, 0.72, 0x6DD58C)
//                        + a bolt hanging OUTSIDE the number group (the number itself never moves)
// The charge animation ends exactly in the Charge pose (constants live in charge_fx.h), so there is no second percent and no jump.
// While charge_fx runs, the badge draws nothing. Unplugging cross-fades Charge -> Rest in 0.45 s without flying over the clock.
#pragma once
#include <stdint.h>

namespace facebat {

struct Rect { int x0, y0, x1, y1; };
constexpr Rect DMG_CHARGE = {40, 30, 200, 82};   // the rect the firmware already used for the top percent; Rest is a subset of it
constexpr Rect DMG_REST   = {50, 44, 190, 64};
constexpr uint8_t LOW_PCT = 20, CRIT_PCT = 10, HYST = 3;   // <=20 yellow, <=10 red; leave the level only +3 higher (no flicker at the border)
enum class Level : uint8_t { Normal, Low, Critical };

struct Input {                 // one snapshot, filled by battery_poll() / ui_apply_power_save()
  uint8_t pct = 100;
  bool known = false;          // at least one successful AXP2101 read (b.ok && b.percent >= 0) within the last 10 s
  bool usb = false;            // VBUS present (NOT "charging")
  bool charging = false;
  bool power_save = false;     // power_save_on
};

class Badge {
 public:
  // State change. Returns how many damage rects (0..2) were written to out[]. Never asks for a full-screen redraw.
  int update(const Input &in, bool anim_active, bool face_visible, Rect out[2]);
  void anim_started() { anim_ = true; }
  void anim_finished() { anim_ = false; pose_ = 1.f; bolt_ = 0.f; }   // the permanent badge continues from the animation's last frame
  void snap();                                                         // wake / dock exit / boot: no transition
  int tick(float dt, Rect out[2]);                                     // 60 Hz; returns a rect only while a transition is running
  void draw(float a, float dy = 0) const;                              // honours alpha and dy like the rest of draw_face()

  // introspection for tests / previews
  const Input &input() const { return in_; }
  Level level() const { return level_; }
  float pose() const { return pose_; }
  float bolt() const { return bolt_; }
  void debug_set(const Input &in, float pose, float bolt) { in_ = in; pose_ = pose; bolt_ = bolt; level_ = Level::Normal; update_level(); }
  void debug_rest_cy(float y) { rest_cy_ = y; }

 private:
  void update_level();
  float target_pose() const { return in_.usb ? 1.f : 0.f; }
  float target_bolt() const { return in_.usb ? (in_.charging ? 1.f : 0.45f) : 0.f; }
  void draw_charge(float alpha, float scale, float dy) const;
  void draw_rest(float alpha, float dy) const;

  Input in_; Level level_ = Level::Normal; bool anim_ = false;
  float pose_ = 0.f, bolt_ = 0.f, rest_cy_ = 54.f;
};

}  // namespace facebat

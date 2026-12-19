// alarm_wheel.h — two-ring time wheel ("hours" outer, "minutes" inner): touch logic only, no drawing, no platform deps.
//
// Gestures (one touch = exactly one of them):
//   DRAG   press on a ring and move > 7 px  -> the ring follows the finger 1:1 (angle), with magnetic detents
//   TAP    press + release < 0.32 s, no move -> the ring rolls so that the tapped tick lands under the pointer
//   RAMP   press and HOLD still >= 0.32 s    -> the ring keeps rolling towards the side you hold (right = later,
//                                               left = earlier) and GETS FASTER the longer you hold (4 levels).
//                                               Lifting the finger stops it on the exact value: no coasting, no overshoot.
// There is deliberately no inertia: a value never moves after the finger has left the glass.
//
// Orientation: numbers increase CLOCKWISE like on a clock face; the ring follows the finger, so a counter-clockwise
// swipe at the top of the ring gives a later time (like scrubbing a timeline).  tick i sits at angle (i - vis) * step.
#pragma once
#include <math.h>
#include <stdint.h>

namespace jetalarm {

struct Touch { bool down = false, pressed = false, released = false; float x = 0, y = 0; };
enum class RingId : uint8_t { None, Hours, Minutes };
enum class Mode : uint8_t { Idle, Press, Drag, Ramp, GoTo };
enum class Hap : uint8_t { None, Tick, Bump, Click, Gear };   // Tick: minute detent, Bump: hour detent, Click: landing, Gear: ramp level up

class Wheel {
 public:
  static constexpr float CX = 120.f, CY = 120.f;
  static constexpr float R_H = 94.f, R_M = 68.f;               // dot-ring radii (drawing)
  static constexpr float H_IN = 82.f, H_OUT = 108.f;           // capture band of the hours ring   (26 px wide)
  static constexpr float M_IN = 54.f, M_OUT = 82.f;            // capture band of the minutes ring (28 px wide)
  static constexpr float DRAG_PX = 7.f, HOLD_S = 0.32f;
  static constexpr float PI_ = 3.14159265f;

  void set(int h, int m) { r_[0].set(h % 24); r_[1].set(m % 60); mode_ = Mode::Idle; }
  int hour() const { return r_[0].value(); }
  int minute() const { return r_[1].value(); }
  int minutes_of_day() const { return hour() * 60 + minute(); }

  // ---- drawing inputs
  float vis_h() const { return norm(r_[0].vis(), 24); }
  float vis_m() const { return norm(r_[1].vis(), 60); }
  float act_h() const { return r_[0].act; }
  float act_m() const { return r_[1].act; }
  float roll_h() const { return r_[0].roll; }               // -1..1, digit "drop-in" offset, decays by itself
  float roll_m() const { return r_[1].roll; }
  int ramp_level() const { return mode_ == Mode::Ramp ? level_ : 0; }
  int ramp_dir() const { return dir_; }
  RingId active() const { return (mode_ == Mode::Idle) ? RingId::None : ring_; }
  Mode mode() const { return mode_; }
  bool animating() const {                                   // true while the next frame will look different
    return mode_ != Mode::Idle || fabsf((float)(r_[0].acc - r_[0].cur)) > 1e-3f || fabsf((float)(r_[1].acc - r_[1].cur)) > 1e-3f ||
           r_[0].act > 0.01f || r_[1].act > 0.01f || fabsf(r_[0].roll) > 0.02f || fabsf(r_[1].roll) > 0.02f;
  }
  bool take_commit() { const bool c = commit_; commit_ = false; return c; }   // gesture finished with a changed value -> save
  Hap take_hap() { const Hap h = hap_; hap_ = Hap::None; return h; }
  static RingId hit(float x, float y) {
    const float r = hypotf(x - CX, y - CY);
    if (r >= H_IN && r < H_OUT) return RingId::Hours;
    if (r >= M_IN && r < H_IN) return RingId::Minutes;
    return RingId::None;
  }

  void update(const Touch &t, float dt) {
    clock_ += dt; cool_ -= dt;
    for (auto &r : r_) r.roll *= expf(-dt * 16.f);
    if (t.pressed && mode_ == Mode::Idle) {
      const RingId id = hit(t.x, t.y);
      if (id != RingId::None) { ring_ = id; mode_ = Mode::Press; x0_ = t.x; y0_ = t.y; t_down_ = clock_; prev_a_ = ang(t.x, t.y); changed_ = false; level_ = 0; }
    }
    RingState &r = rs();
    switch (mode_) {
      case Mode::Press:
        if (!t.down) { tap(t.x, t.y); }
        else if (hypotf(t.x - x0_, t.y - y0_) > DRAG_PX) {
          // the first 7 px are owed to the ring: it catches up to be exactly under the finger within ~0.1 s (strict 1:1, no hop)
          mode_ = Mode::Drag; const float a = ang(t.x, t.y); float d = a - prev_a_;
          while (d > PI_) d -= 2 * PI_;
          while (d < -PI_) d += 2 * PI_;
          catch_ = -(double)(d / (2 * PI_) * r.N); prev_a_ = a; }
        else if (clock_ - t_down_ >= HOLD_S && fabsf(t.x - CX) > 10.f) { mode_ = Mode::Ramp; dir_ = t.x > CX ? +1 : -1; ramp_t_ = 0; level_ = 1; hap(Hap::Gear, true); }
        break;
      case Mode::Drag: {
        if (!t.down) { r.acc += catch_; catch_ = 0; latch(); finish(); break; }
        { const double c = catch_ * (1.0 - exp(-dt / 0.045)); r.acc += c; catch_ -= c; }
        const float a = ang(t.x, t.y); float d = a - prev_a_;
        while (d > PI_) d -= 2 * PI_;
        while (d < -PI_) d += 2 * PI_;
        prev_a_ = a;
        r.acc -= (double)(d / (2 * PI_) * r.N);              // ring follows the finger: clockwise motion lowers the reading
        latch();
        break; }
      case Mode::Ramp: {
        if (!t.down) { finish(); break; }
        if (hypotf(t.x - x0_, t.y - y0_) > 12.f) { mode_ = Mode::Drag; prev_a_ = ang(t.x, t.y); catch_ = 0; level_ = 0; break; }
        ramp_t_ += dt;
        const int lv = ramp_t_ < 0.9f ? 1 : ramp_t_ < 2.0f ? 2 : ramp_t_ < 3.4f ? 3 : 4;
        if (lv != level_) { level_ = lv; hap(Hap::Gear, true); }
        static const float RATE_M[5] = {0, 3.f, 8.f, 16.f, 30.f}, RATE_H[5] = {0, 1.5f, 3.f, 6.f, 10.f};
        r.acc += (double)(dir_ * (ring_ == RingId::Hours ? RATE_H[level_] : RATE_M[level_]) * dt);
        latch();
        break; }
      case Mode::GoTo: {
        r.acc += (r.target - r.acc) * (1.0 - exp(-dt / 0.055));
        latch();
        if (fabs(r.target - r.acc) < 0.03) { r.acc = r.target; latch(); hap(Hap::Click, true); finish(); }
        break; }
      case Mode::Idle: {                                         // settle after a gesture: acc -> latched value
        for (auto &q : r_) if (q.acc != (double)q.cur) { q.acc += ((double)q.cur - q.acc) * (1.0 - exp(-dt / 0.035)); if (fabs(q.acc - q.cur) < 1e-3) q.acc = (double)q.cur; }
        break; }
    }
    // activity glow follows the active ring
    for (int i = 0; i < 2; i++) {
      const bool on = mode_ != Mode::Idle && ring_ == (i == 0 ? RingId::Hours : RingId::Minutes);
      r_[i].act += ((on ? 1.f : 0.f) - r_[i].act) * fminf(1.f, dt * 14.f);
    }
    if (mode_ == Mode::Idle) for (auto &q : r_) q.norm();
  }

 private:
  struct RingState {
    int N; float g; double acc = 0, target = 0; long cur = 0; float act = 0, roll = 0;
    void set(int v) { cur = v; acc = v; target = v; }
    int value() const { long v = cur % N; if (v < 0) v += N; return (int)v; }
    float vis() const {                                          // magnetic detent curve: sticks at the detents, snaps through between them
      float f = (float)(acc - cur), a = fabsf(f); a = a > 0.6f ? 0.6f : a;
      return (float)cur + (f < 0 ? -1.f : 1.f) * 0.5f * powf(2.f * a, g);
    }
    void norm() { while (cur >= N) { cur -= N; acc -= N; target -= N; } while (cur < 0) { cur += N; acc += N; target += N; } }
  };
  RingState r_[2] = {{24, 2.4f}, {60, 2.0f}};
  RingState &rs() { return r_[ring_ == RingId::Minutes ? 1 : 0]; }
  static float norm(float v, int n) { while (v < 0) v += n; while (v >= n) v -= n; return v; }
  static float ang(float x, float y) { return atan2f(x - CX, CY - y); }

  void latch() {                                                 // hysteresis 0.58 so a trembling finger on a boundary does not chatter
    RingState &r = rs();
    while (r.acc - r.cur > 0.58) { r.cur++; stepped(+1); }
    while (r.acc - r.cur < -0.58) { r.cur--; stepped(-1); }
  }
  void stepped(int dir) {
    RingState &r = rs(); changed_ = true; r.roll = (float)dir;
    hap(ring_ == RingId::Hours ? Hap::Bump : Hap::Tick, false);
  }
  void hap(Hap h, bool force) {
    if (!force && cool_ > 0) return;                            // <= 1 detent haptic per 28 ms (DRV2605 cannot play them faster anyway)
    hap_ = h; cool_ = 0.028f;
  }
  void tap(float x, float y) {
    RingState &r = rs();
    const float phi = ang(x, y), step = 2 * PI_ / r.N; const int delta = (int)lroundf(phi / step);   // right of the pointer = later
    if (delta == 0) { finish(); return; }
    r.target = (double)r.cur + delta; mode_ = Mode::GoTo;
  }
  void finish() { mode_ = Mode::Idle; if (changed_) commit_ = true; changed_ = false; level_ = 0; }

  Mode mode_ = Mode::Idle; RingId ring_ = RingId::Hours; float clock_ = 0, cool_ = 0, x0_ = 0, y0_ = 0, t_down_ = 0, prev_a_ = 0, ramp_t_ = 0; double catch_ = 0;
  int level_ = 0, dir_ = 1; bool changed_ = false, commit_ = false; Hap hap_ = Hap::None;
};

}  // namespace jetalarm

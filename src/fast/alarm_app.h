// alarm_app.h — glue: wheel + scheduler + screens, driven by the firmware's loop().  Platform calls are injected,
// so the same code runs on the watch and in hostsim.  Replaces the old draw_detail_alarm()/drag handler/ringing block.
#pragma once
#include "alarm_core.h"
#include "alarm_fx.h"
#include "alarm_wheel.h"

namespace alarmui {

struct Platform {                                           // bind these to the real firmware functions
  jetalarm::Clock (*clock)() = nullptr;                        // epoch + tm_gmtoff of localtime_r
  uint32_t (*ms)() = nullptr;                               // jet_ms()
  void (*haptic)(jetalarm::Hap) = nullptr;                     // Tick -> haptics_tick, Bump -> haptics_bump, Click -> haptics_click, Gear -> haptics_notify
  void (*haptic_alarm)() = nullptr;                         // haptics_alarm(): one pulse; called every RING_PERIOD_S while ringing
  void (*persist)(const jetalarm::Config &, int64_t snoozed_until) = nullptr;   // NVS: min, days, en, snooze, snoozed_until
  void (*damage)(int x0, int y0, int x1, int y1) = nullptr; // jet_damage
  void (*damage_all)() = nullptr;                           // jet_damage_all (screen change only)
  void (*wake_display)() = nullptr;                         // wake the panel when the alarm rings
  void (*leave)() = nullptr;                                // ui_back()
};
struct Input { jetalarm::Touch touch; bool tap = false; float dt = 0.016f; };   // tap = jet_finger.tap (button taps)

class App {
 public:
  enum class Page : uint8_t { Closed, Edit, Sheet, Ring, Toast };
  explicit App(const Platform &p) : p_(p) {}
  void begin(const jetalarm::Config &c, int64_t snoozed_until) { eng_.begin(c, snoozed_until, p_.clock()); }

  // open/close the editor screen (launcher card -> SC_DETAIL, APP_ALARM)
  void open() { page_ = Page::Edit; t_ = 0; wheel_.set(eng_.cfg().minutes / 60, eng_.cfg().minutes % 60); sw_ = eng_.cfg().enabled ? 1.f : 0.f; hit_ = HIT_NONE; p_.damage_all(); }
  void close() { commit_wheel(); if (page_ != Page::Ring) page_ = Page::Closed; }      // call from ui_back()/side button/app switch: nothing is lost mid-gesture

  // call EVERY loop(), also while the screen is off (the scheduler lives here)
  void loop(const Input &in) {
    const jetalarm::Clock c = p_.clock(); const uint32_t ms = p_.ms();
    const jetalarm::Event ev = eng_.tick(c, ms);
    if (ev == jetalarm::Event::Ring) { page_ = Page::Ring; rt_ = 0; beat_ = 0; press_ = 0; p_.wake_display(); p_.damage_all(); p_.haptic_alarm(); }
    else if (ev == jetalarm::Event::AutoSnooze) { page_ = Page::Closed; p_.damage_all(); }       // nobody there: go quiet, ring again later
    else if (ev == jetalarm::Event::Missed) { page_ = Page::Closed; p_.damage_all(); }
    flush();
    t_ += in.dt;
    switch (page_) {
      case Page::Ring: ring_loop(in, c); break;
      case Page::Toast: toast_t_ += in.dt; p_.damage(20, 40, 220, 215); if (toast_t_ > 1.6f) { page_ = Page::Closed; p_.damage_all(); } break;
      case Page::Edit: edit_loop(in, c); break;
      case Page::Sheet: sheet_loop(in, c); break;
      default: break;
    }
  }
  bool visible() const { return page_ != Page::Closed; }
  bool ringing() const { return page_ == Page::Ring; }
  bool modal() const { return page_ == Page::Ring || page_ == Page::Toast; }
  Page page() const { return page_; }
  // Debug/serial hooks: force a ring now and stop the active ring/toast.
  void force_ring() {
    eng_.force_ring(p_.ms()); page_ = Page::Ring; rt_ = 0; beat_ = 0; press_ = 0;
    p_.wake_display(); p_.damage_all(); p_.haptic_alarm();
  }
  void dismiss_current() {
    eng_.dismiss(p_.clock()); page_ = Page::Closed; p_.damage_all(); flush();
  }
  void flush_now() { persist(); }
  void draw(float dy = 0) {
    const jetalarm::Clock c = p_.clock();
    switch (page_) {
      case Page::Edit: { EditView v; v.t = t_; v.vis_h = wheel_.vis_h(); v.vis_m = wheel_.vis_m(); v.hour = wheel_.hour(); v.minute = wheel_.minute();
        v.act_h = wheel_.act_h(); v.act_m = wheel_.act_m(); v.roll_h = wheel_.roll_h(); v.roll_m = wheel_.roll_m(); v.ramp_level = wheel_.ramp_level(); v.ramp_dir = wheel_.ramp_dir();
        v.enabled = eng_.cfg().enabled; v.days = eng_.cfg().days; v.sw = sw_; v.press_pill = pp_; v.press_sw = ps_; v.press_back = pb_;
        v.minutes_until = v.enabled ? jetalarm::Engine::preview_minutes_until(c, wheel_.minutes_of_day(), v.days) : -1;     // live while turning
        edit_draw(v, dy); break; }
      case Page::Sheet: { SheetView v; v.t = t_; v.days = eng_.cfg().days; v.snooze_min = eng_.cfg().snooze_min; v.press = sheet_press_; sheet_draw(v, dy); break; }
      case Page::Ring: { RingView v; v.t = rt_; v.minutes = eng_.cfg().minutes; v.days = eng_.cfg().days; v.snooze_min = eng_.cfg().snooze_min; v.snooze_count = eng_.snooze_count();
        v.auto_left = 1.f - (float)eng_.ring_elapsed_ms(p_.ms()) / (float)jetalarm::kAutoSnoozeMs; v.press = press_; ringing_draw(v, dy); break; }
      case Page::Toast: { ToastView v; v.t = toast_t_; v.until_minutes = toast_until_; toast_draw(v, dy); break; }
      default: break;
    }
  }
  jetalarm::Engine &engine() { return eng_; }

 private:
  void persist() { p_.persist(eng_.cfg(), eng_.snoozed_until()); }
  void flush() { if (eng_.take_dirty()) persist(); }                                      // the engine knows when something worth saving changed
  void commit_wheel() {
    const int m = wheel_.minutes_of_day();
    if (page_ == Page::Edit && m != eng_.cfg().minutes) {
      eng_.set_time((uint16_t)m, p_.clock());
      if (!eng_.cfg().enabled) { eng_.set_enabled(true, p_.clock()); p_.haptic(jetalarm::Hap::Click); }   // setting a time means "I want it": switch the alarm on
      flush();
    }
  }
  void haps() { const jetalarm::Hap h = wheel_.take_hap(); if (h != jetalarm::Hap::None) p_.haptic(h); }

  void edit_loop(const Input &in, const jetalarm::Clock &c) {
    jetalarm::Touch t = in.touch;
    if (t.pressed) hit_ = edit_hit(t.x, t.y);
    const bool on_button = hit_ != HIT_NONE;
    if (on_button) { t.pressed = false; t.down = false; t.released = false; }            // the wheel never sees a touch that started on a button
    pb_ = (hit_ == HIT_BACK && in.touch.down) ? 1.f : pb_ * 0.7f; ps_ = (hit_ == HIT_SWITCH && in.touch.down) ? 1.f : ps_ * 0.7f; pp_ = (hit_ == HIT_DAYS && in.touch.down) ? 1.f : pp_ * 0.7f;
    if (in.tap && on_button) {
      if (hit_ == HIT_BACK) { commit_wheel(); p_.leave(); }
      else if (hit_ == HIT_SWITCH) { commit_wheel(); eng_.set_enabled(!eng_.cfg().enabled, c); p_.haptic(jetalarm::Hap::Click); flush(); }
      else if (hit_ == HIT_DAYS) { commit_wheel(); page_ = Page::Sheet; t_ = 0; sheet_press_ = -1; p_.damage_all(); }
    }
    if (!in.touch.down && !in.touch.pressed) hit_ = HIT_NONE;
    wheel_.update(t, in.dt); haps();
    if (wheel_.take_commit()) commit_wheel();                                            // save when the finger lifts, never per tick
    sw_ += ((eng_.cfg().enabled ? 1.f : 0.f) - sw_) * (in.dt * 14.f > 1.f ? 1.f : in.dt * 14.f);
    if (wheel_.animating() || pb_ > 0.02f || ps_ > 0.02f || pp_ > 0.02f || fabsf(sw_ - (eng_.cfg().enabled ? 1.f : 0.f)) > 0.01f) p_.damage(10, 10, 230, 230);
  }
  void sheet_loop(const Input &in, const jetalarm::Clock &c) {
    const bool was_press = sheet_press_ != SH_NONE;
    if (in.touch.pressed) sheet_press_ = sheet_hit(in.touch.x, in.touch.y);
    if (!in.touch.down) { if (in.tap && sheet_press_ != SH_NONE) {
      jetalarm::Config cf = eng_.cfg(); const int h = sheet_press_;
      if (h == SH_BACK) { page_ = Page::Edit; t_ = 0; p_.damage_all(); }
      else if (h >= SH_DAY0 && h <= 6) eng_.set_days(cf.days ^ (1 << h), c);
      else if (h == SH_ONCE) eng_.set_days(0, c);
      else if (h == SH_WEEKDAYS) eng_.set_days(jetalarm::DAYS_WEEKDAYS, c);
      else if (h == SH_DAILY) eng_.set_days(jetalarm::DAYS_ALL, c);
      else if (h >= SH_SNZ5 && h <= SH_SNZ15) eng_.set_snooze((uint8_t)(h == SH_SNZ5 ? 5 : h == SH_SNZ10 ? 10 : 15));
      if (h != SH_BACK) { p_.haptic(jetalarm::Hap::Click); flush(); } }
      sheet_press_ = -1; }
    // Sheet is static: redraw only on press/release/tap, not at 60 Hz.
    if (in.touch.pressed || in.tap || was_press) p_.damage(0, 0, 240, 240);
  }
  void ring_loop(const Input &in, const jetalarm::Clock &c) {
    rt_ += in.dt; p_.damage_all();                                                       // the whole screen pulses; ~30 fps is enough here
    const int beats = (int)(rt_ / RING_PERIOD_S);
    if (beats != beat_) { beat_ = beats; p_.haptic_alarm(); }                            // vibration in step with the dot-wave
    if (in.touch.pressed) press_ = ringing_hit(in.touch.x, in.touch.y);
    if (!in.touch.down) {
      if (in.tap && press_ == RH_SNOOZE) { eng_.snooze(c); toast_until_ = (int)(((eng_.snoozed_until() + c.tz_off_s) / 60) % 1440); page_ = Page::Toast; toast_t_ = 0; flush(); p_.haptic(jetalarm::Hap::Click); p_.damage_all(); }
      else if (in.tap && press_ == RH_DISMISS) { eng_.dismiss(c); flush(); page_ = Page::Closed; p_.haptic(jetalarm::Hap::Click); p_.damage_all(); }
      if (page_ == Page::Ring) press_ = 0;
    }
  }

  Platform p_; jetalarm::Engine eng_; jetalarm::Wheel wheel_; Page page_ = Page::Closed;
  float t_ = 0, rt_ = 0, toast_t_ = 0, sw_ = 0, pp_ = 0, ps_ = 0, pb_ = 0; int beat_ = 0, press_ = 0, sheet_press_ = -1, toast_until_ = 0; Hit hit_ = HIT_NONE;
};

}  // namespace jetalarmui

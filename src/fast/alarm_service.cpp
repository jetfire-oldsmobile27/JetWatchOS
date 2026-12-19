// alarm_service.cpp — NVS + platform glue for alarm_app.h.
//
// The scheduler, repeat-day mask, snooze and auto-snooze live in alarm_core.h;
// the editor/sheet/ring screens live in alarm_fx.cpp and alarm_app.h.  This
// file only supplies the firmware callbacks and persists Config + snoozed_until.
#include "alarm_service.h"

#include <Preferences.h>
#include <time.h>

#include <optional>

#include "gfx/jet.h"
#include "haptics_service.h"

namespace {
Preferences s_prefs;
alarmui::Platform s_platform;
std::optional<alarmui::App> s_app;
void (*s_wake_display)() = nullptr;
void (*s_leave)() = nullptr;

jetalarm::Clock current_clock() {
  const time_t t = time(nullptr);
  struct tm lt {};
  localtime_r(&t, &lt);
  // Newlib's struct tm has no tm_gmtoff; parse the current TZ offset from %z.
  int32_t off = 0;
  char z[8] = {};
  if (strftime(z, sizeof(z), "%z", &lt) == 5 && (z[0] == '+' || z[0] == '-')) {
    const int hh = (z[1] - '0') * 10 + (z[2] - '0');
    const int mm = (z[3] - '0') * 10 + (z[4] - '0');
    off = (z[0] == '-' ? -1 : 1) * (hh * 3600 + mm * 60);
  } else {
    // Newlib without %z: interpret the UTC fields as local and take the delta.
    struct tm gt {};
    gmtime_r(&t, &gt);
    const time_t as_local = mktime(&gt);
    if (as_local > 0) off = (int32_t)((int64_t)t - (int64_t)as_local);
  }
  return jetalarm::Clock{(int64_t)t, off};
}

void cb_wake_display() {
  if (s_wake_display) s_wake_display();
}

void cb_leave() {
  if (s_leave) s_leave();
}

void cb_haptic(jetalarm::Hap h) {
  switch (h) {
    case jetalarm::Hap::Tick: haptics_tick(); break;
    case jetalarm::Hap::Bump: haptics_bump(); break;
    case jetalarm::Hap::Click: haptics_click(); break;
    case jetalarm::Hap::Gear: haptics_notify(); break;
    case jetalarm::Hap::None: break;
  }
}

void cb_haptic_alarm() {
  haptics_alarm();
}

void cb_persist(const jetalarm::Config &c, int64_t snoozed_until) {
  s_prefs.putUShort("min", c.minutes);
  s_prefs.putUChar("days", c.days);
  s_prefs.putBool("en", c.enabled);
  s_prefs.putUChar("snooze", c.snooze_min);
  s_prefs.putLong64("snoozed", snoozed_until);
}

void cb_damage(int x0, int y0, int x1, int y1) { jet_damage(x0, y0, x1, y1); }
void cb_damage_all() { jet_damage_all(); }
}  // namespace

void alarm_set_ui_hooks(void (*wake_display)(), void (*leave)()) {
  s_wake_display = wake_display;
  s_leave = leave;
}

bool alarm_begin() {
  s_prefs.begin("alarm", false);
  jetalarm::Config cfg;
  cfg.minutes = s_prefs.getUShort("min", 7 * 60);
  if (cfg.minutes >= 1440) cfg.minutes = 7 * 60;
  // Old firmware had no "days": keep its "daily until switched off" behaviour.
  cfg.days = s_prefs.getUChar("days", jetalarm::DAYS_ALL) & 0x7F;
  cfg.enabled = s_prefs.getBool("en", false);
  cfg.snooze_min = s_prefs.getUChar("snooze", 10);
  if (cfg.snooze_min != 5 && cfg.snooze_min != 10 && cfg.snooze_min != 15) cfg.snooze_min = 10;
  const int64_t snoozed = s_prefs.getLong64("snoozed", 0);

  s_platform.clock = current_clock;
  s_platform.ms = jet_ms;
  s_platform.haptic = cb_haptic;
  s_platform.haptic_alarm = cb_haptic_alarm;
  s_platform.persist = cb_persist;
  s_platform.damage = cb_damage;
  s_platform.damage_all = cb_damage_all;
  s_platform.wake_display = cb_wake_display;
  s_platform.leave = cb_leave;

  s_app.emplace(s_platform);
  s_app->begin(cfg, snoozed);
  JET_LOG("alarm: %02u:%02u %s days=0x%02X snooze=%u tz=%d\n",
          cfg.minutes / 60, cfg.minutes % 60, cfg.enabled ? "on" : "off",
          cfg.days, cfg.snooze_min, (int)current_clock().tz_off_s);
  return true;
}

void alarm_loop(const alarmui::Input &in) {
  if (s_app) s_app->loop(in);
}
void alarm_open() {
  if (s_app) s_app->open();
}
void alarm_close() {
  if (s_app) s_app->close();
}
void alarm_draw(float dy) {
  if (s_app) s_app->draw(dy);
}
bool alarm_visible() { return s_app && s_app->visible(); }
bool alarm_modal() { return s_app && s_app->modal(); }
bool alarm_ringing() { return s_app && s_app->ringing(); }

uint16_t alarm_minutes() { return s_app ? s_app->engine().cfg().minutes : 7 * 60; }
uint8_t alarm_days() { return s_app ? s_app->engine().cfg().days : jetalarm::DAYS_ALL; }
uint8_t alarm_snooze_min() { return s_app ? s_app->engine().cfg().snooze_min : 10; }
bool alarm_enabled() { return s_app && s_app->engine().cfg().enabled; }
int64_t alarm_snoozed_until() { return s_app ? s_app->engine().snoozed_until() : 0; }
int alarm_snooze_count() { return s_app ? s_app->engine().snooze_count() : 0; }
int32_t alarm_minutes_until() {
  return s_app ? s_app->engine().minutes_until(current_clock()) : -1;
}
void alarm_debug_report() {
  if (!s_app) {
    JET_LOG("alarm: no app\n");
    return;
  }
  const auto &e = s_app->engine();
  const jetalarm::Clock c = current_clock();
  JET_LOG("alarm: now=%lld tz=%d min=%u en=%d days=0x%02X state=%d next=%lld until=%d snooze=%lld\n",
          (long long)c.epoch, (int)c.tz_off_s, (unsigned)e.cfg().minutes,
          e.cfg().enabled ? 1 : 0, (unsigned)e.cfg().days, (int)e.state(),
          (long long)e.next_fire(), (int)e.minutes_until(c),
          (long long)e.snoozed_until());
}

void alarm_set_minutes(uint16_t m) {
  if (s_app) s_app->engine().set_time(m, current_clock());
}
void alarm_set_enabled(bool on) {
  if (!s_app) return;
  s_app->engine().set_enabled(on, current_clock());
  s_app->flush_now();
}
void alarm_set_days(uint8_t days) {
  if (!s_app) return;
  s_app->engine().set_days(days, current_clock());
  s_app->flush_now();
}
void alarm_set_snooze(uint8_t minutes) {
  if (!s_app) return;
  s_app->engine().set_snooze(minutes);
  s_app->flush_now();
}
void alarm_flush() {
  if (s_app) s_app->flush_now();
}
void alarm_dismiss() {
  if (s_app) s_app->dismiss_current();
}
void alarm_force_ring() {
  if (s_app) s_app->force_ring();
}

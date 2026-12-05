// alarm_service.cpp — будильник JetWatchOS.
#include "alarm_service.h"

#include <Arduino.h>
#include <Preferences.h>
#include <time.h>

#include "gfx/jet.h"

static Preferences s_prefs;
static uint16_t s_minutes = 7 * 60;
static bool s_enabled;
static bool s_ringing;
static int32_t s_fired_day = -1;

static int32_t day_key() {
  const time_t t = time(nullptr);
  if (t < 1735689600) return -1;
  struct tm tm;
  localtime_r(&t, &tm);
  return (int32_t)(tm.tm_year + 1900) * 400 + tm.tm_yday;
}

static void save() {
  s_prefs.putUShort("min", s_minutes);
  s_prefs.putBool("en", s_enabled);
  s_prefs.putInt("fired", s_fired_day);
}

bool alarm_begin() {
  s_prefs.begin("alarm", false);
  s_minutes = s_prefs.getUShort("min", 7 * 60);
  if (s_minutes >= 1440) s_minutes = 7 * 60;
  s_enabled = s_prefs.getBool("en", false);
  s_fired_day = s_prefs.getInt("fired", -1);
  s_ringing = false;
  JET_LOG("alarm: %02u:%02u %s\n", s_minutes / 60, s_minutes % 60, s_enabled ? "on" : "off");
  return true;
}

void alarm_tick() {
  if (s_ringing || !s_enabled) return;
  const time_t t = time(nullptr);
  if (t < 1735689600) return;
  struct tm tm;
  localtime_r(&t, &tm);
  const int32_t d = day_key();
  if (d == s_fired_day) return;
  if (tm.tm_hour * 60 + tm.tm_min == (int)s_minutes) {
    s_ringing = true;
    s_fired_day = d;
    save();
    JET_LOG("alarm: ringing\n");
  }
}

uint16_t alarm_minutes() { return s_minutes; }
bool alarm_enabled() { return s_enabled; }
bool alarm_ringing() { return s_ringing; }

void alarm_set_minutes(uint16_t m) {
  s_minutes = m % 1440;
}

void alarm_set_enabled(bool on) {
  s_enabled = on;
  if (on) {
    // если время уже прошло сегодня — не звоним сразу, ждём следующий день
    const time_t t = time(nullptr);
    if (t >= 1735689600) {
      struct tm tm;
      localtime_r(&t, &tm);
      if (tm.tm_hour * 60 + tm.tm_min >= (int)s_minutes) s_fired_day = day_key();
      else s_fired_day = -1;
    }
  }
  save();
}

void alarm_flush() {
  save();
}

void alarm_force_ring() {
  s_ringing = true;
}

void alarm_dismiss() {
  s_ringing = false;
  s_enabled = false;
  save();
  JET_LOG("alarm: dismissed\n");
}

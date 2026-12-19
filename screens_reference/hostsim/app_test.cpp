#define HOSTSIM
#include "../alarm_fx.cpp"
#include "../alarm_app.h"
#include <vector>
using namespace alarmui;
static alarm::Clock g_clock{1772409600 + 6 * 3600 + 58 * 60, 0}; static uint32_t g_ms = 1000;
static std::vector<std::string> LOG; static int g_persist = 0, g_leave = 0, g_alarm_hap = 0, g_wake = 0;
static int bad = 0;
#define CHECK(c, msg) do { if (!(c)) { printf("  FAIL: %s\n", msg); bad++; } else printf("  ok:   %s\n", msg); } while (0)
static alarm::Config g_saved; static int64_t g_saved_snz;
int main() {
  Platform p; p.clock = [] { return g_clock; }; p.ms = [] { return g_ms; }; p.haptic = [](alarm::Hap) {}; p.haptic_alarm = [] { g_alarm_hap++; };
  p.persist = [](const alarm::Config &c, int64_t s) { g_persist++; g_saved = c; g_saved_snz = s; }; p.damage = [](int, int, int, int) {}; p.damage_all = [] {}; p.wake_display = [] { g_wake++; }; p.leave = [] { g_leave++; };
  App app(p); alarm::Config cf; cf.minutes = 7 * 60; cf.enabled = true; cf.days = alarm::DAYS_WEEKDAYS; app.begin(cf, 0);
  auto frame = [&](alarm::Touch t, bool tap = false, float dt = 1.f / 60) { Input in; in.touch = t; in.tap = tap; in.dt = dt; g_ms += (uint32_t)(dt * 1000 + 0.5f); g_clock.epoch += 0; app.loop(in); };
  auto tickSec = [&](int s) { for (int i = 0; i < s; i++) { g_clock.epoch += 1; g_ms += 1000; Input in; app.loop(in); } };
  alarm::Touch none;
  printf("1) open editor, drag minutes +10 (counter-clockwise 60 deg), release: saved once, hour untouched\n"); app.open(); int p0 = g_persist;
  { float x = 120, y = 120 - 68; alarm::Touch t; t.pressed = true; t.down = true; t.x = x; t.y = y; frame(t); t.pressed = false;
    for (int i = 1; i <= 40; i++) { float a = -(60.f * i / 40) * 3.14159265f / 180.f; t.x = 120 + sinf(a) * 68; t.y = 120 - cosf(a) * 68; frame(t); }
    CHECK(g_persist == p0, "nothing saved while the finger is down"); t.down = false; t.released = true; frame(t, false); t.released = false; for (int i = 0; i < 30; i++) frame(none); }
  CHECK(g_persist == p0 + 1 && g_saved.minutes == 7 * 60 + 10, "saved exactly once on release: 07:10"); 
  printf("2) tap the switch: alarm off, saved; tap again: on\n"); { alarm::Touch t; t.pressed = true; t.down = true; t.x = 190; t.y = 26; frame(t); t.pressed = false; t.down = false; t.released = true; frame(t, true); t.released = false; for (int i = 0; i < 5; i++) frame(none); }
  CHECK(!g_saved.enabled, "disabled and saved");
  { alarm::Touch t; t.pressed = true; t.down = true; t.x = 190; t.y = 26; frame(t); t.pressed = false; t.down = false; t.released = true; frame(t, true); t.released = false; for (int i = 0; i < 5; i++) frame(none); } CHECK(g_saved.enabled, "enabled again");
  printf("3) a tap on the days pill opens the sheet; Sat chip toggles; back returns\n"); { alarm::Touch t; t.pressed = true; t.down = true; t.x = 120; t.y = 155; frame(t); t.pressed = false; t.down = false; t.released = true; frame(t, true); t.released = false; frame(none); }
  { alarm::Touch t; t.pressed = true; t.down = true; t.x = (108.f + 12.f); t.y = 106; frame(t); t.pressed = false; t.down = false; t.released = true; frame(t, true); t.released = false; frame(none); }
  CHECK((g_saved.days & 0x20) != 0, "Saturday added to weekdays (0x3F)");
  printf("4) leaving the editor mid-gesture loses nothing: close() commits the wheel position\n"); app.open(); { alarm::Touch t; t.pressed = true; t.down = true; t.x = 120; t.y = 120 - 68; frame(t); t.pressed = false; for (int i = 1; i <= 20; i++) { float a = -(30.f * i / 20) * 3.14159265f / 180.f; t.x = 120 + sinf(a) * 68; t.y = 120 - cosf(a) * 68; frame(t); } }
  app.close(); CHECK(g_saved.minutes == 7 * 60 + 15, "07:15 saved by close() while the finger was still down");
  printf("4b) a disabled alarm switches itself on when the user sets a time\n"); { app.engine().set_enabled(false, g_clock); app.open(); alarm::Touch t; t.pressed = true; t.down = true; t.x = 120; t.y = 120 - 68; frame(t); t.pressed = false;
    for (int i = 1; i <= 20; i++) { float a = -(30.f * i / 20) * 3.14159265f / 180.f; t.x = 120 + sinf(a) * 68; t.y = 120 - cosf(a) * 68; frame(t); } t.down = false; t.released = true; frame(t); t.released = false; for (int i = 0; i < 20; i++) frame(none); }
  CHECK(g_saved.enabled, "enabled automatically and saved"); app.close(); frame(none);
  printf("5) ring at 07:00 on a Monday... set time back to 07:00, wait: rings, wakes the display, pulses every 0.8 s; snooze -> toast -> quiet\n");
  { app.engine().set_time(7 * 60, g_clock); g_clock = {1772409600 + 6 * 3600 + 59 * 60 + 50, 0}; tickSec(14); }
  CHECK(app.ringing() && g_wake == 1, "ringing + display woken"); int hp0 = g_alarm_hap; for (int i = 0; i < 60 * 3; i++) frame(none); CHECK(g_alarm_hap - hp0 >= 3 && g_alarm_hap - hp0 <= 4, "haptic pulse every 0.8 s (3 s -> 3..4 pulses)");
  { alarm::Touch t; t.pressed = true; t.down = true; t.x = 120; t.y = 165; frame(t); t.pressed = false; t.down = false; t.released = true; frame(t, true); t.released = false; frame(none); }
  CHECK(!app.ringing() && g_saved_snz > 0, "snoozed: ring stopped, snooze time persisted"); for (int i = 0; i < 120; i++) frame(none); CHECK(!app.visible(), "toast closed itself, screen free to sleep");
  tickSec(10 * 60 + 2); CHECK(app.ringing(), "rings again after 10 min");
  { alarm::Touch t; t.pressed = true; t.down = true; t.x = 120; t.y = 208; frame(t); t.pressed = false; t.down = false; t.released = true; frame(t, true); t.released = false; frame(none); }
  CHECK(!app.ringing() && g_saved.enabled, "dismiss: stopped, repeating alarm stays enabled");
  printf(bad ? "FAILED (%d)\n" : "ALL OK\n", bad); return bad != 0;
}

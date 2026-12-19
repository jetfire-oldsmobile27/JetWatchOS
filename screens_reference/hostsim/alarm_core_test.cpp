#include "../alarm_core.h"
#include <stdio.h>
#include <time.h>
using namespace alarm;
static int bad = 0;
#define CHECK(c, msg) do { if (!(c)) { printf("  FAIL: %s\n", msg); bad++; } else printf("  ok:   %s\n", msg); } while (0)
// 2026-03-02 (Monday) 00:00:00 UTC
static const int64_t MON = 1772409600;
static Clock at(int day, int h, int m, int s = 0, int tz = 0) { return Clock{MON + day * 86400LL + h * 3600 + m * 60 + s, tz}; }
struct Sim { Engine e; uint32_t ms = 100000; Clock c{0, 0}; int64_t last = -1;
  void begin(const Config &cf, int64_t snz, Clock now) { e.begin(cf, snz, now); c = now; last = now.epoch; }
  Event tick(Clock t) { if (last >= 0) ms += (uint32_t)((t.epoch - last) * 1000); last = t.epoch; c = t; return e.tick(t, ms); }   // millis() advances like the real clock
  Event run(Clock from, Clock to, int step_s) {                                                                                  // first non-None event
    for (int64_t t = from.epoch; t <= to.epoch; t += step_s) { Event ev = tick(Clock{t, from.tz_off_s}); if (ev != Event::None) return ev; }
    return Event::None; } };
int main() {
  { printf("1) daily 07:00 rings at 07:00:00, not before\n"); Sim s; Config cf; cf.minutes = 420; cf.enabled = true; s.c = at(0, 6, 50); s.begin(cf, 0, s.c);
    Event ev = s.run(at(0, 6, 50), at(0, 6, 59, 59), 1); CHECK(ev == Event::None, "no ring before 07:00");
    ev = s.run(at(0, 7, 0), at(0, 7, 0, 5), 1); CHECK(ev == Event::Ring && s.e.state() == State::Ringing, "rings at 07:00"); }
  { printf("2) loop stalled over the minute (06:58 -> 07:03) still rings; stalled past the grace (-> 07:30) is Missed\n"); Sim s; Config cf; cf.minutes = 420; cf.enabled = true; s.c = at(0, 6, 58); s.begin(cf, 0, s.c);
    Event ev = s.tick(at(0, 7, 3)); CHECK(ev == Event::Ring, "late by 3 min: rings");
    Sim q; q.c = at(0, 6, 58); q.begin(cf, 0, q.c); ev = q.tick(at(0, 7, 30)); CHECK(ev == Event::Missed && q.e.state() == State::Idle, "late by 30 min: Missed, no ring");
    CHECK(q.e.next_fire() == at(1, 7, 0).epoch, "next fire is tomorrow 07:00"); }
  { printf("3) repeat: dismiss does not switch it off; one-shot dismiss does\n"); Sim s; Config cf; cf.minutes = 420; cf.enabled = true; s.c = at(0, 6, 59); s.begin(cf, 0, s.c); s.run(at(0, 7, 0), at(0, 7, 0, 3), 1);
    s.e.dismiss(s.c); CHECK(s.e.cfg().enabled && s.e.state() == State::Idle, "daily stays enabled after dismiss"); CHECK(s.e.next_fire() == at(1, 7, 0).epoch, "and rings tomorrow");
    Sim o; cf.days = 0; o.c = at(0, 6, 59); o.begin(cf, 0, o.c); o.run(at(0, 7, 0), at(0, 7, 0, 3), 1); o.e.dismiss(o.c); CHECK(!o.e.cfg().enabled, "one-shot switches off after dismiss"); }
  { printf("4) snooze 10 min, second snooze, then dismiss\n"); Sim s; Config cf; cf.minutes = 420; cf.enabled = true; s.c = at(0, 6, 59); s.begin(cf, 0, s.c); s.run(at(0, 7, 0), at(0, 7, 0, 3), 1);
    s.c = at(0, 7, 0, 10); s.e.snooze(s.c); CHECK(s.e.state() == State::Snoozed, "state Snoozed"); CHECK(s.e.snoozed_until() == at(0, 7, 10, 10).epoch, "until exactly +10 min");
    Event ev = s.run(at(0, 7, 5), at(0, 7, 10, 5), 1); CHECK(ev == Event::None, "silent before"); ev = s.run(at(0, 7, 10, 10), at(0, 7, 10, 15), 1); CHECK(ev == Event::Ring, "rings again after 10 min");
    s.c = at(0, 7, 10, 20); s.e.snooze(s.c); CHECK(s.e.snooze_count() == 2, "second snooze counted"); s.e.dismiss(s.c); CHECK(s.e.state() == State::Idle && s.e.cfg().enabled, "dismiss ends it, daily stays on"); }
  { printf("5) nobody touches the ringing alarm: auto-snooze x3, then Missed\n"); Sim s; Config cf; cf.minutes = 420; cf.enabled = true; s.c = at(0, 6, 59); s.begin(cf, 0, s.c); s.run(at(0, 7, 0), at(0, 7, 0, 3), 1);
    int64_t t = at(0, 7, 0, 3).epoch; int autos = 0; bool missed = false;
    for (int i = 0; i < 4000 && !missed; i++) { t++; s.c = Clock{t, 0}; s.ms += 1000; Event ev = s.e.tick(s.c, s.ms); if (ev == Event::AutoSnooze) autos++; if (ev == Event::Missed) missed = true; }
    CHECK(autos == 3 && missed, "3 auto-snoozes then Missed"); CHECK(s.e.state() == State::Idle && s.e.cfg().enabled, "daily alarm remains armed"); }
  { printf("6) weekdays only: Friday 07:00 -> next is Monday\n"); Sim s; Config cf; cf.minutes = 420; cf.enabled = true; cf.days = DAYS_WEEKDAYS; s.c = at(4, 6, 59); s.begin(cf, 0, s.c); s.run(at(4, 7, 0), at(4, 7, 0, 3), 1);
    s.e.dismiss(s.c); CHECK(s.e.next_fire() == at(7, 7, 0).epoch, "Friday -> Monday 07:00 (Sat+Sun skipped)"); }
  { printf("7) set a later time after it already rang today -> rings today again\n"); Sim s; Config cf; cf.minutes = 420; cf.enabled = true; s.c = at(0, 6, 59); s.begin(cf, 0, s.c); s.run(at(0, 7, 0), at(0, 7, 0, 3), 1); s.e.dismiss(s.c);
    s.c = at(0, 7, 30); s.e.set_time(8 * 60, s.c); CHECK(s.e.next_fire() == at(0, 8, 0).epoch, "08:00 today"); s.e.set_time(7 * 60, s.c); CHECK(s.e.next_fire() == at(1, 7, 0).epoch, "an earlier time than now -> tomorrow"); }
  { printf("8) DST fall-back must not ring twice (alarm 02:30, offset +2h -> +1h at 01:00 UTC)\n"); Config cf; cf.minutes = 150; cf.enabled = true;     // 02:30 local; offset +2 h until 01:00 UTC, then +1 h (the 02:xx hour repeats)
        Sim t; t.begin(cf, 0, Clock{MON + 29 * 60, 7200}); int rings = 0;
    for (int64_t u = MON + 29 * 60; u <= MON + 3 * 3600; u++) { int tz = (u < MON + 3600) ? 7200 : 3600; Event e2 = t.tick(Clock{u, tz}); if (e2 == Event::Ring) { rings++; t.e.dismiss(Clock{u, tz}); } }
    CHECK(rings == 1, "exactly one ring across the repeated hour"); }
  { printf("9) reboot during snooze keeps the snooze; clock not set yet -> silent, then planned\n"); Sim s; Config cf; cf.minutes = 420; cf.enabled = true; Clock now = at(0, 7, 4); s.begin(cf, at(0, 7, 10).epoch, now);
    CHECK(s.e.state() == State::Snoozed, "resumes Snoozed"); Event ev = s.run(at(0, 7, 9, 58), at(0, 7, 10, 3), 1); CHECK(ev == Event::Ring, "rings at the saved time");
    Sim u; u.begin(cf, 0, Clock{1000, 0}); Event e3 = u.tick(Clock{1100, 0}); CHECK(e3 == Event::None, "no ring while the clock is unset"); e3 = u.tick(at(0, 6, 59)); CHECK(u.e.next_fire() == at(0, 7, 0).epoch, "planned as soon as the time is valid"); }
  { printf("10) one-shot set at 23:50 for 00:10 -> tomorrow 00:10; minutes_until rounds up\n"); Sim s; Config cf; cf.minutes = 10; cf.days = 0; cf.enabled = true; s.c = at(0, 23, 50); s.begin(cf, 0, s.c);
    CHECK(s.e.next_fire() == at(1, 0, 10).epoch, "tomorrow 00:10"); CHECK(s.e.minutes_until(s.c) == 20, "in 20 min"); CHECK(s.e.minutes_until(at(0, 23, 50, 1)) == 20, "20 min 59 s -> 20");
    Sim t; Config c2; c2.minutes = 15 * 60 + 22; c2.enabled = true; t.c = at(0, 7, 10, 20); t.e.begin(c2, 0, t.c); CHECK(t.e.minutes_until(t.c) == 492, "07:10:20 -> 15:22 is 8 h 12 min (492)"); }
  { printf("11) clock jump forward by 2 h while snoozed keeps the remaining time\n"); Sim s; Config cf; cf.minutes = 420; cf.enabled = true; s.c = at(0, 6, 59); s.begin(cf, 0, s.c); s.run(at(0, 7, 0), at(0, 7, 0, 3), 1);
    s.c = at(0, 7, 0, 10); s.e.snooze(s.c); s.last = s.c.epoch; s.tick(at(0, 7, 0, 11)); s.ms -= 0; uint32_t keep = s.ms; Event ev = s.e.tick(at(0, 9, 0, 12), keep + 1000);
    CHECK(ev == Event::None && s.e.state() == State::Snoozed, "snooze not fired by the jump"); }
  { printf("12) editor preview: weekdays 07:00 asked on Friday 08:00 -> Monday (71 h)\n"); CHECK(Engine::preview_minutes_until(at(4, 8, 0), 420, DAYS_WEEKDAYS) == 71 * 60, "Fri 08:00 -> Mon 07:00 = 71 h"); CHECK(Engine::preview_minutes_until(at(0, 6, 0, 30), 420, DAYS_ALL) == 60, "06:00:30 -> 07:00 rounds up to 60"); }
  printf(bad ? "FAILED (%d)\n" : "ALL OK\n", bad); return bad != 0;
}

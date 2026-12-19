// alarm_core.h — alarm scheduling / snooze / repeat logic. Pure C++, no Arduino, no NVS: the firmware feeds it the clock
// and persists `cfg()` + `snoozed_until()` when `take_dirty()` is true.
//
// Replaces the exact-minute compare of the old alarm_tick():  an alarm fires when  now >= next_fire  (so a busy loop,
// a sleep or a clock step cannot skip it), but not later than kGraceS after the due time (then it is reported as Missed).
#pragma once
#include <stdint.h>

namespace jetalarm {

constexpr int64_t kMinValidEpoch = 1735689600;       // 2025-01-01: anything earlier means "clock not set yet"
constexpr uint8_t DAYS_ALL = 0x7F, DAYS_WEEKDAYS = 0x1F, DAYS_WEEKEND = 0x60;   // bit0 = Monday ... bit6 = Sunday; 0 = one-shot
constexpr int64_t kGraceS = 900;                      // ring up to 15 min late, otherwise "missed"
constexpr uint32_t kAutoSnoozeMs = 90000;             // nobody touched the ringing alarm for 90 s
constexpr int kMaxAutoSnooze = 3;                     // ... three times, then it is reported as Missed and stops

struct Config {
  uint16_t minutes = 7 * 60;                          // 0..1439, local time
  uint8_t  days = DAYS_ALL;                           // see above (default keeps the old "every day until switched off" behaviour)
  bool     enabled = false;
  uint8_t  snooze_min = 10;                           // 5 / 10 / 15
};
enum class State : uint8_t { Idle, Ringing, Snoozed };
enum class Event : uint8_t { None, Ring, AutoSnooze, Missed };
struct Clock { int64_t epoch; int32_t tz_off_s; };    // local time = epoch + tz_off_s (take tm_gmtoff from localtime_r)

class Engine {
 public:
  void begin(const Config &c, int64_t snoozed_until, Clock now) {
    cfg_ = c; if (cfg_.minutes >= 1440) cfg_.minutes = 7 * 60;
    state_ = State::Idle; snoozed_until_ = 0; next_ = -1; fired_day_ = -1; auto_n_ = 0; snooze_n_ = 0; last_tz_ = now.tz_off_s; dirty_ = false;
    last_epoch_ = now.epoch; last_ms_ = 0; need_recompute_ = true; seen_ = false;
    if (snoozed_until > now.epoch - kGraceS && cfg_.enabled && now.epoch >= kMinValidEpoch) { state_ = State::Snoozed; snoozed_until_ = snoozed_until; }
    recompute(now);
  }
  // ---- user edits (each one re-plans from "now"; editing also cancels a snooze, and lets a later time ring today again)
  void set_time(uint16_t minutes, Clock c) { cfg_.minutes = minutes % 1440; user_edit(c); }
  void set_days(uint8_t days, Clock c) { cfg_.days = days & 0x7F; user_edit(c); }
  void set_enabled(bool on, Clock c) { cfg_.enabled = on; if (!on) { state_ = State::Idle; snoozed_until_ = 0; } user_edit(c); }
  void set_snooze(uint8_t m) { if (m == 5 || m == 10 || m == 15) { cfg_.snooze_min = m; dirty_ = true; } }
  // ---- called every loop (a few times per second is enough)
  Event tick(Clock c, uint32_t ms) {
    if (c.epoch < kMinValidEpoch) { last_epoch_ = c.epoch; last_ms_ = ms; return Event::None; }
    // clock step (NTP / phone sync / DST): keep a running snooze's remaining time, re-plan everything else
    const int64_t d_epoch = c.epoch - last_epoch_, d_ms = (int64_t)(ms - last_ms_) / 1000;
    if (seen_ && last_epoch_ >= kMinValidEpoch && (d_epoch - d_ms > 120 || d_ms - d_epoch > 120)) {
      if (state_ == State::Snoozed) snoozed_until_ += d_epoch - d_ms;
      const bool due = next_ > 0 && c.epoch >= next_ && c.epoch - next_ <= kGraceS;      // the step carried us over the due time: still ring
      if (!due) need_recompute_ = true;
    }
    seen_ = true; last_epoch_ = c.epoch; last_ms_ = ms;
    if (c.tz_off_s != last_tz_) { last_tz_ = c.tz_off_s; need_recompute_ = true; }      // DST: keep "07:30 local"
    if (need_recompute_) recompute(c);
    if (!cfg_.enabled) return Event::None;
    switch (state_) {
      case State::Idle:
        if (next_ > 0 && c.epoch >= next_) {
          const int64_t late = c.epoch - next_; fire_epoch_ = next_; fired_day_ = local_day(next_, c.tz_off_s);
          next_ = cfg_.days ? next_after(c, c.epoch) : -1;                // tomorrow is already planned while we ring
          if (late > kGraceS) { if (!cfg_.days) { cfg_.enabled = false; dirty_ = true; } return Event::Missed; }
          start_ring(ms); return Event::Ring;
        }
        break;
      case State::Snoozed:
        if (c.epoch >= snoozed_until_) { start_ring(ms); return Event::Ring; }
        break;
      case State::Ringing:
        if (ms - ring_ms_ >= kAutoSnoozeMs) {
          if (auto_n_ < kMaxAutoSnooze) { auto_n_++; do_snooze(c); return Event::AutoSnooze; }
          finish_ring(); return Event::Missed;
        }
        break;
    }
    return Event::None;
  }
  // ---- ringing screen buttons
  void snooze(Clock c) { if (state_ == State::Ringing) do_snooze(c); }
  void dismiss(Clock) { if (state_ != State::Idle) finish_ring(); }                    // repeating: just stop this ring; one-shot: switch off
  void force_ring(uint32_t ms) { start_ring(ms); }                                       // debug
  // ---- queries
  State state() const { return state_; }
  const Config &cfg() const { return cfg_; }
  int64_t snoozed_until() const { return state_ == State::Snoozed ? snoozed_until_ : 0; }
  int snooze_count() const { return snooze_n_; }
  int64_t next_fire() const { return next_; }
  // minutes until the next ring, rounded up ("in 8 h 12 min"); -1 when nothing is planned
  int32_t minutes_until(Clock c) const {
    if (!cfg_.enabled) return -1;
    const int64_t t = state_ == State::Snoozed ? snoozed_until_ : next_;
    if (t <= 0 || c.epoch < kMinValidEpoch) return -1;
    const int64_t s = t - c.epoch; return s <= 0 ? 0 : (int32_t)((s + 59) / 60);
  }
  uint32_t ring_elapsed_ms(uint32_t ms) const { return ms - ring_ms_; }
  // live preview for the editor while the wheel is still turning (nothing is stored): minutes until `minutes`/`days` would ring
  static int32_t preview_minutes_until(Clock c, uint16_t minutes, uint8_t days) {
    if (c.epoch < kMinValidEpoch) return -1;
    const int64_t t = next_for(c, c.epoch, minutes % 1440, days & 0x7F, -1); return t < 0 ? -1 : (int32_t)((t - c.epoch + 59) / 60);
  }
  bool take_dirty() { const bool d = dirty_; dirty_ = false; return d; }               // persist cfg()+snoozed_until() now

 private:
  static int64_t floor_div(int64_t a, int64_t b) { int64_t q = a / b; if ((a % b != 0) && ((a < 0) != (b < 0))) q--; return q; }
  static int32_t local_day(int64_t epoch, int32_t tz) { return (int32_t)floor_div(epoch + tz, 86400); }
  // next occurrence strictly after `from`, skipping the local day that already rang
  static int64_t next_for(Clock c, int64_t from, uint16_t minutes, uint8_t days, int32_t skip_day) {
    const int64_t day0 = floor_div(from + c.tz_off_s, 86400);
    for (int d = 0; d < 9; d++) {
      const int64_t day = day0 + d; const int wd = (int)(((day + 3) % 7 + 7) % 7);   // 1970-01-01 was a Thursday; Mon = 0
      if (days && !((days >> wd) & 1)) continue;
      if (day == skip_day) continue;
      const int64_t t = day * 86400 + (int64_t)minutes * 60 - c.tz_off_s;
      if (t > from) return t;
    }
    return -1;
  }
  int64_t next_after(Clock c, int64_t from) const { return next_for(c, from, cfg_.minutes, cfg_.days, fired_day_); }
  void recompute(Clock c) {
    need_recompute_ = false;
    if (c.epoch < kMinValidEpoch) { need_recompute_ = true; return; }
    if (state_ == State::Ringing || state_ == State::Snoozed) return;                 // a running ring/snooze is not re-planned by a clock change
    next_ = cfg_.enabled ? next_after(c, c.epoch) : -1;
  }
  void user_edit(Clock c) {
    if (state_ != State::Idle) { state_ = State::Idle; snoozed_until_ = 0; }
    fired_day_ = -1;                                                                  // a new time may ring again today
    dirty_ = true; need_recompute_ = false; next_ = -1;
    if (c.epoch >= kMinValidEpoch) next_ = cfg_.enabled ? next_after(c, c.epoch) : -1; else need_recompute_ = true;
  }
  void start_ring(uint32_t ms) { state_ = State::Ringing; ring_ms_ = ms; snoozed_until_ = 0; dirty_ = true; }
  void do_snooze(Clock c) { state_ = State::Snoozed; snoozed_until_ = c.epoch + (int64_t)cfg_.snooze_min * 60; snooze_n_++; dirty_ = true; }
  void finish_ring() {
    state_ = State::Idle; snoozed_until_ = 0; auto_n_ = 0; snooze_n_ = 0;
    if (!cfg_.days) { cfg_.enabled = false; next_ = -1; }                             // one-shot is done
    dirty_ = true;
  }
  Config cfg_; State state_ = State::Idle; int64_t next_ = -1, snoozed_until_ = 0, fire_epoch_ = 0, last_epoch_ = 0; int32_t fired_day_ = -1, last_tz_ = 0;
  uint32_t ring_ms_ = 0, last_ms_ = 0; int auto_n_ = 0, snooze_n_ = 0; bool dirty_ = false, need_recompute_ = true, seen_ = false;
};

}  // namespace jetalarm

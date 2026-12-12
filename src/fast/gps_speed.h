// gps_speed.h — GPS speed pipeline for the speedometer app (platform independent, no dependencies).
//   GpsSession      : state machine of the app  (power on at entry -> search -> tracking -> lost / error)
//   SpeedEstimator  : turns raw GPS "speed over ground" into a stable km/h value + trip statistics
// Feed both from whatever already parses NMEA/UBX on the watch (TinyGPS++, u-blox NAV-PVT, ...): one GpsEpoch per
// navigation solution (1 Hz is enough, 5 Hz is nicer).  Use the receiver's speed-over-ground (Doppler based), NOT the
// difference of two positions: it is an order of magnitude less noisy at low speed.
#pragma once
#include <math.h>
#include <stdint.h>

namespace gps {

struct Epoch {
  uint32_t ms = 0;            // millis() when the solution arrived
  bool     fix = false;       // receiver says "valid fix" (RMC status A / GGA quality > 0 / NAV-PVT fixType >= 3)
  uint8_t  sats_used = 0;     // satellites in the solution
  uint8_t  sats_view = 0;     // satellites in view (GSV); 0 if unknown
  float    hdop = 99.f;
  float    speed_kmh = 0.f;   // speed over ground
};

// ----------------------------------------------------------------------------------------------------------------
class SpeedEstimator {
 public:
  void reset() { *this = SpeedEstimator(); }
  static bool good(const Epoch &e) { return e.fix && e.sats_used >= 4 && e.hdop <= 6.f; }

  // returns true when the epoch was good enough to update the speed
  bool update(const Epoch &e) {
    if (!good(e)) { if (have_) bad_ms_ = e.ms - last_good_ms_; return false; }
    float dt = have_ ? (e.ms - last_ms_) * 1e-3f : 1.f;
    dt = dt < 0.05f ? 0.05f : dt > 3.f ? 3.f : dt;
    last_ms_ = last_good_ms_ = e.ms; bad_ms_ = 0;

    // 1) dead band: a parked receiver wanders at 0.3..2 km/h; grows a little with HDOP
    float v = e.speed_kmh;
    const float dead = 1.0f + 0.3f * e.hdop;
    if (v < dead) v = 0.f;

    // 2) spike guard: more than 40 km/h per second is not a car, a bike or a runner. Accept only if it repeats.
    if (have_ && fabsf(v - v_f_) / dt > 40.f) {
      if (++spike_ < 2) return true;                // ignore the first epoch of a jump, keep the old value
    }
    spike_ = 0;

    // 3) smoothing: slow when crawling (kills jitter), fast when moving (keeps response)
    if (!have_) { v_f_ = v; have_ = true; }
    else {
      float k = v_f_ / 60.f; k = k > 1 ? 1 : k;
      const float tau = 1.2f - 0.8f * k;            // 1.2 s .. 0.4 s
      v_f_ += (v - v_f_) * (1.f - expf(-dt / tau));
    }
    // 4) two consecutive zero epochs snap to 0 (do not let the display crawl down through 1.3 .. 0.4 km/h)
    zero_run_ = (v == 0.f) ? zero_run_ + 1 : 0;
    if (zero_run_ >= 2) v_f_ = 0.f;

    // 5) trip statistics, only from good epochs and only while moving
    if (v_f_ > 0.f) {
      dist_m_ += (double)(v_f_ / 3.6f) * dt; move_s_ += dt;
      if (v_f_ > vmax_) vmax_ = v_f_;
    }
    return true;
  }
  float speed_kmh() const { return v_f_; }
  float vmax_kmh() const { return vmax_; }
  float dist_km() const { return (float)(dist_m_ * 1e-3); }
  float avg_moving_kmh() const { return move_s_ > 1.f ? (float)(dist_m_ / move_s_ * 3.6) : 0.f; }
  uint32_t ms_since_good() const { return bad_ms_; }
  bool has_value() const { return have_; }

 private:
  bool have_ = false; float v_f_ = 0, vmax_ = 0; double dist_m_ = 0; float move_s_ = 0;
  uint32_t last_ms_ = 0, last_good_ms_ = 0, bad_ms_ = 0; int spike_ = 0, zero_run_ = 0;
};

// ----------------------------------------------------------------------------------------------------------------
// Hooks the firmware has to provide (the GPS power rail). Kept out of the class so it stays testable on a PC.
struct Hooks { void (*power)(bool on) = nullptr; };

class GpsSession {
 public:
  enum State : uint8_t { Off, Powering, Searching, Tracking, Lost, Error };
  GpsSession() {}
  explicit GpsSession(Hooks h) : h_(h) {}

  void enter(uint32_t now) {                         // app opened: switch the receiver on immediately
    if (h_.power) h_.power(true);
    st_ = Powering; t_enter_ = t_state_ = now; last_rx_ = 0; good_run_ = 0; est_.reset(); sats_used_ = sats_view_ = 0;
  }
  void leave() { if (h_.power) h_.power(false); st_ = Off; }   // app closed: power the receiver off again (battery!)

  void on_bytes(uint32_t now) { last_rx_ = now; }    // call whenever the UART delivered anything
  void on_epoch(const Epoch &e) {
    last_rx_ = e.ms; sats_used_ = e.sats_used; sats_view_ = e.sats_view ? e.sats_view : e.sats_used; hdop_ = e.hdop;
    const bool ok = est_.update(e);
    good_run_ = ok ? good_run_ + 1 : 0;
    if (ok) last_good_ = e.ms;
  }
  void tick(uint32_t now) {
    const bool alive = last_rx_ != 0 && now - last_rx_ < 3000;
    switch (st_) {
      case Powering:  if (alive) go(Searching, now); else if (now - t_enter_ > 3000) go(Error, now); break;
      case Searching: if (good_run_ >= 2) go(Tracking, now); else if (!alive && now - t_state_ > 3000) go(Error, now); break;
      case Tracking:  if (est_.ms_since_good() > 5000 || (last_good_ && now - last_good_ > 5000)) go(Lost, now); break;
      case Lost:      if (good_run_ >= 2) go(Tracking, now); else if (now - t_state_ > 60000) go(Searching, now); break;
      case Error:     if (alive) go(Searching, now); break;
      default: break;
    }
  }
  State state() const { return st_; }
  uint32_t state_ms(uint32_t now) const { return now - t_state_; }
  uint32_t since_enter_ms(uint32_t now) const { return now - t_enter_; }
  const SpeedEstimator &speed() const { return est_; }
  int sats_used() const { return sats_used_; }
  int sats_view() const { return sats_view_; }
  float hdop() const { return hdop_; }

 private:
  void go(State s, uint32_t now) { st_ = s; t_state_ = now; }
  Hooks h_; State st_ = Off; SpeedEstimator est_;
  uint32_t t_enter_ = 0, t_state_ = 0, last_rx_ = 0, last_good_ = 0; int good_run_ = 0, sats_used_ = 0, sats_view_ = 0; float hdop_ = 99.f;
};

}  // namespace gps

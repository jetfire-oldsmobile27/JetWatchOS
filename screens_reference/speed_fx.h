// speed_fx.h — "Скорость (GPS)" screen (cyan accent): searching orb, fix-lock shockwave, gauge ring + hero km/h.
#pragma once
#include <stdint.h>

enum class SpeedMode : uint8_t { Searching, Tracking, Lost, Error };   // map gps::GpsSession::State onto this

struct SpeedView {
  float t = 0;               // seconds since the app opened (animation clock)
  SpeedMode mode = SpeedMode::Searching;
  float t_state = 0;         // seconds since `mode` last changed (drives the fix-lock burst)
  float speed_kmh = 0;       // smoothed value from gps::SpeedEstimator
  float scale_kmh = 60;      // animated gauge full scale (see gauge_scale_*)
  int   sats_used = 0, sats_view = 0; float hdop = 99;
  float vmax_kmh = 0, dist_km = 0;
  float search_s = 0;        // seconds since the app opened while no fix (for the timer / hint)
};

// Gauge scale: 30 / 60 / 120 / 240 km/h. Pick the smallest scale that keeps the needle below 80%,
// but only fall back to a smaller scale when the speed is below 45% of the current one (hysteresis).
inline float gauge_scale_target(float v, float cur_target) {
  static const float S[4] = {30.f, 60.f, 120.f, 240.f};
  int i = 0; while (i < 3 && v > 0.80f * S[i]) i++;                  // wanted
  int c = 0; while (c < 3 && S[c] < cur_target - 0.5f) c++;          // current
  if (i > c) return S[i];
  while (c > 0 && v < 0.45f * S[c - 1] * 1.0f + 0.f && v <= 0.80f * S[c - 1]) c--;
  return S[c];
}
void speed_fx_init();                                     // once (builds the shared dot dome)
void speed_fx_draw(const SpeedView &v, float dy = 0);     // caller clears the screen to black first

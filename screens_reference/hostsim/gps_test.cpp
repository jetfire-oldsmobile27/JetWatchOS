#include "../gps_speed.h"
#include <stdio.h>
#include <stdlib.h>
static const char *N[] = {"Off", "Powering", "Searching", "Tracking", "Lost", "Error"};
static int g_pw = -1; static void pw(bool on) { g_pw = on; }
static float rnd() { return rand() / (float)RAND_MAX - .5f; }
int main() {
  srand(3); int bad = 0;
  gps::Hooks h; h.power = pw; gps::GpsSession s(h);
  uint32_t ms = 1000; s.enter(ms);
  printf("enter -> power=%d state=%s\n", g_pw, N[s.state()]);
  // receiver chatters (NMEA without fix) for 20 s, then gets a fix
  gps::Epoch e; bool locked = false; float lat_t = 0; int sec = 0;
  auto step = [&](float v_true, bool fix, int sats, float hdop) {
    ms += 1000; sec++; e.ms = ms; e.fix = fix; e.sats_used = sats; e.sats_view = sats + 3; e.hdop = hdop;
    e.speed_kmh = fix ? fmaxf(0.f, v_true + (v_true < 1 ? 0.9f * fabsf(rnd()) * 2 : rnd() * 1.6f)) : 0.f; s.on_bytes(ms); s.on_epoch(e); s.tick(ms);
  };
  for (int i = 0; i < 20; i++) { step(0, false, 2, 99); } printf("t=%2ds no fix:     state=%s sats=%d\n", sec, N[s.state()], s.sats_used()); if (s.state() != gps::GpsSession::Searching) bad++;
  step(0, true, 6, 1.4f); step(0, true, 7, 1.3f); printf("t=%2ds fix x2:     state=%s speed=%.1f km/h (parked, noise 0..1.8)\n", sec, N[s.state()], s.speed().speed_kmh()); if (s.state() != gps::GpsSession::Tracking || s.speed().speed_kmh() != 0.f) bad++;
  for (int i = 0; i < 3; i++) step(0, true, 8, 1.2f);
  printf("accelerate 0 -> 50 km/h in 10 s, hold 10 s, one 90 km/h glitch, brake:\n");
  float v = 0; for (int i = 0; i < 40; i++) { v = i < 10 ? i * 5.f : i < 20 ? 50.f : i < 30 ? 50.f : fmaxf(0.f, 50.f - (i - 30) * 8.f); float vin = (i == 24) ? 90.f : v; step(vin, true, 8, 1.2f);
    if (i % 4 == 3 || i == 24 || i == 25) printf("  i=%2d  true=%5.1f raw-in=%5.1f  shown=%5.1f\n", i, v, vin, s.speed().speed_kmh()); }
  printf("stats: vmax=%.1f km/h  dist=%.2f km  avg moving=%.1f km/h\n", s.speed().vmax_kmh(), s.speed().dist_km(), s.speed().avg_moving_kmh());
  if (s.speed().vmax_kmh() > 55.f) { printf("  glitch leaked into vmax!\n"); bad++; }
  printf("signal drops for 7 s:\n"); for (int i = 0; i < 7; i++) step(30, false, 1, 99); printf("  state=%s\n", N[s.state()]); if (s.state() != gps::GpsSession::Lost) bad++;
  step(30, true, 7, 1.5f); step(30, true, 7, 1.5f); printf("signal back: state=%s\n", N[s.state()]); if (s.state() != gps::GpsSession::Tracking) bad++;
  s.leave(); printf("leave -> power=%d\n", g_pw); if (g_pw != 0) bad++;
  gps::GpsSession s2(h); s2.enter(0); for (uint32_t t = 0; t <= 3500; t += 500) s2.tick(t); printf("silent UART: state=%s (expect Error)\n", N[s2.state()]); if (s2.state() != gps::GpsSession::Error) bad++;
  printf(bad ? "FAILED (%d)\n" : "ALL OK\n", bad); return bad != 0;
}

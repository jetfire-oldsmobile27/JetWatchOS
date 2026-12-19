#include "../alarm_wheel.h"
#include <stdio.h>
#include <vector>
using namespace alarm;
static int bad = 0;
#define CHECK(c, msg) do { if (!(c)) { printf("  FAIL: %s\n", msg); bad++; } else printf("  ok:   %s\n", msg); } while (0)
struct Rig {
  Wheel w; float t = 0; bool down = false; float fx = 0, fy = 0; std::vector<std::pair<float, Hap>> haps; bool committed = false;
  void step(float dt = 1.f / 60) { Touch tt; tt.down = down; tt.x = fx; tt.y = fy; w.update(tt, dt); t += dt; Hap h = w.take_hap(); if (h != Hap::None) haps.push_back({t, h}); if (w.take_commit()) committed = true; pressed = false; released = false; }
  bool pressed = false, released = false;
  void press(float x, float y) { fx = x; fy = y; down = true; Touch tt; tt.down = true; tt.pressed = true; tt.x = x; tt.y = y; w.update(tt, 1.f / 60); t += 1.f / 60; Hap h = w.take_hap(); if (h != Hap::None) haps.push_back({t, h}); }
  void release() { down = false; step(); }
  void move_to(float x, float y, int frames) { const float sx = fx, sy = fy; for (int i = 1; i <= frames; i++) { fx = sx + (x - sx) * i / frames; fy = sy + (y - sy) * i / frames; step(); } }
  void arc(float r, float a0_deg, float a1_deg, int frames) { for (int i = 1; i <= frames; i++) { const float a = (a0_deg + (a1_deg - a0_deg) * i / frames) * 3.14159265f / 180.f; fx = 120 + sinf(a) * r; fy = 120 - cosf(a) * r; step(); } }
  void settle() { for (int i = 0; i < 40; i++) step(); }
  int count(Hap h) const { int n = 0; for (auto &p : haps) if (p.second == h) n++; return n; }
  float min_gap() const { float g = 9; for (size_t i = 1; i < haps.size(); i++) if (haps[i].second != Hap::Gear && haps[i - 1].second != Hap::Gear) g = fminf(g, haps[i].first - haps[i - 1].first); return g; }
};
static void at_angle(float r, float a_deg, float &x, float &y) { const float a = a_deg * 3.14159265f / 180.f; x = 120 + sinf(a) * r; y = 120 - cosf(a) * r; }
int main() {
  printf("0) hit zones\n");
  CHECK(Wheel::hit(120, 120 - 94) == RingId::Hours && Wheel::hit(120 + 70, 120) == RingId::Minutes && Wheel::hit(120, 120) == RingId::None && Wheel::hit(120, 120 - 60) == RingId::Minutes, "hours r=94, minutes r=70, centre none");
  { printf("1) hours: drag clockwise 30 deg (= 2 hours) -> ring follows the finger, reading goes 7 -> 5\n"); Rig r; r.w.set(7, 30); float x, y; at_angle(94, 0, x, y); r.press(x, y); r.arc(94, 0, 30, 30); r.release(); r.settle();
    CHECK(r.w.hour() == 5 && r.w.minute() == 30, "hour 5, minutes untouched"); CHECK(r.committed, "commit fired on release (save to NVS)"); CHECK(r.count(Hap::Bump) == 2, "2 hour bumps"); }
  { printf("2) minutes: drag counter-clockwise 90 deg (15 min) -> 30 -> 45; 6 deg per minute, 1:1\n"); Rig r; r.w.set(7, 30); float x, y; at_angle(68, 0, x, y); r.press(x, y); r.arc(68, 0, -90, 60); r.release(); r.settle();
    CHECK(r.w.minute() == 45 && r.w.hour() == 7, "minute 45 (hour not carried)"); CHECK(r.count(Hap::Tick) == 14 || r.count(Hap::Tick) == 15, "one tick per minute (7 px threshold eats ~1)"); CHECK(r.min_gap() >= 0.027f, "haptic spacing >= 28 ms"); }
  { printf("3) wrap: 58 -> 3 minutes by dragging 5 minutes counter-clockwise across the top; no jump\n"); Rig r; r.w.set(7, 58); float x, y; at_angle(68, 0, x, y); r.press(x, y); float last = r.w.vis_m(); float maxjump = 0; for (int i = 1; i <= 40; i++) { const float a = (-30.f * i / 40) * 3.14159265f / 180.f; r.fx = 120 + sinf(a) * 68; r.fy = 120 - cosf(a) * 68; r.step(); float v = r.w.vis_m(); float d = fabsf(v - last); if (d > 30) d = 60 - d; if (d > maxjump) maxjump = d; last = v; }
    r.release(); r.settle(); CHECK(r.w.minute() == 3 || r.w.minute() == 2, "ended at :02/:03 after wrapping"); CHECK(maxjump < 0.75f, "ring never jumps more than 0.75 tick per frame while wrapping"); }
  { printf("4) tap 5 ticks right of the pointer on the minutes ring -> +5 with a short roll, 5 ticks and a landing click\n"); Rig r; r.w.set(7, 30); float x, y; at_angle(68, 30, x, y); r.press(x, y); for (int i = 0; i < 3; i++) r.step(); r.release(); r.settle();
    CHECK(r.w.minute() == 35, "minute 35"); CHECK(r.count(Hap::Tick) >= 4 && r.count(Hap::Click) == 1, "ticks + one landing click"); }
  { printf("5) hold-to-ramp on the right half of the minutes ring for 4.5 s; speed ramps through 4 levels; release stops dead\n"); Rig r; r.w.set(7, 0); float x, y; at_angle(68, 90, x, y); r.press(x, y);
    int lv_seen[5] = {0}; int frames = (int)(4.5f * 60); for (int i = 0; i < frames; i++) { r.step(); lv_seen[r.w.ramp_level()]++; }
    int mid_val = r.w.minute(); r.release(); r.settle(); int after = r.w.minute();
    printf("      value at release: :%02d, after settle: :%02d, levels seen (frames) L1=%d L2=%d L3=%d L4=%d, gear haptics=%d\n", mid_val, after, lv_seen[1], lv_seen[2], lv_seen[3], lv_seen[4], r.count(Hap::Gear));
    CHECK(lv_seen[1] > 0 && lv_seen[2] > 0 && lv_seen[3] > 0 && lv_seen[4] > 0, "all 4 ramp levels reached");
    CHECK(r.count(Hap::Gear) == 4, "a gear haptic at start and at each level-up");
    CHECK(abs(after - mid_val) <= 1, "NO inertia: after the finger leaves the value moves by at most the settle tick");
    CHECK(r.min_gap() >= 0.027f, "haptic spacing >= 28 ms even at 30 steps/s");
    const int total = (after + 60 - 0) % 60; CHECK(total >= 52 && total <= 62, "about 57 minutes advanced in 4.2 s (3/8/16/30 per s)"); }
  { printf("6) hold on the LEFT half goes backwards; hold near the top (|dx|<10) does nothing\n"); Rig r; r.w.set(7, 30); float x, y; at_angle(68, -90, x, y); r.press(x, y); for (int i = 0; i < 90; i++) r.step(); r.release(); r.settle();
    CHECK(r.w.minute() < 30 || r.w.minute() > 45, "minutes went down"); Rig q; q.w.set(7, 30); at_angle(68, 2, x, y); q.press(x, y); for (int i = 0; i < 120; i++) q.step(); q.release(); q.settle(); CHECK(q.w.minute() == 30, "nothing at the pointer"); }
  { printf("7) hold, then start moving: ramp hands over to 1:1 drag without a jump\n"); Rig r; r.w.set(7, 0); float x, y; at_angle(68, 90, x, y); r.press(x, y); for (int i = 0; i < 40; i++) r.step(); int lvl = r.w.ramp_level(); float v0 = r.w.vis_m();
    r.fy += 13.f; r.step(); CHECK(lvl >= 1 && r.w.mode() == Mode::Drag, "mode Drag after moving 12+ px"); CHECK(fabsf(r.w.vis_m() - v0) < 0.2f, "no jump in the frame of the hand-over"); r.release(); r.settle(); }
  { printf("8) finger trembling +-1.2 px on a detent boundary does not chatter\n"); Rig r; r.w.set(7, 30); float x, y; at_angle(68, 0, x, y); r.press(x, y); r.arc(68, 0, -9, 20); /* about 1.5 ticks */ int ticks0 = r.count(Hap::Tick); for (int i = 0; i < 60; i++) { r.fx += (i % 2 ? 1.2f : -1.2f); r.step(); }
    CHECK(r.count(Hap::Tick) - ticks0 <= 1, "at most one extra detent haptic from the tremble"); r.release(); r.settle(); }
  { printf("9) a tap on a button zone (not on a ring) never touches the wheel; centre tap ignored\n"); Rig r; r.w.set(7, 30); r.press(120, 120); for (int i = 0; i < 20; i++) r.step(); r.release(); r.settle(); CHECK(r.w.hour() == 7 && r.w.minute() == 30 && !r.committed, "unchanged, no commit"); }
  printf(bad ? "FAILED (%d)\n" : "ALL OK\n", bad); return bad != 0;
}

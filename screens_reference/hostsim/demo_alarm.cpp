#define HOSTSIM
#include "../alarm_fx.cpp"
// Scripted finger gestures through the REAL Wheel + edit_draw. Writes /tmp/demo/f%04d.ppm/.txt at 20 fps.
using namespace alarm;
struct Seg { float t0, t1; int kind; float a0, a1, r; };   // kind: 0 idle, 1 arc drag (angles deg clockwise-from-top), 2 hold at angle, 3 tap at angle
int main() {
  alarmui::init(); Wheel w; w.set(7, 30);
  // storyboard (seconds)
  std::vector<Seg> sc = {
    {0.8f, 1.0f, 0, 0, 0, 0},
    {1.0f, 2.6f, 1, 0, -120, 68},          // minutes: counter-clockwise 120 deg = +20 min, 1:1
    {2.6f, 3.1f, 0, 0, 0, 0},
    {3.1f, 3.35f, 3, 45, 45, 94},          // hours: tap 3 ticks to the right of the pointer (+3 h)
    {4.2f, 9.2f, 2, 90, 90, 68},           // hold on the right half of the minutes ring: ramps through 4 levels, then lifts
    {9.2f, 10.0f, 0, 0, 0, 0},
    {10.0f, 11.6f, 2, -90, -90, 68},       // hold on the left half: backwards
  };
  const float DT = 1.f / 60, END = 12.4f; int frame = 0; float t = 0; bool down = false; float fx = 0, fy = 0; int prev_kind = 0; int shown_until = 1440 * 0;
  for (int i = 0; t < END; i++, t += DT) {
    Touch tt; tt.down = false; tt.pressed = false; bool want_down = false; float x = 0, y = 0; int kind = 0;
    for (auto &s : sc) if (t >= s.t0 && t < s.t1 && s.kind != 0) {
      kind = s.kind; want_down = true; float k = (t - s.t0) / (s.t1 - s.t0);
      float a = (s.kind == 1 ? s.a0 + (s.a1 - s.a0) * k : s.a0) * 3.14159265f / 180.f; x = 120 + sinf(a) * s.r; y = 120 - cosf(a) * s.r;
    }
    if (want_down && !down) tt.pressed = true;
    if (!want_down && down) tt.released = true;
    tt.down = want_down; tt.x = want_down ? x : fx; tt.y = want_down ? y : fy; if (want_down) { fx = x; fy = y; }
    down = want_down; w.update(tt, DT); (void)w.take_hap(); (void)w.take_commit(); (void)prev_kind;
    if (i % 3 == 0) {
      jet_clear(0, 0, 239, 239, 0); TEXTS.clear();
      alarmui::EditView v; v.t = t; v.vis_h = w.vis_h(); v.vis_m = w.vis_m(); v.hour = w.hour(); v.minute = w.minute(); v.act_h = w.act_h(); v.act_m = w.act_m();
      v.roll_h = w.roll_h(); v.roll_m = w.roll_m(); v.ramp_level = w.ramp_level(); v.ramp_dir = w.ramp_dir(); v.enabled = true; v.sw = 1; v.days = 0x1F;
      const int now = 22 * 60 + 48; int d = (w.minutes_of_day() - now + 1440) % 1440; v.minutes_until = d == 0 ? 1440 : d;
      alarmui::edit_draw(v, 0);
      if (down) { jet_glow(fx, fy, 16.f, 0xFFFFFF, 0.25f); jet_circle(fx, fy, 6.f, 0xFFFFFF, 0.35f); jet_circle(fx, fy, 2.f, 0xFFFFFF, 0.8f); }   // finger marker (demo only)
      char fn[64]; snprintf(fn, sizeof fn, "/tmp/demo/f%04d.ppm", frame); FILE *f = fopen(fn, "wb"); fprintf(f, "P6\n240 240\n255\n");
      for (int y2 = 0; y2 < 240; y2++) for (int x2 = 0; x2 < 240; x2++) for (int k = 0; k < 3; k++) fputc((int)(clampf(FB[y2][x2][k], 0, 1) * 255 + .5f), f);
      fclose(f); snprintf(fn, sizeof fn, "/tmp/demo/f%04d.txt", frame); FILE *g = fopen(fn, "w");
      for (auto &c : TEXTS) fprintf(g, "%d\t%d\t%.2f\t%.2f\t%.3f\t%.3f\t%06X\t%s\n", c.px, c.align, c.x, c.y, c.a, c.scale, c.rgb, c.s.c_str()); fclose(g); frame++;
    }
  }
  printf("%d frames, final %02d:%02d\n", frame, w.hour(), w.minute());
}

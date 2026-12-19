// alarm_fx.cpp — reference drawing code for the alarm screens (host-tested through hostsim/mock_jet.h).
#include "alarm_fx.h"
#include "alarm_wheel.h"
#include "fx_common.h"
#include <stdio.h>
#include <string.h>

using namespace fx;
namespace alarmui {
namespace {
constexpr float TAU = 6.2831853f;
const Accent &A = ORANGE;

float wave_L(float d) { return d < 0 ? expf(-(d * d) / 40.f) : expf(-d / 15.f) * cosf(d / 8.5f); }

// --------------------------------------------------------------------------------------------- small widgets
void chevron(float x, float y, float s, int dir, uint32_t rgb, float a) {            // dir: -1 '‹', +1 '›'
  jet_line(x - dir * s * 0.5f, y - s, x + dir * s * 0.5f, y, 2.4f, rgb, a);
  jet_line(x + dir * s * 0.5f, y, x - dir * s * 0.5f, y + s, 2.4f, rgb, a);
}
void text_over(const JetFont &f, const char *s, float x, float cy, uint32_t rgb, float a = 1.f, int align = 1, float scale = 1.f) {
  // bg=-1 blends the glyph edges with the actual filled pill; text_c()/bg=0
  // assumes a black background and makes dark-on-orange labels look fuzzy.
  jet_text(f, s, x, cy - jet_text_mid(f, s) * scale, rgb, a, align, -1, scale);
}
void pill(float x0, float y0, float x1, float y1, uint32_t fill, uint32_t border, float press) {   // press 0..1: sinks the pill
  const float h = (y1 - y0) * 0.5f, k = 1.f - 0.08f * press;
  const float cx = (x0 + x1) * .5f, cy = (y0 + y1) * .5f, hw = (x1 - x0) * .5f * k, hh = (y1 - y0) * .5f * k;
  if (border != 0xFFFFFFFF) jet_rrect(cx - hw, cy - hh, cx + hw, cy + hh, h * k, border, 1.f);
  if (fill != 0xFFFFFFFF) jet_rrect(cx - hw + 1.5f, cy - hh + 1.5f, cx + hw - 1.5f, cy + hh - 1.5f, h * k - 1.5f, fill, 1.f);
}
void frame(float dy, uint32_t col) { ring_draw(2.f, dy, [&](float) { return col; }, 120); }

// --------------------------------------------------------------------------------------------- the bezel
// A ring of N dots; tick i sits at angle (i - vis) * 2π/N (clockwise from the pointer at 12 o'clock).
// Dots at i <= vis are "elapsed" and lit; a fisheye grows the dots near the pointer.
void bezel(float R, int N, float vis, float act, float calm, int major, float r0, bool enabled, float t) {
  const float step = TAU / N, emphasis = 1.f + 0.30f * act;
  for (int i = 0; i < N; i++) {
    float th = (i - vis) * step;
    th -= TAU * floorf((th + 3.14159265f) / TAU);                              // -π..π
    const float fe = expf(-(th * th) / 0.30f);                                       // fisheye, ±22°
    const bool mj = (i % major) == 0;
    const float lit = sat(vis - i + 1.f) * (i <= (int)floorf(vis + 0.999f) ? 1.f : 0.f);
    float r = r0 * (0.80f + 0.70f * fe) * (mj ? 1.25f : 1.f) * emphasis;
    uint32_t col; float al;
    if (lit > 0.01f) {
      const uint32_t base = enabled ? mixc(A.dim, A.mid, 0.55f + 0.45f * fe) : mixc(0x4A4A52, 0x8A8A92, fe);
      col = enabled ? mixc(base, A.hi, sat(fe * 1.15f - 0.25f)) : base; al = (0.85f + 0.15f * fe) * calm;
    } else { col = mixc(mj ? 0x5A5A62 : 0x44444B, 0x8A8A92, fe); al = (0.80f + 0.20f * fe) * calm; }
    const float x = CX + sinf(th) * R, y = CY - cosf(th) * R;
    if (lit > 0.01f && enabled && fe > 0.55f) jet_glow(x, y, r * 3.6f, A.mid, 0.28f * fe * calm * (0.7f + 0.3f * act));
    jet_circle(x, y, r, col, sat(al));
  }
  (void)t;
}
}  // namespace

void init() { dome_init(); }

const char *days_label(uint8_t d, char *b, int n) {
  static const char *N2[7] = {"Пн", "Вт", "Ср", "Чт", "Пт", "Сб", "Вс"};
  d &= 0x7F; int cnt = 0; for (int i = 0; i < 7; i++) cnt += (d >> i) & 1;
  if (d == 0) snprintf(b, n, "Один раз");
  else if (d == 0x7F) snprintf(b, n, "Каждый день");
  else if (d == 0x1F) snprintf(b, n, "Пн-Пт");
  else if (d == 0x60) snprintf(b, n, "Сб, Вс");
  else if (cnt <= 3) { b[0] = 0; for (int i = 0; i < 7; i++) if ((d >> i) & 1) { size_t l = strlen(b); snprintf(b + l, n - l, "%s%s", l ? " " : "", N2[i]); } }
  else snprintf(b, n, "%d дн.", cnt);
  return b;
}

// ============================================================================================= EDITOR
Hit edit_hit(float x, float y) {
  if (x < 54 && y < 48) return HIT_BACK;
  if (x > 166 && y < 52) return HIT_SWITCH;
  if (x > 80 && x < 160 && y > 142 && y < 174) return HIT_DAYS;
  return HIT_NONE;
}

void edit_draw(const EditView &v, float dy) {
  const bool on = v.enabled;
  // frame: a faint orange tint says "armed"
  frame(dy, on ? mixc(TRACK, A.dim, 0.38f) : TRACK);

  // --- rings
  const float calm_h = 1.f - 0.45f * v.act_m, calm_m = 1.f - 0.45f * v.act_h;
  bezel(94.f, 24, v.vis_h, v.act_h, calm_h, 6, 3.2f, on, v.t);
  bezel(68.f, 60, v.vis_m, v.act_m, calm_m, 5, 2.0f, on, v.t);
  // pointer notches (outer one points at the hours ring from outside, inner one at the minutes ring from inside)
  const uint32_t nh = mixc(on ? A.mid : GRAY_D, A.hi, v.act_h), nm = mixc(on ? A.mid : GRAY_D, A.hi, v.act_m);
  jet_triangle(120.f, CY - 94.f - 8.f + dy, 115.5f, CY - 94.f - 16.f + dy, 124.5f, CY - 94.f - 16.f + dy, nh, 1.f);
  jet_triangle(120.f, CY - 68.f + 9.f + dy, 116.f, CY - 68.f + 17.f + dy, 124.f, CY - 68.f + 17.f + dy, nm, 1.f);

  // --- centre: time with per-part emphasis and a short drop-in on change
  char hh[4], mm[4]; snprintf(hh, sizeof hh, "%02d", v.hour); snprintf(mm, sizeof mm, "%02d", v.minute);
  const float sc = 0.90f, wh = jet_text_width(jet_font_40, hh, sc), wc = jet_text_width(jet_font_40, ":", sc), wm = jet_text_width(jet_font_40, mm, sc);
  const float x0 = CX - (wh + wc + wm) * .5f, ty = 101.f + dy;
  const uint32_t base = on ? WHITE : GRAY, ch = mixc(base, A.mid, v.act_h * 0.9f), cm = mixc(base, A.mid, v.act_m * 0.9f);
  const float ah = 1.f - 0.45f * fabsf(v.roll_h), am = 1.f - 0.45f * fabsf(v.roll_m);
  jet_text(jet_font_40, hh, x0, ty - jet_text_mid(jet_font_40, hh) * sc - v.roll_h * 5.f, ch, ah, 0, 0, sc);
  const float colon_a = on ? 0.65f + 0.35f * (0.5f + 0.5f * sinf(v.t * 2.f)) : 0.5f;
  jet_text(jet_font_40, ":", x0 + wh, ty - jet_text_mid(jet_font_40, ":") * sc - 1.f, mixc(base, A.mid, on ? 0.5f : 0.f), colon_a, 0, 0, sc);
  jet_text(jet_font_40, mm, x0 + wh + wc, ty - jet_text_mid(jet_font_40, mm) * sc - v.roll_m * 5.f, cm, am, 0, 0, sc);

  // --- label row: countdown, or the ramp chevrons while holding
  if (v.ramp_level > 0) {
    for (int i = 0; i < 4; i++) {
      const bool lit = i < v.ramp_level; const float x = CX + v.ramp_dir * (i - 1.5f) * 11.f;
      if (lit) jet_glow(x, 128.f + dy, 9.f, A.mid, 0.35f);
      chevron(x, 128.f + dy, 4.5f, v.ramp_dir, lit ? A.hi : 0x3A3A40, 1.f);
    }
  } else {
    char b[40];
    if (!on || v.minutes_until < 0) snprintf(b, sizeof b, "выключен");
    else if (v.minutes_until < 60) snprintf(b, sizeof b, "через %d мин", v.minutes_until);
    else if (v.minutes_until % 60 == 0) snprintf(b, sizeof b, "через %d ч", v.minutes_until / 60);
    else snprintf(b, sizeof b, "через %d ч %d мин", v.minutes_until / 60, v.minutes_until % 60);
    text_c(jet_font_12, b, CX, 128.f + dy, on ? mixc(GRAY, A.hi, 0.35f) : GRAY_D);
  }

  // --- days pill
  { char b[24]; days_label(v.days, b, sizeof b);
    pill(84.f, 144.f + dy, 156.f, 166.f + dy, 0x000000, on ? A.dim : 0x2E2E33, v.press_pill);
    text_over(jet_font_12, b, CX, 155.f + dy, on ? A.hi : GRAY, 1.f); }

  // --- top bar: back chevron, switch
  chevron(23.f, 26.f + dy, 7.f, -1, mixc(GRAY, WHITE, v.press_back), 1.f);
  { const float x0s = 174.f, x1s = 208.f, y0s = 18.f + dy, y1s = 36.f + dy, k = v.sw;
    jet_rrect(x0s, y0s, x1s, y1s, 9.f, mixc(0x2E2E33, A.mid, k), 1.f);
    jet_rrect(x0s + 1.5f, y0s + 1.5f, x1s - 1.5f, y1s - 1.5f, 7.5f, mixc(0x000000, A.dim, k * 0.55f), 1.f);
    const float kx = lerpf(x0s + 9.f, x1s - 9.f, k) , ky = (y0s + y1s) * .5f;
    if (k > 0.2f) jet_glow(kx, ky, 15.f, A.mid, 0.55f * k);
    jet_circle(kx, ky, 5.4f + 0.8f * v.press_sw, mixc(GRAY, A.hi, k), 1.f); }
}

// ============================================================================================= REPEAT + SNOOZE SHEET
namespace {
constexpr float DAY_X[7] = {36.f, 84.f, 132.f, 180.f, 60.f, 108.f, 156.f}, DAY_Y[7] = {62.f, 62.f, 62.f, 62.f, 106.f, 106.f, 106.f}, DAY_R = 18.f;
constexpr float PRE_Y = 148.f, SNZ_Y = 198.f;
}
SheetHit sheet_hit(float x, float y) {
  if (x < 54 && y < 46) return SH_BACK;
  for (int i = 0; i < 7; i++) if (hypotf(x - DAY_X[i] - 12.f, y - DAY_Y[i]) < DAY_R + 5.f) return (SheetHit)i;
  if (y > PRE_Y - 15 && y < PRE_Y + 15) { if (x < 80) return SH_ONCE; if (x < 144) return SH_WEEKDAYS; return SH_DAILY; }
  if (y > SNZ_Y - 15 && y < SNZ_Y + 15) { if (x < 88) return SH_SNZ5; if (x < 152) return SH_SNZ10; return SH_SNZ15; }
  return SH_NONE;
}
void sheet_draw(const SheetView &v, float dy) {
  frame(dy, mixc(TRACK, A.dim, 0.38f));
  chevron(23.f, 26.f + dy, 7.f, -1, mixc(GRAY, WHITE, v.press == SH_BACK ? 1.f : 0.f), 1.f);
  text_c(jet_font_16, "Повтор", CX, 26.f + dy, WHITE);
  static const char *DN[7] = {"Пн", "Вт", "Ср", "Чт", "Пт", "Сб", "Вс"};
  for (int i = 0; i < 7; i++) {
    const float x = DAY_X[i] + 12.f, y = DAY_Y[i] + dy; const bool sel = (v.days >> i) & 1, pr = v.press == i;
    const float r = DAY_R * (pr ? 0.92f : 1.f);
    if (sel) { jet_glow(x, y, r * 1.9f, A.mid, 0.38f); jet_circle(x, y, r, A.mid, 1.f); jet_circle(x - 4.f, y - 5.f, r * 0.42f, A.hi, 0.35f); }
    else { jet_circle(x, y, r, 0x3A3A40, 1.f); jet_circle(x, y, r - 1.6f, 0x000000, 1.f); }
    text_over(jet_font_16, DN[i], x, y, sel ? 0x2A1204 : GRAY);
  }
  struct P { const char *t; float x0, x1; int id; uint8_t mask; } pres[3] = {{"Один раз", 10.f, 76.f, SH_ONCE, 0}, {"Будни", 82.f, 140.f, SH_WEEKDAYS, 0x1F}, {"Каждый день", 146.f, 230.f, SH_DAILY, 0x7F}};
  for (auto &p : pres) {
    const bool sel = v.days == p.mask;
    pill(p.x0, PRE_Y - 12 + dy, p.x1, PRE_Y + 12 + dy, sel ? A.dim : 0x000000, sel ? A.mid : 0x34343A, v.press == p.id ? 1.f : 0.f);
    text_over(jet_font_12, p.t, (p.x0 + p.x1) * .5f, PRE_Y + dy, sel ? A.hi : GRAY);
  }
  text_c(jet_font_12, "Отложить на", CX, SNZ_Y - 27.f + dy, GRAY_D);
  const int vals[3] = {5, 10, 15};
  for (int i = 0; i < 3; i++) {
    const float x0 = 48.f + i * 48.f, x1 = x0 + 44.f; const bool sel = v.snooze_min == vals[i]; char b[8]; snprintf(b, sizeof b, "%d", vals[i]);
    pill(x0, SNZ_Y - 12 + dy, x1, SNZ_Y + 12 + dy, sel ? A.mid : 0x000000, sel ? A.mid : 0x34343A, v.press == SH_SNZ5 + i ? 1.f : 0.f);
    text_over(jet_font_16, b, (x0 + x1) * .5f, SNZ_Y + dy, sel ? 0x2A1204 : GRAY);
  }
  text_c(jet_font_12, "мин", 48.f + 3 * 48.f + 12.f, SNZ_Y + dy, GRAY_D);
}

// ============================================================================================= RINGING
RingHit ringing_hit(float x, float y) {
  if (y > 140 && y < 189 && x > 28 && x < 212) return RH_SNOOZE;
  if (y >= 189 && y < 232 && x > 44 && x < 196) return RH_DISMISS;
  return RH_NONE;
}
void ringing_draw(const RingView &v, float dy) {
  const float per = RING_PERIOD_S, ph = fmodf(v.t, per) / per;                      // 0..1 inside the current beat
  const float beat = expf(-ph * 5.f);                                                // 1 right after the haptic pulse
  const float Rw = 150.f * (1.f - (1.f - ph) * (1.f - ph)), amp = 1.f - 0.55f * ph, intro = sstep(0.f, 0.25f, v.t);

  // dot dome with a shockwave per beat (same profile as the charge animation)
  dome_each(0.45f * sinf(0.6f * v.t), -0.20f, [&](float sx, float sy, float zz, float edge, float, int) {
    const float rho = hypotf(sx, sy), d = Rw - rho, L = wave_L(d), Lp = L > 0 ? L : 0, G = d > 0 ? expf(-d / 70.f) : 0.f;
    float b = (0.10f + 0.30f * G * amp + 0.85f * Lp * amp) * intro;
    const float ax = fabsf(sx) - 80.f, ay1 = fabsf(sy + 40.f) - 40.f, ay2 = fabsf(sy - 64.f) - 44.f;      // keep time + buttons readable
    const float shield = fmaxf(sat(1.f - fmaxf(fmaxf(ax, ay1), 0.f) / 10.f), sat(1.f - fmaxf(fmaxf(ax, ay2), 0.f) / 10.f));
    const float depth = 0.40f + 0.60f * zz, al = b * depth * edge * (1.f - 0.82f * shield);
    if (al < 0.03f) return;
    const float r = 1.6f * (0.55f + 0.45f * zz) * (1.f + 2.0f * Lp * amp);
    if (Lp * amp > 0.45f) jet_glow(CX + sx, CY + sy + dy, r * 3.4f, A.mid, 0.26f * Lp * depth * edge);
    jet_circle(CX + sx, CY + sy + dy, r, mixc(A.dim, mixc(A.mid, A.hi, sat(Lp * 1.1f - 0.2f)), sat(b * 1.4f)), sat(al));
  });

  // frame: the remaining auto-snooze time drains clockwise; flashes with each beat
  { const float left = sat(v.auto_left);
    ring_draw(3.f, dy, [&](float sm) {
      uint32_t c = TRACK;
      if (sm <= left) { c = mixc(A.dim, A.mid, 0.55f + 0.45f * beat); c = mixc(c, A.hi, 0.55f * beat); }
      return c; }, 120);
    if (left > 0.004f && left < 0.999f) { float hx, hy; ring_point(left, 1.5f, hx, hy); jet_glow(hx, hy + dy, 14.f, A.mid, 0.5f); jet_circle(hx, hy + dy, 3.f, A.hi, 1.f); } }

  // time
  char t[16]; snprintf(t, sizeof t, "%02d:%02d", (v.minutes / 60) % 24, v.minutes % 60);
  const float pulse = 1.f + 0.035f * beat;
  jet_glow(CX, 78.f + dy, 48.f, A.mid, 0.12f * beat * intro);
  text_c(jet_font_60, t, CX, 78.f + dy, mixc(WHITE, A.hi, 0.35f * beat), intro, 1, pulse);
  char l[48], d[24]; days_label(v.days, d, sizeof d);
  if (v.snooze_count > 0) snprintf(l, sizeof l, "Отложен · %d", v.snooze_count); else snprintf(l, sizeof l, "Будильник · %s", d);
  text_c(jet_font_12, l, CX, 118.f + dy, v.snooze_count > 0 ? A.mid : GRAY, intro);

  // buttons: big primary SNOOZE, quiet secondary DISMISS
  const float up = (1.f - intro) * 16.f;
  { char b[32]; snprintf(b, sizeof b, "Отложить %d мин", v.snooze_min);
    const float k = v.press == 1 ? 1.f : 0.f;
    pill(40.f, 146.f + dy + up, 200.f, 184.f + dy + up, dimc(mixc(A.mid, A.hi, 0.25f * k), intro), 0xFFFFFFFF, k);
    text_over(jet_font_16, b, CX, 165.f + dy + up, 0x2A1204, intro); }
  { const float k = v.press == 2 ? 1.f : 0.f;
    pill(60.f, 194.f + dy + up, 180.f, 222.f + dy + up, mixc(0x000000, A.dim, 0.5f * k), dimc(mixc(A.dim, A.mid, 0.4f * k), intro), k);
    text_over(jet_font_16, "Выключить", CX, 208.f + dy + up, mixc(GRAY, WHITE, 0.6f + 0.4f * k), intro); }
}

// ============================================================================================= SNOOZED TOAST ("sleeping" orb)
namespace {
void dotted(float x0, float y0, float x1, float y1, float sp, float r, uint32_t c, float a, float upto) {   // upto 0..1: draws the stroke in
  const float L = hypotf(x1 - x0, y1 - y0); const int n = (int)(L / sp) + 1;
  for (int i = 0; i <= n; i++) { const float k = (float)i / n; if (k > upto) break; jet_circle(x0 + (x1 - x0) * k, y0 + (y1 - y0) * k, r, c, a); }
}
void zed(float x, float y, float s, float a, float prog) {                         // a dotted "Z" 2s wide, drawn in 3 strokes
  const float sp = fmaxf(2.6f, s * 0.42f), r = fmaxf(0.9f, s * 0.11f);
  dotted(x - s, y - s, x + s, y - s, sp, r, A.mid, a, sat(prog * 3.f));
  dotted(x + s, y - s, x - s, y + s, sp, r, A.mid, a, sat(prog * 3.f - 1.f));
  dotted(x - s, y + s, x + s, y + s, sp, r, A.mid, a, sat(prog * 3.f - 2.f));
}
}
void toast_draw(const ToastView &v, float dy) {
  frame(dy, mixc(TRACK, A.dim, 0.38f));
  const float in = sstep(0.f, 0.35f, v.t), breathe = 0.5f + 0.5f * sinf(v.t * 2.4f);
  // sleeping orb: a flat disc of dots that breathes
  const float rx = 52.f, ry = 9.f + 1.8f * breathe;
  jet_circle(CX, 118.f + dy, 2.2f, A.hi, in);
  for (int k = 1; k <= 5; k++) {
    const float rr = k / 5.f; const int cnt = 6 * k;
    for (int i = 0; i < cnt; i++) {
      const float a = (float)i / cnt * TAU + k * 0.35f + 0.25f * v.t * (k % 2 ? 1.f : -1.f);
      jet_circle(CX + cosf(a) * rr * rx, 118.f + dy + sinf(a) * rr * ry, 1.25f + 0.4f * (1.f - rr), mixc(A.dim, A.mid, 0.4f + 0.6f * (1.f - rr * 0.6f)), 0.95f * in);
    }
  }
  jet_glow(CX, 118.f + dy, 64.f, A.mid, 0.14f * in * (0.7f + 0.3f * breathe));
  // z z Z rising
  const float p0 = sat((v.t - 0.15f) / 0.45f), p1 = sat((v.t - 0.40f) / 0.45f), p2 = sat((v.t - 0.65f) / 0.45f);
  const float fl = 0.5f + 0.5f * sinf(v.t * 1.6f);
  zed(138.f, 98.f - 2.f * fl + dy, 5.5f, 0.55f * p0, p0);
  zed(153.f, 80.f - 3.f * fl + dy, 8.5f, 0.75f * p1, p1);
  zed(173.f, 56.f - 4.f * fl + dy, 12.f, 1.0f * p2, p2);
  text_c(jet_font_24, "Отложено", CX, 158.f + dy, WHITE, in);
  char b[24]; snprintf(b, sizeof b, "до %02d:%02d", (v.until_minutes / 60) % 24, v.until_minutes % 60);
  text_c(jet_font_16, b, CX, 188.f + dy, A.mid, in);
}

}  // namespace jetalarmui

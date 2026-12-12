// noise_fx.cpp — reference implementation of the noise-meter screen (host-tested through hostsim/mock_jet.h).
#include "noise_fx.h"
#include "fx_common.h"
#include <stdio.h>

using namespace fx;
namespace {
constexpr int   NS = 16;                                // stripes per column
constexpr float DB0 = 30.f, DB_STEP = 5.f;              // stripe i covers [30+5i, 35+5i) dB  =>  30..110 dB
constexpr float COL_X[2] = {31.f, 209.f}, COL_Y0 = 184.f /*bottom stripe centre*/, PITCH = 8.f, SW = 17.f, SH = 4.6f;

uint32_t level_colour(float db, float k = 1.f) {         // yellow, escalating to amber / red for hearing-risk levels
  if (db >= 100.f) return mixc(AMBER, RED, sat((db - 100.f) / 6.f));
  if (db >= 85.f)  return mixc(YELLOW.mid, AMBER, sat((db - 85.f) / 6.f));
  return mixc(YELLOW.dim, YELLOW.mid, (0.35f + 0.65f * sat((db - DB0) / 55.f)) * k);
}
const char *category(float db) {
  return db < 40 ? "ТИХО" : db < 60 ? "НОРМАЛЬНО" : db < 75 ? "ШУМНО" : db < 85 ? "ГРОМКО" : db < 100 ? "ОЧЕНЬ ГРОМКО" : "ОПАСНО";
}

void column(int ch, float level, float peak, bool dead, bool valid) {
  const float cx = COL_X[ch];
  int head = -1; float head_f = 0;
  // glows first (under the stripes)
  if (valid && !dead) {
    for (int i = 0; i < NS; i++) { const float f = sat((level - (DB0 + DB_STEP * i)) / DB_STEP); if (f > 0) { head = i; head_f = f; } }
    if (head >= 0) { const float cy = COL_Y0 - PITCH * head; jet_glow(cx, cy, 17.f, level_colour(DB0 + DB_STEP * (head + .5f)), 0.50f * (0.4f + 0.6f * head_f)); }
    const int pi = (int)((peak - DB0) / DB_STEP);
    if (pi >= 0 && pi < NS && peak > level + 2.5f) jet_glow(cx, COL_Y0 - PITCH * pi, 13.f, YELLOW.hi, 0.35f);
  }
  for (int i = 0; i < NS; i++) {
    const float cy = COL_Y0 - PITCH * i, v = DB0 + DB_STEP * (i + .5f);
    const uint32_t off = dead ? dimc(GRAY_D, 0.30f) : dimc(YELLOW.dim, 0.30f);
    float f = (valid && !dead) ? sat((level - (DB0 + DB_STEP * i)) / DB_STEP) : 0.f;
    uint32_t c = mixc(off, level_colour(v), f);
    jet_rrect(cx - SW * .5f, cy - SH * .5f, cx + SW * .5f, cy + SH * .5f, SH * .5f, c, 1.f);
  }
  if (valid && !dead) {                                    // peak marker
    const int pi = (int)((peak - DB0) / DB_STEP);
    if (pi >= 0 && pi < NS && peak > level + 2.5f) { const float cy = COL_Y0 - PITCH * pi; jet_rrect(cx - SW * .5f, cy - SH * .5f, cx + SW * .5f, cy + SH * .5f, SH * .5f, YELLOW.hi, 1.f); }
  }
  text_c(jet_font_12, ch ? "R" : "L", cx, 199.f, dead ? GRAY_D : GRAY);
}
}  // namespace

void noise_fx_init() { dome_init(); }

void noise_fx_draw(const NoiseView &v, float dy) {
  const bool live = v.valid;
  const float ln[2] = {sat((v.bar_db[0] - DB0) / 80.f), sat((v.bar_db[1] - DB0) / 80.f)};
  const float top_db = v.valid ? v.head_db : 0.f;
  const uint32_t accent = level_colour(top_db < 40 ? 70.f : top_db);   // keeps yellow until 85 dB

  // 1. dot orb: the lit region grows from the centre with the level; left half follows L, right half follows R
  {
    const float rot = 0.45f * sinf(0.35f * v.t), tilt = -0.20f;   // bounded sway: the dot table only covers ~ +-0.5 rad of yaw
    dome_each(rot, tilt, [&](float sx, float sy, float zz, float edge, float, int) {
      const float side = sat((sx + 45.f) / 90.f), l = lerpf(ln[0], ln[1], side), Rl = 22.f + 130.f * l, rho = hypotf(sx, sy);
      float b = 0.10f + (live ? 0.42f : 0.f) * sat((Rl - rho) / 18.f);
      b *= 0.93f + 0.07f * sinf(v.t * 2.2f + rho * 0.06f);
      const float ax = fabsf(sx) - 54.f, ay1 = fabsf(sy + 4.f) - 44.f, ay2 = fabsf(sy - 66.f) - 14.f;        // keep number / stats readable
      const float shield = fmaxf(sat(1.f - fmaxf(fmaxf(ax, ay1), 0.f) / 10.f), sat(1.f - fmaxf(fmaxf(ax, ay2), 0.f) / 10.f));
      const float colx = sat((fabsf(sx) - 66.f) / 8.f);                                                         // columns own the outer 50 px
      const float depth = 0.40f + 0.60f * zz;
      float al = b * depth * edge * (1.f - 0.80f * shield) * (1.f - 0.9f * (1.f - colx) * sat(1.f - fabsf(sy - 4.f) / 78.f) * (fabsf(sx) > 66.f ? 1.f : 0.f));
      if (al < 0.03f) return;
      const float r = 1.55f * (0.55f + 0.45f * zz) * (1.f + 0.9f * (b - 0.1f));
      if (b > 0.5f) jet_glow(CX + sx, CY + sy + dy, r * 3.4f, accent, 0.20f * b * depth * edge);
      jet_circle(CX + sx, CY + sy + dy, r, mixc(YELLOW.dim, mixc(accent, YELLOW.hi, 0.25f), sat(b * 1.5f)), sat(al));
    });
  }

  // 2. stereo stripe columns
  column(0, v.bar_db[0], v.peak_db[0], v.dead[0], live);
  column(1, v.bar_db[1], v.peak_db[1], v.dead[1], live);
  for (int lab = 60; lab <= 100; lab += 20) {                 // tiny scale on both columns (inner side)
    const float cy = COL_Y0 - PITCH * ((lab - DB0) / DB_STEP) + 0.f; char b[8]; snprintf(b, sizeof b, "%d", lab);
    text_c(jet_font_12, b, COL_X[0] + 24.f, cy, GRAY_D); text_c(jet_font_12, b, COL_X[1] - 24.f, cy, GRAY_D);
  }

  // 3. hero value
  char num[8];
  if (!live) snprintf(num, sizeof num, "—"); else if (v.below_floor) snprintf(num, sizeof num, "<30"); else snprintf(num, sizeof num, "%d", (int)(v.head_db + 0.5f));
  const float hs = (!live) ? 1.f : v.below_floor ? 0.75f : v.head_db >= 99.5f ? 0.82f : 1.f;    // 3 digits must not touch the scale labels
  text_c(jet_font_80, num, CX, 104.f + dy, live ? WHITE : GRAY_D, 1.f, 1, hs);
  text_c(jet_font_16, "дБА", CX, 152.f + dy, live ? mixc(accent, YELLOW.hi, 0.1f) : GRAY_D);
  text_c(jet_font_16, live ? category(v.head_db) : "ШУМОМЕР", CX, 44.f + dy, live ? accent : GRAY);

  // 4. min / average / max
  if (live) {
    const char *lab[3] = {"МИН", "СРЕД", "МАКС"}; const float val[3] = {v.min_db, v.leq_db, v.max_db}; const float x[3] = {80.f, 120.f, 160.f};
    for (int i = 0; i < 3; i++) {
      char b[8]; snprintf(b, sizeof b, "%d", (int)(val[i] + 0.5f));
      text_c(jet_font_12, lab[i], x[i], 174.f + dy, GRAY); text_c(jet_font_16, b, x[i], 190.f + dy, i == 2 ? level_colour(val[i]) : WHITE);
    }
  }
  // 5. overload badge
  if (v.clip) {
    const float k = 0.6f + 0.4f * sinf(v.t * 9.f);
    jet_glow(CX - 38.f, 26.f + dy, 12.f, RED, 0.6f * k); jet_circle(CX - 38.f, 26.f + dy, 3.f, RED, 1.f);
    text_c(jet_font_12, "ПЕРЕГРУЗ", CX + 4.f, 26.f + dy, RED);
  }
}

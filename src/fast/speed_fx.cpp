// speed_fx.cpp — reference implementation of the GPS speedometer screen.
#include "speed_fx.h"
#include "fx_common.h"
#include <stdio.h>

using namespace fx;
namespace {
const Accent &A = CYAN;
float wave_L(float d) { return d < 0 ? expf(-(d * d) / 40.f) : expf(-d / 15.f) * cosf(d / 8.5f); }   // same ripple profile as the charge animation
uint32_t hash_u(uint32_t x) { x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16; return x; }

void fmt_time(char *b, size_t n, float s) { int m = (int)(s / 60), ss = (int)s % 60; snprintf(b, n, "%d:%02d", m, ss); }

// dot dome: rot/tilt, per-dot callback lambda returns (brightness b, extra size k, colour t) through refs
template <class Fn> void dome(float rot, float shield_cy, float shield_hw, float shield_hh, float master, Fn fn) {
  dome_each(rot, -0.20f, [&](float sx, float sy, float zz, float edge, float xr, int idx) {
    float b = 0, k = 0, hi = 0; fn(sx, sy, zz, xr, idx, b, k, hi);
    const float ax = fabsf(sx) - shield_hw, ay = fabsf(sy - shield_cy) - shield_hh;
    const float shield = sat(1.f - fmaxf(fmaxf(ax, ay), 0.f) / 10.f);
    const float depth = 0.40f + 0.60f * zz, al = b * depth * edge * master * (1.f - 0.85f * shield);
    if (al < 0.03f) return;
    const float r = 1.55f * (0.55f + 0.45f * zz) * (1.f + k);
    if (b > 0.62f) jet_glow(CX + sx, CY + sy, r * 3.0f, A.mid, 0.24f * b * depth * edge * master);
    jet_circle(CX + sx, CY + sy, r, mixc(A.dim, mixc(A.mid, A.hi, hi), sat(b * 1.4f)), sat(al));
  });
}
}  // namespace

void speed_fx_init() { dome_init(); }

void speed_fx_draw(const SpeedView &v, float dy) {
  const SpeedMode m = v.mode;
  char b[48];   // Cyrillic is 2 bytes per char in UTF-8

  // ============================================================ SEARCHING: orb with a sweeping band + comet on the frame
  if (m == SpeedMode::Searching) {
    const float band = sinf(v.t * 2.6f) * 0.70f;
    dome(0.45f * sinf(0.7f * v.t), 8.f, 74.f, 44.f, 1.f, [&](float, float, float, float xr, int idx, float &bb, float &k, float &hi) {
      const float g = expf(-((xr - band) * (xr - band)) / 0.026f);
      bb = 0.30f + 0.65f * g; k = 0.9f * g; hi = g;
      const uint32_t h = hash_u(idx) & 255;                                           // satellites "appearing" as flickers
      if ((int)h < 5 + 4 * v.sats_view) { const float f = sinf(v.t * 3.1f + h * 0.37f); if (f > 0.75f) { bb = fmaxf(bb, 0.9f * (f - 0.75f) * 4.f); k = fmaxf(k, 0.7f); hi = 1.f; } }
    });
    const float head = v.t * 0.42f - floorf(v.t * 0.42f);
    ring_draw(3.f, dy, [&](float sm) {
      float d = head - sm; if (d < 0) d += 1.f;                                         // tail behind the head
      const float k = d < 0.18f ? 1.f - d / 0.18f : 0.f;
      return mixc(TRACK, mixc(A.mid, A.hi, k * k), k);
    }, 120);
    { float hx, hy; ring_point(head, 1.5f, hx, hy); jet_glow(hx, hy + dy, 20.f, A.mid, 0.6f); jet_circle(hx, hy + dy, 3.2f, A.hi, 1.f); }
    text_c(jet_font_24, "Поиск GPS", CX, 104.f + dy, WHITE);
    if (v.sats_view > 0) snprintf(b, sizeof b, "Спутников: %d", v.sats_view); else snprintf(b, sizeof b, "Запуск приёмника…");
    text_c(jet_font_16, b, CX, 134.f + dy, A.mid);
    fmt_time(b, sizeof b, v.search_s); text_c(jet_font_12, b, CX, 160.f + dy, GRAY);
    if (v.search_s > 45.f) {
      const float a = sat((v.search_s - 45.f) / 1.5f);
      text_c(jet_font_12, "Выйдите на открытое место", CX, 188.f + dy, AMBER, a);
    }
    return;
  }

  // ============================================================ ERROR
  if (m == SpeedMode::Error) {
    ring_draw(3.f, dy, [&](float) { return mixc(TRACK, RED, 0.35f + 0.25f * sinf(v.t * 3.f)); }, 120);
    jet_glow(CX, 66.f + dy, 26.f, RED, 0.35f); jet_circle(CX, 66.f + dy, 4.f, RED, 1.f);
    text_c(jet_font_24, "GPS", CX, 104.f + dy, WHITE);
    text_c(jet_font_16, "не отвечает", CX, 136.f + dy, RED);
    text_c(jet_font_12, "проверьте питание приёмника", CX, 170.f + dy, GRAY);
    return;
  }

  // ============================================================ TRACKING / LOST
  const bool lost = m == SpeedMode::Lost;
  const float ts = v.t_state, lock = (m == SpeedMode::Tracking) ? ts : 99.f;            // seconds since the fix was acquired
  const float frac = sat(v.speed_kmh / v.scale_kmh);

  // 1. fix-lock burst: ring of dots expanding from the centre, then the dome dissolves
  if (lock < 1.6f) {
    const float x = sat(lock / 0.9f), Rw = 150.f * (1.f - (1.f - x) * (1.f - x)), fade = 1.f - sstep(0.9f, 1.6f, lock);
    dome(0.45f * sinf(0.7f * v.t), 0.f, 60.f, 40.f, fade, [&](float sx, float sy, float, float, int, float &bb, float &k, float &hi) {
      const float d = Rw - hypotf(sx, sy), L = wave_L(d), Lp = L > 0 ? L : 0, G = d > 0 ? expf(-d / 75.f) : 0.f;
      bb = 0.10f + 0.40f * G + 0.85f * Lp; k = 2.0f * Lp; hi = sat(Lp * 1.1f - 0.2f);
    });
    if (lock < 0.5f) jet_glow(CX, CY + dy, 18.f + 60.f * (lock / 0.5f), A.mid, 0.5f * (1.f - lock / 0.5f) * (1.f - lock / 0.5f));
  }

  // 2. gauge ring: track + fill (cyan) with a glowing head; ticks as dots inside the ring
  {
    const float ring_a = lost ? 0.5f : 1.f, th = 4.f;
    ring_draw(th, dy, [&](float sm) {
      float c = TRACK;
      if (lock < 1.2f) {                                                                 // wave glint passes through the frame
        float mx, my; ring_point(sm, th * .5f, mx, my);
        const float rr = 150.f * (1.f - (1.f - sat(lock / 0.9f)) * (1.f - sat(lock / 0.9f))), d = rr - hypotf(mx - CX, my - CY);
        c = mixc(c, A.hi, sat(wave_L(d) * 1.1f) * (1.f - sstep(0.9f, 1.2f, lock)));
      }
      if (!lost && sm <= frac) { const float k = sat(1.f - (frac - sm) * 12.f); c = mixc(A.mid, A.hi, k * 0.6f); }
      if (lost) c = mixc(TRACK, AMBER, 0.18f + 0.12f * sinf(v.t * 3.f));
      return dimc(c, lost ? 1.f : ring_a);
    });
    for (int i = 1; i <= 5; i++) {                                                       // tick dots at 1/6 .. 5/6 of the scale
      float tx, ty; ring_point(i / 6.f, 11.f, tx, ty);
      jet_circle(tx, ty + dy, 1.3f, (!lost && i / 6.f <= frac) ? A.hi : GRAY_D, lost ? 0.4f : 1.f);
    }
    if (!lost && frac > 0.004f && frac < 0.999f) { float hx, hy; ring_point(frac, th * .5f, hx, hy); jet_glow(hx, hy + dy, 22.f, A.mid, 0.55f); jet_circle(hx, hy + dy, th * 0.75f + 0.8f, A.hi, 1.f); }
  }

  // 3. hero speed
  {
    const float na = lost ? 0.45f : sstep(0.25f, 0.6f, lock), sc = lost ? 1.f : 0.82f + 0.18f * easeOutBack((lock - 0.2f) / 0.5f);
    if (lost) snprintf(b, sizeof b, "—"); else snprintf(b, sizeof b, "%d", (int)(v.speed_kmh + 0.5f));
    const float hs = (v.speed_kmh >= 99.5f && !lost) ? 0.82f : 1.f;                      // 3 digits
    text_c(jet_font_80, b, CX, 108.f + dy, lost ? GRAY_D : WHITE, na, 1, sc * hs);
    if (lost) text_c(jet_font_16, "Сигнал потерян", CX, 154.f + dy, AMBER); else text_c(jet_font_16, "км/ч", CX, 154.f + dy, A.mid, na);
    // scale end label under 12 o'clock (the gauge ends where it starts)
    if (!lost) { snprintf(b, sizeof b, "0–%d", (int)(v.scale_kmh + 0.5f)); text_c(jet_font_12, b, CX, 24.f + dy, GRAY_D, na); }
  }

  // 4. sats chip (top) and trip stats (bottom)
  if (lock > 0.5f) {
    const float fa = lost ? 0.5f : sstep(0.5f, 0.9f, lock);
    const bool good = v.hdop <= 2.5f && !lost; const uint32_t qc = lost ? AMBER : good ? A.mid : AMBER;
    jet_glow(CX - 22.f, 42.f + dy, 9.f, qc, 0.45f * fa); jet_circle(CX - 22.f, 42.f + dy, 2.6f, qc, fa);
    text_c(jet_font_12, "GPS", CX - 6.f, 42.f + dy, GRAY, fa, 0); snprintf(b, sizeof b, "%d", v.sats_used);
    text_c(jet_font_12, b, CX + 26.f, 42.f + dy, WHITE, fa, 0);
    const char *l1 = "МАКС", *l2 = "ПУТЬ"; char v1[12], v2[16];
    snprintf(v1, sizeof v1, "%d", (int)(v.vmax_kmh + 0.5f));
    if (v.dist_km < 10.f) snprintf(v2, sizeof v2, "%.1f км", v.dist_km); else snprintf(v2, sizeof v2, "%.0f км", v.dist_km);
    text_c(jet_font_12, l1, 86.f, 180.f + dy, GRAY, fa); text_c(jet_font_16, v1, 86.f, 197.f + dy, WHITE, fa);
    text_c(jet_font_12, l2, 154.f, 180.f + dy, GRAY, fa); text_c(jet_font_16, v2, 154.f, 197.f + dy, WHITE, fa);
  }
}

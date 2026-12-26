// charge_fx.cpp — reference implementation. Host-tested through hostsim/mock_jet.h.
#include "charge_fx.h"
#ifdef HOSTSIM
#include "hostsim/mock_jet.h"
#else
#include "gfx/jet.h"
#include "gfx/jet_fonts.h"
#endif
#include <stdio.h>

#ifndef CFX_COUNT_UP
#define CFX_COUNT_UP 0
#endif
namespace {
// ------------------------------------------------------------------ palette
constexpr uint32_t G_DIM = 0x1B8A47, G_MID = 0x34C759, G_HI = 0xC9FFDD, C_TRACK_ = 0x2A2C30, WHITE = 0xFFFFFF;
constexpr float CX = 120.f, CYC = 120.f;           // wave / sphere centre
constexpr float FR_X0_ = 6.f, FR_Y0_ = 6.f, FR_X1_ = 233.f, FR_Y1_ = 233.f, FR_R_ = 34.f;

inline float sat(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
inline float sstep(float a, float b, float v) { float x = sat((v - a) / (b - a)); return x * x * (3 - 2 * x); }
inline float easeOutBack(float x) { x = sat(x); const float c1 = 1.4f, c3 = c1 + 1; float u = x - 1; return 1 + c3 * u * u * u + c1 * u * u; }
inline uint32_t mixc(uint32_t a, uint32_t b, float t) {
  t = sat(t);
  int ar = (a >> 16) & 255, ag = (a >> 8) & 255, ab = a & 255, br = (b >> 16) & 255, bg = (b >> 8) & 255, bb = b & 255;
  return ((uint32_t)(ar + (br - ar) * t) << 16) | ((uint32_t)(ag + (bg - ag) * t) << 8) | (uint32_t)(ab + (bb - ab) * t);
}
inline uint32_t dimc(uint32_t c, float k) { return mixc(0x000000, c, k); }   // on black, fade == colour scale

// ------------------------------------------------------------------ timeline
struct Tl { float wave0, waveT, fill0, fillT, shrink0, shrinkT, face0, faceT, total; };
Tl timeline(int pct) {
  // 2x быстрее исходного таймлайна + отдельно вдвое быстрее заливка рамки.
  Tl s;
  s.wave0 = 0.05f;  s.waveT = 0.625f;                       // front: centre -> corners
  s.fill0 = 0.65f;  s.fillT = (0.25f + 0.50f * pct / 100.f) * 0.6667f; // ещё в 1.5 раза быстрее заливки
  s.shrink0 = s.fill0 + s.fillT + 0.175f; s.shrinkT = 0.40f;
  s.face0 = s.shrink0 + 0.175f; s.faceT = 0.30f;
  s.total = s.shrink0 + s.shrinkT > s.face0 + s.faceT ? s.shrink0 + s.shrinkT : s.face0 + s.faceT;
  return s;
}
constexpr float WAVE_MAX = 150.f;                           // px: centre -> farthest frame corner (~145)
float wave_radius(const Tl &s, float t) {
  float x = sat((t - s.wave0) / s.waveT);
  if (t < s.wave0) return -1000.f;
  return WAVE_MAX * (1.f - (1.f - x) * (1.f - x));           // ease-out: fast "bang", slow arrival
}

// ------------------------------------------------------------------ dot dome
constexpr int N_SPHERE = 3600, MAXPTS = 2300;   // ~340 visible dots, 2.1k candidates = 12.6 KB
struct Pt { int16_t x, y, z; };                              // unit vector * 32767
Pt pts[MAXPTS]; int npts = 0;
constexpr float R_SPH = 150.f, CAM = 560.f;

// rounded-rect signed distance of a screen point to the frame outline (negative inside)
float sd_frame(float sx, float sy) {
  float qx = fabsf(sx) - (113.5f - FR_R_), qy = fabsf(sy) - (113.5f - FR_R_);
  return hypotf(fmaxf(qx, 0), fmaxf(qy, 0)) + fminf(fmaxf(qx, qy), 0) - FR_R_;
}

// ------------------------------------------------------------------ frame path (clockwise from top-middle)
void ring_point(float s, float inset, float &x, float &y) {
  const float x0 = FR_X0_ + inset, y0 = FR_Y0_ + inset, x1 = FR_X1_ + 0 - inset, y1 = FR_Y1_ - inset, r = FR_R_ - inset;
  const float xm = (x0 + x1) * .5f, ha = (x1 - x0) * .5f - r, hb = (x1 - x0) - 2 * r, v = (y1 - y0) - 2 * r, ar = 1.5707963f * r;
  const float len[9] = {ha, ar, v, ar, hb, ar, v, ar, ha};
  float tot = 0; for (float l : len) tot += l;
  float d = (s - floorf(s)) * tot;
  int k = 0; while (k < 8 && d > len[k]) { d -= len[k]; k++; }
  const float u = len[k] > 0 ? d / len[k] : 0, a = u * 1.5707963f;
  switch (k) {
    case 0: x = xm + u * ha; y = y0; break;
    case 1: x = x1 - r + r * sinf(a); y = y0 + r - r * cosf(a); break;
    case 2: x = x1; y = y0 + r + u * v; break;
    case 3: x = x1 - r + r * cosf(a); y = y1 - r + r * sinf(a); break;
    case 4: x = x1 - r - u * hb; y = y1; break;
    case 5: x = x0 + r - r * sinf(a); y = y1 - r + r * cosf(a); break;
    case 6: x = x0; y = y1 - r - u * v; break;
    case 7: x = x0 + r - r * cosf(a); y = y0 + r - r * sinf(a); break;
    default: x = x0 + r + u * ha; y = y0; break;
  }
}

// wave profile: d = px the front has already travelled past the point (negative = not reached yet)
float wave_L(float d) { return d < 0 ? expf(-(d * d) / 40.f) : expf(-d / 15.f) * cosf(d / 8.5f); }

// ------------------------------------------------------------------ bolt icon for the current pill
void bolt(float x, float y, float s, uint32_t rgb, float a) {
  jet_triangle(x + 1.5f * s, y - 6 * s, x - 3 * s, y + 1 * s, x + .5f * s, y + 1 * s, rgb, a);
  jet_triangle(x - .5f * s, y - 1 * s, x + 3 * s, y - 1 * s, x - 1.5f * s, y + 6 * s, rgb, a);
}
}  // namespace

// ====================================================================== public
void charge_fx_init() {
  npts = 0;
  for (int i = 0; i < N_SPHERE && npts < MAXPTS; i++) {
    const float z = 1.f - 2.f * (i + .5f) / N_SPHERE, r = sqrtf(1 - z * z), ph = i * 2.3999632f;
    const float x = r * cosf(ph), y = r * sinf(ph);
    if (z < -0.55f || fabsf(y) > 0.80f) continue;           // can never rotate into view
    pts[npts++] = {(int16_t)(x * 32767), (int16_t)(y * 32767), (int16_t)(z * 32767)};
  }
}

float charge_fx_shrink_start(int pct) { return timeline(pct).shrink0; }

CfxLayout charge_fx_layout(float t, int pct) {
  const Tl s = timeline(pct);
  CfxLayout L;
  L.total = s.total; L.done = t >= s.total;
  const float sh = sstep(0.f, 1.f, sat((t - s.shrink0) / s.shrinkT));
  const float in = easeOutBack(sat((t - 0.025f) / 0.225f));
  L.pct_scale = jet_lerp(0.82f + 0.18f * in, CFX_END_SCALE, sh);        // 1.0 -> 0.72  ("slightly smaller than the clock digits")
  L.pct_cy = jet_lerp(104.f, CFX_END_CY, sh);
  L.pct_a = sat((t - 0.01f) / 0.10f);
  L.pct_rgb = mixc(WHITE, CFX_END_RGB, sh);
  L.face_a = sstep(0.f, 1.f, sat((t - s.face0) / s.faceT));
  L.ring_a = 1.f - L.face_a;
  const float hit = sat((t - (s.wave0 + 0.275f)) / 0.225f);       // thickness grows as the wave reaches the frame
  L.ring_th = jet_lerp(2.f, 2.f + 2.f * sstep(0, 1, hit), 1.f - L.face_a) ;
  const float f = jet_ease_in_out(sat((t - s.fill0) / s.fillT));
#if CFX_COUNT_UP
  L.pct_shown = (int)(pct * f + 0.5f);   // number climbs together with the ring
#else
  L.pct_shown = pct;                     // default: the real value is on screen from the first frame
#endif
  return L;
}

float cfx_pct_left(float cx, float scale, int number) {
  char d[8]; snprintf(d, sizeof d, "%d", number);
  const int wd = jet_text_width(jet_font_60, d, scale), wp = jet_text_width(jet_font_60, "%", scale * 0.50f);
  return cx - (wd + 2.f * scale + wp) * .5f;
}

void cfx_draw_pct(float cx, float cy, float scale, uint32_t rgb, float alpha, int number) {
  char d[8]; snprintf(d, sizeof d, "%d", number);
  const float sp = 0.50f;                                     // the '%' sign is half the digit height
  const int wd = jet_text_width(jet_font_60, d, scale), wp = jet_text_width(jet_font_60, "%", scale * sp);
  const float gap = 2.f * scale, tot = wd + gap + wp, x0 = cx - tot * .5f;
  jet_text(jet_font_60, d, x0, cy - jet_text_mid(jet_font_60, d) * scale, rgb, alpha, 0, 0, scale);
  const float pm = cy - 0.20f * 60.f * scale;                  // % sits on the upper half of the digits
  jet_text(jet_font_60, "%", x0 + wd + gap, pm - jet_text_mid(jet_font_60, "%") * scale * sp, mixc(0x000000, rgb, 1.f), alpha * 0.85f, 0, 0, scale * sp);
}

void charge_fx_draw(float t, int pct, float ma_disp, float dy) {
  const Tl s = timeline(pct);
  const CfxLayout L = charge_fx_layout(t, pct);
  const float Rw = wave_radius(s, t);
  const float fade = 1.f - sstep(0.f, 1.f, sat((t - (s.shrink0 - 0.075f)) / 0.375f));   // dots dissolve while the number flies up
  const float cyy = CYC + dy;

  // 1. ignition flash at the centre
  {
    const float k = sat((t - s.wave0 + 0.025f) / 0.25f);
    if (k > 0 && k < 1) { jet_glow(CX, cyy, 18.f + 52.f * k, G_MID, 0.55f * (1 - k) * (1 - k)); }
  }

  // 2. dot dome
  if (fade > 0.01f) {
    const float hw_text = 14.f + 0.5f * ((pct >= 100 ? 3 : pct >= 10 ? 2 : 1) * 37.f + 20.f);
    const float rot = -0.25f + 0.13f * t, cr = cosf(rot), sr = sinf(rot), tilt = -0.20f, ct = cosf(tilt), st = sinf(tilt);
    for (int i = 0; i < npts; i++) {
      const float x = pts[i].x * (1.f / 32767), y = pts[i].y * (1.f / 32767), z = pts[i].z * (1.f / 32767);
      const float xr = x * cr + z * sr, zr = -x * sr + z * cr;
      const float yy = y * ct - zr * st, zz = y * st + zr * ct;
      if (zz < 0.06f) continue;
      const float p = CAM / (CAM - R_SPH * zz);
      float sx = R_SPH * xr * p, sy = R_SPH * yy * p;
      const float edge = sat((-sd_frame(sx, sy) - 9.f) / 10.f);       // keep clear of the frame ring
      if (edge <= 0.f) continue;
      const float rho = hypotf(sx, sy), d = Rw - rho;
      float Lw = Rw > -500.f ? wave_L(d) : 0.f;
      if (d < -40.f) Lw = 0.f;
      const float G = d > 0 ? expf(-d / 75.f) : 0.f;                   // afterglow behind the front
      const float Lp = Lw > 0 ? Lw : 0.f, Ln = Lw < 0 ? -Lw : 0.f;
      const float depth = 0.40f + 0.60f * zz;
      float al = (0.12f + 0.45f * G + 0.85f * Lp) * depth * edge * fade;
      // keep the digits readable: dim dots behind the number / current pill
      const float ax = fabsf(sx) - hw_text, ay = fabsf(sy + 1.f) - 49.f;          // box around number + pill
      const float behind = sat(1.f - fmaxf(fmaxf(ax, ay), 0.f) / 12.f);
      al *= 1.f - 0.85f * behind * (1.f - sat((t - s.shrink0) / 0.5f));
      if (al < 0.02f) continue;
      const float push = 1.f + 0.07f * Lp - 0.03f * Ln;
      sx = CX + sx * push; sy = cyy + sy * push;
      float r = 1.65f * (0.55f + 0.45f * zz) * (1.f + 2.0f * Lp - 0.35f * Ln);
      if (r < 0.55f) r = 0.55f;
      const uint32_t col = mixc(mixc(G_DIM, G_MID, 0.25f + 0.75f * sat(G * 1.5f + Lp)), G_HI, sat(Lp * 1.15f - 0.25f));
      if (Lp > 0.28f) jet_glow(sx, sy, r * 3.6f, G_MID, 0.30f * Lp * depth * edge * fade);
      jet_circle(sx, sy, r, col, sat(al));
    }
  }

  // 3. ring: track + wave glint + fill + glowing head
  if (L.ring_a > 0.01f) {
    const float th = L.ring_th, inset = th * .5f;
    const float fillF = jet_ease_in_out(sat((t - s.fill0) / s.fillT)) * pct * 0.01f;
    constexpr int K = 150;                                              // ~5.6 px per segment
    float hx = 0, hy = 0;
    float px, py; ring_point(0.f, inset, px, py);
    for (int k = 1; k <= K; k++) {
      const float sm = (k - 0.5f) / K;
      float x, y; ring_point((float)k / K, inset, x, y);
      float mx, my; ring_point(sm, inset, mx, my);
      const float rho = hypotf(mx - CX, my - 120.f), d = Rw - rho;
      const float glint = Rw > -500.f ? sat(wave_L(d) * 1.2f) : 0.f;   // wave energy passing through the frame
      const float after = d > 0 ? expf(-d / 40.f) * 0.35f : 0.f;
      uint32_t col = mixc(C_TRACK_, G_DIM, sat(after * 1.3f));
      col = mixc(col, G_HI, glint);
      if (sm <= fillF) col = mixc(G_MID, G_HI, fillF < 0.999f ? sat(1.f - (fillF - sm) * 14.f) * 0.7f : 0.f);   // filled part, brighter near the head
      jet_line(px, py + dy, x, y + dy, th, dimc(col, L.ring_a), 1.f);
      px = x; py = y;
    }
    if (fillF > 0.002f && fillF < 0.999f) {
      ring_point(fillF, inset, hx, hy);
      jet_glow(hx, hy + dy, 22.f, G_MID, 0.55f * L.ring_a);
      jet_circle(hx, hy + dy, th * 0.75f + 0.8f, G_HI, L.ring_a);
    }
  }

  // 4. current pill  (fades out before the number flies up)
  {
    const float pa = sat((t - 0.15f) / 0.15f) * (1.f - sat((t - s.shrink0 + 0.025f) / 0.15f));
    if (pa > 0.01f) {
      char b[24]; snprintf(b, sizeof b, "%u мА", (unsigned)(ma_disp + 0.5f));
      const int w = jet_text_width(jet_font_16, b) + 36;
      const float x0 = 120.f - w * .5f, y0 = 142.f + 6.f * (1.f - sat((t - 0.15f) / 0.15f)) + dy, h = 26.f;
      jet_rrect(x0, y0, x0 + w, y0 + h, h * .5f, dimc(0x1F6B3A, pa), 1.f);
      jet_rrect(x0 + 1, y0 + 1, x0 + w - 1, y0 + h - 1, h * .5f - 1, 0x000000, 1.f);
      bolt(x0 + 14.f, y0 + h * .5f, 1.0f, G_MID, pa);
      jet_text(jet_font_16, b, x0 + 26.f, y0 + h * .5f - jet_text_mid(jet_font_16, b), G_MID, pa, 0, 0, 1.f);
    }
  }

  // 5. the percent (counts up with the ring, then shrinks to the top of the face)
  cfx_draw_pct(120.f, L.pct_cy + dy, L.pct_scale, L.pct_rgb, L.pct_a, L.pct_shown);
}

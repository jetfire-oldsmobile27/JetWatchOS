// fx_common.h — shared look of the "dot-orb / glow" screens (charge, noise meter, speedometer).
// Header-only, uses only jet_* primitives.  Palette, easing, frame path, dot dome.
#pragma once
#include <stdint.h>
#include <math.h>
#ifdef HOSTSIM
#include "hostsim/mock_jet.h"
#else
#include "gfx/jet.h"
#include "gfx/jet_fonts.h"
// В fast нет отдельного 80px шрифта: используем 60px (герой-число 60px).
static const JetFont &jet_font_80 = jet_font_60;
#endif

namespace fx {

// ------------------------------------------------------------------ accents
struct Accent { uint32_t dim, mid, hi; };
constexpr Accent GREEN  = {0x1B8A47, 0x34C759, 0xC9FFDD};   // charge
constexpr Accent YELLOW = {0x8F7400, 0xFFD60A, 0xFFF4B8};   // noise meter
constexpr Accent CYAN   = {0x0E6E8C, 0x32D2FF, 0xD4F6FF};   // speedometer
constexpr Accent ORANGE = {0x9A4B00, 0xFF8A1F, 0xFFD6AE};   // alarm (system accent)
constexpr uint32_t AMBER = 0xFF9F0A, RED = 0xFF453A, TRACK = 0x2A2C30, GRAY = 0x8E8E93, GRAY_D = 0x5A5C61, WHITE = 0xFFFFFF;

// ------------------------------------------------------------------ math / colour
inline float sat(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
inline float sstep(float a, float b, float v) { float x = sat((v - a) / (b - a)); return x * x * (3 - 2 * x); }
inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
inline float easeOutBack(float x) { x = sat(x); const float c1 = 1.4f, c3 = c1 + 1; float u = x - 1; return 1 + c3 * u * u * u + c1 * u * u; }
inline uint32_t mixc(uint32_t a, uint32_t b, float t) {
  t = sat(t);
  int ar = (a >> 16) & 255, ag = (a >> 8) & 255, ab = a & 255, br = (b >> 16) & 255, bg = (b >> 8) & 255, bb = b & 255;
  return ((uint32_t)(ar + (br - ar) * t) << 16) | ((uint32_t)(ag + (bg - ag) * t) << 8) | (uint32_t)(ab + (bb - ab) * t);
}
// On a black background "fade" == scale the colour. Use this instead of alpha for anything that overlaps itself.
inline uint32_t dimc(uint32_t c, float k) { return mixc(0x000000, c, k); }

// ------------------------------------------------------------------ frame (rounded rect, same as the watch face)
constexpr float FR_X0 = 6.f, FR_Y0 = 6.f, FR_X1 = 233.f, FR_Y1 = 233.f, FR_R = 34.f, CX = 120.f, CY = 120.f;

inline float sd_frame(float sx, float sy) {          // sx,sy relative to the screen centre; <0 inside
  const float qx = fabsf(sx) - (113.5f - FR_R), qy = fabsf(sy) - (113.5f - FR_R);
  return hypotf(fmaxf(qx, 0), fmaxf(qy, 0)) + fminf(fmaxf(qx, qy), 0) - FR_R;
}
// point on the frame path, s = 0..1 clockwise from top-middle; `inset` moves the path inwards (px)
inline void ring_point(float s, float inset, float &x, float &y) {
  const float x0 = FR_X0 + inset, y0 = FR_Y0 + inset, x1 = FR_X1 - inset, y1 = FR_Y1 - inset, r = FR_R - inset;
  const float xm = (x0 + x1) * .5f, ha = (x1 - x0) * .5f - r, hb = (x1 - x0) - 2 * r, v = (y1 - y0) - 2 * r, ar = 1.5707963f * r;
  const float len[9] = {ha, ar, v, ar, hb, ar, v, ar, ha};
  float tot = 0; for (float l : len) tot += l;
  float d = (s - floorf(s)) * tot; int k = 0;
  while (k < 8 && d > len[k]) { d -= len[k]; k++; }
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
// Draw the frame as K opaque round-capped segments; colour(sm) gives the colour of the segment at path position sm.
template <class ColorFn> inline void ring_draw(float th, float dy, ColorFn colour, int K = 150) {
  const float inset = th * .5f; float px, py; ring_point(0.f, inset, px, py);
  for (int k = 1; k <= K; k++) {
    float x, y; ring_point((float)k / K, inset, x, y);
    jet_line(px, py + dy, x, y + dy, th, colour((k - 0.5f) / K), 1.f);
    px = x; py = y;
  }
}

// ------------------------------------------------------------------ dot dome (points on a sphere seen from the front)
constexpr int DOME_N = 3600, DOME_MAX = 2300;
constexpr float DOME_R = 150.f, DOME_CAM = 560.f;
struct DomePt { int16_t x, y, z; };
inline DomePt g_dome[DOME_MAX]; inline int g_dome_n = 0;
inline void dome_init() {
  g_dome_n = 0;
  for (int i = 0; i < DOME_N && g_dome_n < DOME_MAX; i++) {
    const float z = 1.f - 2.f * (i + .5f) / DOME_N, r = sqrtf(1 - z * z), ph = i * 2.3999632f;
    const float x = r * cosf(ph), y = r * sinf(ph);
    if (z < -0.55f || fabsf(y) > 0.80f) continue;
    g_dome[g_dome_n++] = {(int16_t)(x * 32767), (int16_t)(y * 32767), (int16_t)(z * 32767)};
  }
}
// calls f(sx, sy, zz, edge, xr, idx) for every visible dot; sx/sy px relative to the screen centre, zz depth 0..1, edge 0..1 frame fade, xr rotated x (-1..1), idx stable dot id
template <class F> inline void dome_each(float rot, float tilt, F &&f) {
  const float cr = cosf(rot), sr = sinf(rot), ct = cosf(tilt), st = sinf(tilt);
  for (int i = 0; i < g_dome_n; i++) {
    const float x = g_dome[i].x * (1.f / 32767), y = g_dome[i].y * (1.f / 32767), z = g_dome[i].z * (1.f / 32767);
    const float xr = x * cr + z * sr, zr = -x * sr + z * cr, yy = y * ct - zr * st, zz = y * st + zr * ct;
    if (zz < 0.06f) continue;
    const float p = DOME_CAM / (DOME_CAM - DOME_R * zz), sx = DOME_R * xr * p, sy = DOME_R * yy * p;
    const float edge = sat((-sd_frame(sx, sy) - 9.f) / 10.f);
    if (edge <= 0.f) continue;
    f(sx, sy, zz, edge, xr, i);
  }
}
inline void bolt(float x, float y, float s, uint32_t rgb, float a) {
  jet_triangle(x + 1.5f * s, y - 6 * s, x - 3 * s, y + 1 * s, x + .5f * s, y + 1 * s, rgb, a);
  jet_triangle(x - .5f * s, y - 1 * s, x + 3 * s, y - 1 * s, x - 1.5f * s, y + 6 * s, rgb, a);
}
// text helper: vertically centred at cy, align 0 = left at x, 1 = centred at x
inline void text_c(const JetFont &f, const char *s, float x, float cy, uint32_t rgb, float a = 1.f, int align = 1, float scale = 1.f) {
  jet_text(f, s, x, cy - jet_text_mid(f, s) * scale, rgb, a, align, 0, scale);
}
}  // namespace fx

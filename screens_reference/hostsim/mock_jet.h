// mock_jet.h — host stand-in for the subset of src/gfx/jet.h used by charge_fx.
// Same signatures as the real engine; AA analytic coverage; float RGB framebuffer.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <vector>
#include <string>
#define JET_W 240
#define JET_H 240
struct JetFont { int px; };
static JetFont jet_font_80{80}, jet_font_60{60}, jet_font_40{40}, jet_font_24{24}, jet_font_16{16}, jet_font_12{12};
static float FB[JET_H][JET_W][3];
struct TextCall { std::string s; float x, y, a, scale; int px, align; uint32_t rgb; };
static std::vector<TextCall> TEXTS;

static long N_PX = 0, N_CALL[8] = {0};   // stats: px blended, calls per primitive (circle,line,tri,glow,text,rrect)
static inline void px_blend(int x, int y, uint32_t rgb, float a) {
  if (x < 0 || y < 0 || x >= JET_W || y >= JET_H || a <= 0) return;
  N_PX++;
  if (a > 1) a = 1;
  const float c[3] = {((rgb >> 16) & 255) / 255.f, ((rgb >> 8) & 255) / 255.f, (rgb & 255) / 255.f};
  for (int k = 0; k < 3; k++) FB[y][x][k] += (c[k] - FB[y][x][k]) * a;
}
static inline float clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }
void jet_clear(int x0, int y0, int x1, int y1, uint32_t rgb = 0) {
  for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) { FB[y][x][0] = ((rgb >> 16) & 255) / 255.f; FB[y][x][1] = ((rgb >> 8) & 255) / 255.f; FB[y][x][2] = (rgb & 255) / 255.f; }
}
void jet_circle(float cx, float cy, float r, uint32_t rgb, float alpha = 1) {
  N_CALL[0]++;
  for (int y = (int)floorf(cy - r - 1); y <= (int)ceilf(cy + r + 1); y++)
    for (int x = (int)floorf(cx - r - 1); x <= (int)ceilf(cx + r + 1); x++) {
      float d = hypotf(x + .5f - cx, y + .5f - cy);
      px_blend(x, y, rgb, clampf(r + .5f - d, 0, 1) * alpha);
    }
}
void jet_line(float x0, float y0, float x1, float y1, float w, uint32_t rgb, float alpha = 1) {
  N_CALL[1]++;
  float minx = fminf(x0, x1) - w, maxx = fmaxf(x0, x1) + w, miny = fminf(y0, y1) - w, maxy = fmaxf(y0, y1) + w;
  float dx = x1 - x0, dy = y1 - y0, l2 = dx * dx + dy * dy;
  for (int y = (int)floorf(miny); y <= (int)ceilf(maxy); y++)
    for (int x = (int)floorf(minx); x <= (int)ceilf(maxx); x++) {
      float px = x + .5f - x0, py = y + .5f - y0;
      float t = l2 > 0 ? clampf((px * dx + py * dy) / l2, 0, 1) : 0;
      float d = hypotf(px - t * dx, py - t * dy);
      px_blend(x, y, rgb, clampf(w * .5f + .5f - d, 0, 1) * alpha);
    }
}
void jet_triangle(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t rgb, float alpha = 1) {
  float minx = fminf(x0, fminf(x1, x2)) - 1, maxx = fmaxf(x0, fmaxf(x1, x2)) + 1, miny = fminf(y0, fminf(y1, y2)) - 1, maxy = fmaxf(y0, fmaxf(y1, y2)) + 1;
  auto edge = [](float ax, float ay, float bx, float by, float px, float py) {
    float ex = bx - ax, ey = by - ay; float l = hypotf(ex, ey); return ((px - ax) * ey - (py - ay) * ex) / (l > 0 ? l : 1); };
  float s = ((x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0)) < 0 ? -1 : 1;
  for (int y = (int)floorf(miny); y <= (int)ceilf(maxy); y++)
    for (int x = (int)floorf(minx); x <= (int)ceilf(maxx); x++) {
      float px = x + .5f, py = y + .5f;
      float d = fminf(fminf(-s * edge(x0, y0, x1, y1, px, py), -s * edge(x1, y1, x2, y2, px, py)), -s * edge(x2, y2, x0, y0, px, py));
      px_blend(x, y, rgb, clampf(d + .5f, 0, 1) * alpha);
    }
}
// NEW primitive proposed for src/gfx/jet_draw.cpp: soft radial glow, kernel (1-d²/r²)², "screen"-style on black == alpha blend
void jet_glow(float cx, float cy, float r, uint32_t rgb, float alpha = 1) {
  N_CALL[3]++;
  for (int y = (int)floorf(cy - r); y <= (int)ceilf(cy + r); y++)
    for (int x = (int)floorf(cx - r); x <= (int)ceilf(cx + r); x++) {
      float dx = x + .5f - cx, dy = y + .5f - cy, q = (dx * dx + dy * dy) / (r * r);
      if (q >= 1) continue;
      float k = (1 - q); px_blend(x, y, rgb, k * k * alpha);
    }
}
void jet_text(const JetFont &f, const char *s, float x, float y, uint32_t rgb, float alpha = 1, int align = 0, int32_t bg = -1, float scale = 1) {
  N_CALL[4]++; TEXTS.push_back({s, x, y, alpha, scale, f.px, align, rgb});
}
// Montserrat-bold-ish metrics for layout tests only (real values come from the JetFont masks)
int jet_text_width(const JetFont &f, const char *s, float scale = 1) {
  float w = 0; for (const char *p = s; *p; p++) w += (*p == '%' ? 0.86f : *p == ':' ? 0.30f : *p == ' ' ? 0.3f : (*p & 0x80) ? 0.62f : 0.64f) * f.px; return (int)(w * scale);
}
float jet_text_mid(const JetFont &f, const char *s) { return f.px * 0.36f; }
static inline float jet_clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static inline float jet_lerp(float a, float b, float t) { return a + (b - a) * t; }
float jet_ease_out(float t) { t = jet_clamp01(t); return 1 - (1 - t) * (1 - t) * (1 - t); }
float jet_ease_in_out(float t) { t = jet_clamp01(t); return t * t * (3 - 2 * t); }
void jet_rrect(float x0, float y0, float x1, float y1, float r, uint32_t rgb, float alpha = 1) {
  N_CALL[5]++;
  float cx = (x0 + x1) * .5f, cy = (y0 + y1) * .5f, hx = (x1 - x0) * .5f - r, hy = (y1 - y0) * .5f - r;
  for (int y = (int)floorf(y0 - 1); y <= (int)ceilf(y1 + 1); y++)
    for (int x = (int)floorf(x0 - 1); x <= (int)ceilf(x1 + 1); x++) {
      float qx = fabsf(x + .5f - cx) - hx, qy = fabsf(y + .5f - cy) - hy;
      float d = hypotf(fmaxf(qx, 0), fmaxf(qy, 0)) + fminf(fmaxf(qx, qy), 0) - r;
      px_blend(x, y, rgb, clampf(.5f - d, 0, 1) * alpha);
    }
}

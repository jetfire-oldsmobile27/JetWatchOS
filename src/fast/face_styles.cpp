// face_styles.cpp — 240x240 adaptations of PopkaStudio's twenty PopkaWatch faces.
//
// No bitmap assets: every face is built from the Jet primitives and the small
// data snapshot passed by main_fast.cpp.  The original PopkaWatch faces live in
// PopkaStudio/studio/youtube/popkawatch/project.json and studio/web/js/state.js;
// these lookalikes keep their names, colours and composition ideas, but use
// JetWatchOS fonts and the battery/time implementation of this firmware.
#include "face_styles.h"

#include "gfx/jet.h"
#include "gfx/jet_fonts.h"
#include "fx_common.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

namespace facealt {
namespace {

constexpr float TAU = 6.28318530718f;

// Colours from the PopkaWatch presets (key colours, not every shade).
constexpr uint32_t W = 0xFFFFFF, CREAM = 0xFFF8EE, DIM = 0x8F8F8F, DIM2 = 0x8D8A84;
constexpr uint32_t TRACK = 0x262626, TILE = 0x191919, TILE2 = 0x161616;
constexpr uint32_t GREEN = 0x6DD58C, RED = 0xFF453A, YELLOW = 0xFFD60A;
constexpr uint32_t CYAN = 0x19E6FF, MAGENTA = 0xFF2D95, CY_BAT = 0xF7EF2A;
constexpr uint32_t TM_GREEN = 0x39FF7A, TM_DIM = 0x1FAE52;
constexpr uint32_t NN_PINK = 0xFF4FA3, NN_YELLOW = 0xFFD84A, NN_CYAN = 0x35E0FF, NN_GREEN = 0x7CFF9B;

const char *const WD[7] = {"ВС", "ПН", "ВТ", "СР", "ЧТ", "ПТ", "СБ"};
const char *const MON_L[12] = {"янв", "фев", "мар", "апр", "мая", "июн",
                               "июл", "авг", "сен", "окт", "ноя", "дек"};
const char *const MON_U[12] = {"ЯНВ", "ФЕВ", "МАР", "АПР", "МАЙ", "ИЮН",
                               "ИЮЛ", "АВГ", "СЕН", "ОКТ", "НОЯ", "ДЕК"};

const char *const WX_TEMP = "--°";
const char *const WX_WORD = "—";

const char *const NAMES[COUNT] = {
    "Косая черта", "Шесть квадратов", "Полоски по краю", "Катушка", "Холм",
    "Кольцо суток", "Восход", "Стрелки", "Созвездия", "Орбиты", "Капсулы",
    "Виджеты", "Шкала", "Месяц", "Киберпанк", "Терминал", "Точки и глифы",
    "Неон", "Пиксели", "Контур"};

// ------------------------------------------------------------------ 5x7 dot glyphs

const char *const DIG[10][7] = {
    {".###.", "#...#", "#..##", "#.#.#", "##..#", "#...#", ".###."},
    {"..#..", ".##..", "..#..", "..#..", "..#..", "..#..", ".###."},
    {".###.", "#...#", "....#", "...#.", "..#..", ".#...", "#####"},
    {"####.", "....#", "....#", ".###.", "....#", "....#", "####."},
    {"...#.", "..##.", ".#.#.", "#..#.", "#####", "...#.", "...#."},
    {"#####", "#....", "####.", "....#", "....#", "#...#", ".###."},
    {"..##.", ".#...", "#....", "####.", "#...#", "#...#", ".###."},
    {"#####", "....#", "...#.", "..#..", ".#...", ".#...", ".#..."},
    {".###.", "#...#", "#...#", ".###.", "#...#", "#...#", ".###."},
    {".###.", "#...#", "#...#", ".####", "....#", "...#.", ".##.."}};
const char *const COLON[7] = {".", ".", "#", ".", "#", ".", "."};

int glyph_w(char c) { return c == ':' ? 1 : 5; }
const char *const *glyph_rows(char c) {
  if (c >= '0' && c <= '9') return DIG[c - '0'];
  if (c == ':') return COLON;
  return nullptr;
}

float dot_text_w(const char *s, float cw, float gap) {
  float w = 0;
  for (const char *p = s; *p; p++) {
    const int gw = glyph_w(*p);
    if (w > 0) w += gap;
    w += gw * cw;
  }
  return w;
}

// Draws a string as dots/squares.  cw/ch are one grid cell; square draws
// filled cells (Pixels), tall draws narrow vertical capsules (the tall-dot
// faces), otherwise round dots.  href makes the dots' constellation links.
void dot_text(const char *s, float x, float y, float cw, float ch, float gap,
              uint32_t rgb, float alpha, int mode, bool links = false) {
  const float w = dot_text_w(s, cw, gap);
  float px = x;
  if (links) {
    // faint links between neighbouring filled cells
    float cx2 = px;
    const char *q = s;
    while (*q) {
      const char *const *rows = glyph_rows(*q);
      if (rows) {
        for (int r = 0; r < 7; r++) {
          for (int c = 0; c < glyph_w(*q); c++) {
            if (rows[r][c] != '#') continue;
            const float ax = cx2 + (c + 0.5f) * cw, ay = y + (r + 0.5f) * ch;
            if (c + 1 < glyph_w(*q) && rows[r][c + 1] == '#')
              jet_line(ax, ay, ax + cw, ay, 0.7f, fx::dimc(rgb, alpha * 0.25f), 1.f);
            if (r + 1 < 7 && rows[r + 1][c] == '#')
              jet_line(ax, ay, ax, ay + ch, 0.7f, fx::dimc(rgb, alpha * 0.25f), 1.f);
          }
        }
      }
      if (*q && q[1]) cx2 += glyph_w(*q) * cw + gap;
      q++;
    }
  }
  for (const char *p = s; *p; p++) {
    const char *const *rows = glyph_rows(*p);
    if (rows) {
      for (int r = 0; r < 7; r++)
        for (int c = 0; c < glyph_w(*p); c++) {
          if (rows[r][c] != '#') continue;
          const float cx = px + (c + 0.5f) * cw, cy = y + (r + 0.5f) * ch;
          if (mode == 1) jet_rrect(cx - cw * 0.34f, cy - ch * 0.34f,
                                   cx + cw * 0.34f, cy + ch * 0.34f, 0.4f, rgb, alpha);
          else if (mode == 2) jet_rrect(cx - cw * 0.23f, cy - ch * 0.37f, cx + cw * 0.23f, cy + ch * 0.37f,
                                        cw * 0.2f, rgb, alpha);
          else jet_circle(cx, cy, cw * 0.30f, rgb, alpha);
        }
    }
    px += glyph_w(*p) * cw;
    if (p[1]) px += gap;
  }
  (void)w;
}

void dot_text_c(const char *s, float cx, float y, float cw, float ch, float gap,
                uint32_t rgb, float alpha, int mode, bool links = false) {
  const float w = dot_text_w(s, cw, gap);
  dot_text(s, cx - w * 0.5f, y, cw, ch, gap, rgb, alpha, mode, links);
}

// ------------------------------------------------------------------ common data helpers

void time_s(char *b, size_t n, const Data &d) { snprintf(b, n, "%02d:%02d", d.hour, d.minute); }
void date_s(char *b, size_t n, const Data &d) { snprintf(b, n, "%s %02d.%02d", WD[d.wday % 7], d.mday, d.mon + 1); }
void date_words_s(char *b, size_t n, const Data &d) { snprintf(b, n, "%02d %s", d.mday, MON_U[d.mon % 12]); }
void date_long_s(char *b, size_t n, const Data &d) {
  snprintf(b, n, "%s, %d %s", WD[d.wday % 7], d.mday, MON_L[d.mon % 12]);
}
void batt_s(char *b, size_t n, const Data &d) {
  if (!d.batt_known) { snprintf(b, n, "--"); return; }
  snprintf(b, n, "%u", (unsigned)d.pct);
}
uint32_t batt_col(const Data &d, uint32_t normal = W) {
  if (!d.batt_known) return 0x5A5A5E;
  if (d.charging) return GREEN;
  if (d.pct <= 10) return RED;
  if (d.pct <= 20) return YELLOW;
  return normal;
}
float batt_f(const Data &d) { return d.batt_known ? d.pct / 100.f : 0.f; }
uint32_t dev_track() { return 0x262626; }

void batt_bar(float x0, float y, float x1, float h, const Data &d, uint32_t normal, float a) {
  const float k = batt_f(d);
  jet_rrect(x0, y, x1, y + h, h * 0.5f, dev_track(), a);
  if (k > 0.002f) {
    const float fw = (x1 - x0 - 2.f) * k;
    if (fw > 0.6f) jet_rrect(x0 + 1.f, y + 1.f, x0 + 1.f + fw, y + h - 1.f, (h - 2.f) * 0.5f, batt_col(d, normal), a);
  }
}

void cloud(float cx, float cy, float s, uint32_t rgb, float a) {
  jet_circle(cx - s * 0.55f, cy + s * 0.14f, s * 0.45f, rgb, a);
  jet_circle(cx, cy - s * 0.08f, s * 0.58f, rgb, a);
  jet_circle(cx + s * 0.55f, cy + s * 0.12f, s * 0.40f, rgb, a);
  jet_rrect(cx - s * 0.95f, cy + s * 0.12f, cx + s * 0.95f, cy + s * 0.55f, s * 0.22f, rgb, a);
}

void weather_row(float x, float y, uint32_t rgb, float a) {
  cloud(x + 7.f, y, 6.5f, rgb, a * 0.75f);
  jet_text(jet_font_16, WX_TEMP, x + 19.f, y - 8.f, rgb, a, 0, -1);
}

void weather_stack(float cx, float y, uint32_t rgb, float a) {
  cloud(cx, y, 11.f, rgb, a * 0.75f);
  jet_text(jet_font_16, WX_TEMP, cx, y + 20.f, rgb, a, 1, -1);
  jet_text(jet_font_12, WX_WORD, cx, y + 39.f, rgb, a * 0.75f, 1, -1);
}

void text_c(const JetFont &f, const char *s, float cx, float cy, uint32_t rgb, float a) {
  jet_text(f, s, cx, cy - jet_text_mid(f, s), rgb, a, 1, -1);
}

void hand(float cx, float cy, float ang, float len, float w, uint32_t rgb, float a) {
  const float x = cx + sinf(ang) * len, y = cy - cosf(ang) * len;
  jet_line(cx, cy, x, y, w, rgb, a);
  jet_circle(x, y, w * 0.5f, rgb, a);
}

void arc_lines(float cx, float cy, float r, float a0, float a1, float th, uint32_t rgb, float a) {
  // jet_arc scans the whole circle's bounding box for every call.  A day ring
  // is seven short arcs, so seven of those scans dominated the face's frame
  // time.  Short round-capped line segments draw the same ring for a fraction
  // of the cost.
  const int N = 8;
  float px = cx + sinf(a0) * r, py = cy - cosf(a0) * r;
  for (int k = 1; k <= N; k++) {
    const float an = a0 + (a1 - a0) * k / N;
    const float x = cx + sinf(an) * r, y = cy - cosf(an) * r;
    jet_line(px, py, x, y, th, rgb, a);
    px = x; py = y;
  }
}

void arrow_hand(float cx, float cy, float ang, float len, float w, uint32_t rgb, float a) {
  const float ux = sinf(ang), uy = -cosf(ang), nx = -uy, ny = ux;
  const float ex = cx + ux * len, ey = cy + uy * len;
  const float bx = ex - ux * 13.f, by = ey - uy * 13.f;
  jet_line(cx, cy, bx, by, w, rgb, a);
  jet_triangle(ex, ey, bx + nx * 5.5f, by + ny * 5.5f, bx - nx * 5.5f, by - ny * 5.5f, rgb, a);
}

int days_in_month(int year, int mon) {
  static const uint8_t dm[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (mon == 1 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0)) return 29;
  return dm[mon % 12];
}

uint32_t hash32(uint32_t x) {
  x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16; return x;
}

// ------------------------------------------------------------------ 1. Slash

void f_slash(const Data &d, float a, float dy) {
  char hm[8], b[24];
  const int h = d.hour, m = d.minute;
  char hh[4], mm[4];
  snprintf(hh, sizeof hh, "%02d", h); snprintf(mm, sizeof mm, "%02d", m);
  time_s(hm, sizeof hm, d);
  date_s(b, sizeof b, d);
  // the slanted stroke is also the battery strip
  const float x0 = 74, y0 = 198 + dy, x1 = 170, y1 = 42 + dy;
  jet_line(x0, y0, x1, y1, 5.0f, 0x2A2A2A, a);
  const float k = batt_f(d);
  if (k > 0.01f) {
    jet_line(x0, y0, x0 + (x1 - x0) * k, y0 + (y1 - y0) * k, 4.0f, batt_col(d, W), a);
  }
  jet_circle(x0, y0, 4.0f, RED, a);
  dot_text_c(hh, 62, 38 + dy, 6.0f, 6.0f, 1.6f, W, a, 0);
  dot_text_c(mm, 180, 148 + dy, 6.0f, 6.0f, 1.6f, W, a, 0);
  weather_row(166, 30 + dy, W, a);
  jet_text(jet_font_16, b, 14, 180 + dy, DIM, a, 0, -1);
  char bp[8]; batt_s(bp, sizeof bp, d);
  char bs[12]; snprintf(bs, sizeof bs, "%s%%", bp);
  jet_text(jet_font_16, bs, 210, 204 + dy, batt_col(d, DIM), a, 2, -1);
}

// ------------------------------------------------------------------ 2. Six squares

void tile(float x0, float y0, float x1, float y1, float dy, float a, uint32_t bg, uint32_t edge) {
  jet_rrect(x0, y0 + dy, x1, y1 + dy, 14.f, edge, a);
  jet_rrect(x0 + 1.5f, y0 + 1.5f + dy, x1 - 1.5f, y1 - 1.5f + dy, 12.5f, bg, a);
}

void f_squares(const Data &d, float a, float dy) {
  const float x0 = 8, x1 = 116, x2 = 124, x3 = 232;
  const float y0 = 8, y1 = 76, y2 = 80, y3 = 148, y4 = 152, y5 = 220;
  char hh[4], mm[4], bs[12], b[24];
  snprintf(hh, sizeof hh, "%02d", d.hour); snprintf(mm, sizeof mm, "%02d", d.minute);
  batt_s(bs, sizeof bs, d); char bp[16]; snprintf(bp, sizeof bp, "%s%%", bs);
  date_s(b, sizeof b, d);
  tile(x0, y0, x1, y1, dy, a, TILE2, 0x2B2B2B);
  tile(x2, y0, x3, y1, dy, a, TILE2, 0x2B2B2B);
  tile(x0, y2, x1, y3, dy, a, TILE2, 0x2B2B2B);
  tile(x2, y2, x3, y3, dy, a, TILE2, 0x2B2B2B);
  tile(x0, y4, x1, y5, dy, a, TILE2, 0x2B2B2B);
  tile(x2, y4, x3, y5, dy, a, TILE2, 0x2B2B2B);
  text_c(jet_font_40, hh, 62, 42 + dy, W, a);
  text_c(jet_font_40, mm, 178, 42 + dy, W, a);
  weather_stack(62, 101 + dy, W, a);
  text_c(jet_font_24, WD[d.wday % 7], 178, 100 + dy, W, a);
  text_c(jet_font_16, b, 62, 170 + dy, DIM, a);
  text_c(jet_font_24, bp, 178, 172 + dy, batt_col(d, W), a);
  batt_bar(x0 + 18, y4 + 56 + dy, x1 - 18, 5, d, W, a);
}

// ------------------------------------------------------------------ 3. Edge strips

void f_edge(const Data &d, float a, float dy) {
  char hm[8], b[24];
  time_s(hm, sizeof hm, d); date_s(b, sizeof b, d);
  jet_rrect(8, 8 + dy, 231, 231 + dy, 30, 0x232326, a);
  jet_rrect(11, 11 + dy, 228, 228 + dy, 27, 0, a);
  // 24 hour ticks along the top
  for (int i = 0; i < 24; i++) {
    const float x = 52 + i * 6.0f;
    const bool cur = i == d.hour;
    jet_circle(x, 20 + dy, cur ? 2.2f : 1.1f, cur ? 0xFF7A1A : 0x3A3A3D, a);
  }
  // battery along the left edge
  jet_rrect(17, 70 + dy, 23, 180 + dy, 3, 0x262626, a);
  const float k = batt_f(d);
  if (k > 0) jet_rrect(18, 70 + 110 * (1 - k) + dy, 22, 180 + dy, 2, batt_col(d, W), a);
  // week around the bottom
  for (int i = 0; i < 7; i++) {
    const float x = 76 + i * 15.0f;
    const bool cur = i == d.wday;
    jet_rrect(x, 220 + dy, x + 9, 224 + dy, 2, cur ? 0xFF7A1A : 0x3A3A3D, a);
  }
  jet_text(jet_font_60, hm, 120, 76 + dy, W, a, 1, -1);
  text_c(jet_font_16, b, 120, 48 + dy, DIM, a);
  weather_row(88, 180 + dy, DIM, a);
}

// ------------------------------------------------------------------ 4. Coil

void f_coil(const Data &d, float a, float dy) {
  char hm[8], b[24], bs[12];
  time_s(hm, sizeof hm, d); date_s(b, sizeof b, d); batt_s(bs, sizeof bs, d);
  char bp[16]; snprintf(bp, sizeof bp, "%s%%", bs);
  const float cx = 76, cy = 120 + dy;
  jet_ring(cx, cy, 67, 3, batt_f(d), batt_col(d, W), 0x242424, a);
  for (int i = 0; i < 150; i++) {
    const float t = i / 149.f;
    const float ang = t * TAU * 3.3f;
    const float r = 17.f + 45.f * t;
    const float x = cx + cosf(ang) * r, y = cy + sinf(ang) * r;
    const uint32_t col = i > 140 ? (i > 145 ? RED : W) : (i % 5 == 0 ? 0x666666 : 0xD8D8D8);
    jet_circle(x, y, i > 130 ? 1.6f : 1.25f, col, a);
  }
  jet_glow(cx, cy, 30.f, 0xFFFFFF, 0.05f);
  jet_text(jet_font_24, hm, 180, 54 + dy, W, a, 1, -1);
  text_c(jet_font_12, b, 180, 88 + dy, DIM, a);
  cloud(166, 120 + dy, 7.f, W, a * 0.75f);
  jet_text(jet_font_16, WX_TEMP, 180, 130 + dy, W, a, 0, -1);
  text_c(jet_font_16, bp, 180, 162 + dy, batt_col(d, DIM), a);
  jet_text(jet_font_12, WD[d.wday % 7], 180, 190 + dy, DIM, a, 1, -1);
}

// ------------------------------------------------------------------ 5. Hill

void f_hill(const Data &d, float a, float dy) {
  char hm[8], b[24], bs[12];
  time_s(hm, sizeof hm, d); date_s(b, sizeof b, d); batt_s(bs, sizeof bs, d);
  char bp[16]; snprintf(bp, sizeof bp, "%s%%", bs);
  // a hill of dots; the current hour is a brighter dot on its ridge
  const float base = 222 + dy;
  for (int x = 16; x <= 224; x += 5) {
    const float t = (x - 120) / 105.f;
    const float h = 54.f * expf(-t * t * 2.6f) + 9.f * expf(-((x - 48) / 34.f) * ((x - 48) / 34.f));
    for (float y = base - h; y <= base; y += 5) {
      const bool lit = (int)(x / 5) % 6 == 0;
      jet_circle((float)x, y, 1.15f, lit ? 0x9A9A9A : 0x3A3A3A, a);
    }
  }
  const float hx = 16 + (224 - 16) * (d.hour / 24.f);
  jet_circle(hx, base - 10, 3.0f, 0xFF7A1A, a);
  jet_text(jet_font_60, hm, 120, 38 + dy, W, a, 1, -1);
  jet_text(jet_font_16, b, 14, 16 + dy, DIM, a, 0, -1);
  weather_row(182, 24 + dy, W, a);
  jet_text(jet_font_12, bp, 210, 14 + dy, batt_col(d, DIM), a, 2, -1);
}

// ------------------------------------------------------------------ 6. Day ring

void f_dayring(const Data &d, float a, float dy) {
  const float cx = 120, cy = 118 + dy, r = 100;
  for (int i = 0; i < 7; i++) {
    const float a0 = i * TAU / 7.f + 0.055f, a1 = (i + 1) * TAU / 7.f - 0.055f;
    const bool cur = i == d.wday;
    arc_lines(cx, cy, r, a0, a1, cur ? 3.2f : 1.7f, cur ? 0xFF7A1A : 0x3A3A3D, a);
  }
  char hm[8], b[24], bs[12];
  time_s(hm, sizeof hm, d); date_s(b, sizeof b, d); batt_s(bs, sizeof bs, d);
  char bp[16]; snprintf(bp, sizeof bp, "%s%%", bs);
  dot_text_c(hm, 120, 82 + dy, 4.6f, 8.0f, 0.8f, W, a, 2);
  text_c(jet_font_16, b, 120, 156 + dy, DIM, a);
  weather_row(96, 180 + dy, DIM, a);
  jet_text(jet_font_16, bp, 210, 198 + dy, batt_col(d, W), a, 2, -1);
  // small weekday ticks around the glass (current one is already the bright arc)
  for (int i = 0; i < 7; i++) {
    const float ang = (i + 0.5f) * TAU / 7.f;
    const float x = cx + sinf(ang) * 86, y = cy - cosf(ang) * 86;
    if (i == d.wday) jet_circle(x, y, 2.4f, W, a);
  }
}

// ------------------------------------------------------------------ 7. Sunrise

void f_sunrise(const Data &d, float a, float dy) {
  char hm[8], b[24];
  time_s(hm, sizeof hm, d); date_s(b, sizeof b, d);
  // lower half of a planet below the horizon
  jet_clip(0, 158 + dy, 239, 239);
  jet_circle(120, 170 + dy, 82, 0x202020, a);
  jet_circle(120, 170 + dy, 82, 0x2B2B2B, a * 0.35f);
  jet_clip_clear();
  // horizon line, battery fill and the sun as its head
  const float x0 = 38, x1 = 202, y = 158 + dy;
  jet_line(x0, y, x1, y, 2.0f, 0x2A2A2A, a);
  const float k = batt_f(d);
  const float hx = x0 + (x1 - x0) * k;
  if (k > 0.01f) jet_line(x0, y, hx, y, 2.2f, batt_col(d, W), a);
  jet_circle(hx, y, 7.0f, batt_col(d, W), a);
  jet_glow(hx, y, 25, batt_col(d, W), 0.14f);
  jet_text(jet_font_60, hm, 120, 58 + dy, W, a, 1, -1);
  jet_text(jet_font_16, b, 16, 16 + dy, DIM, a, 0, -1);
  weather_row(182, 24 + dy, W, a);
  char bs[12]; batt_s(bs, sizeof bs, d); char bp[16]; snprintf(bp, sizeof bp, "%s%%", bs);
  text_c(jet_font_16, bp, 120, 204 + dy, DIM, a);
}

// ------------------------------------------------------------------ 8. Field of arrows

void f_arrows(const Data &d, float a, float dy) {
  const float cx = 120, cy = 118 + dy;
  // a field of small arrows pointing toward the dial
  for (int gy = 0; gy < 5; gy++)
    for (int gx = 0; gx < 5; gx++) {
      if (gx == 2 && gy == 2) continue;
      const float x = 28 + gx * 46.0f, y = 28 + gy * 46.0f;
      float ang = atan2f(cx - x, -(cy - y));
      const float len = 7.f;
      const float ux = sinf(ang), uy = -cosf(ang), nx = -uy, ny = ux;
      const float ex = x + ux * len, ey = y + uy * len;
      jet_line(x, y, ex, ey, 1.1f, 0x303030, a);
      jet_triangle(ex, ey, ex - ux * 4 + nx * 2.2f, ey - uy * 4 + ny * 2.2f,
                   ex - ux * 4 - nx * 2.2f, ey - uy * 4 - ny * 2.2f, 0x444444, a);
    }
  // 12 hour ticks
  for (int i = 0; i < 12; i++) {
    const float an = i * TAU / 12.f;
    const float r0 = 82, r1 = 88;
    jet_line(cx + sinf(an) * r0, cy - cosf(an) * r0, cx + sinf(an) * r1, cy - cosf(an) * r1,
             i % 3 == 0 ? 2.0f : 1.0f, i % 3 == 0 ? 0x8A8A8A : 0x3A3A3A, a);
  }
  const float ha = ((d.hour % 12) + d.minute / 60.f) * TAU / 12.f;
  const float ma = d.minute * TAU / 60.f;
  arrow_hand(cx, cy, ha, 47, 5.0f, W, a);
  arrow_hand(cx, cy, ma, 74, 3.2f, W, a);
  hand(cx, cy, d.second * TAU / 60.f, 84, 1.0f, 0xFF7A1A, a);
  jet_circle(cx, cy, 4.0f, W, a);
  char b[24]; date_s(b, sizeof b, d);
  jet_text(jet_font_16, b, 14, 12 + dy, DIM, a, 0, -1);
  weather_row(180, 20 + dy, W, a);
  char bs[12]; batt_s(bs, sizeof bs, d); char bp[16]; snprintf(bp, sizeof bp, "%s%%", bs);
  batt_bar(78, 218 + dy, 162, 5, d, W, a);
  jet_text(jet_font_12, bp, 210, 210 + dy, batt_col(d, DIM), a, 2, -1);
}

// ------------------------------------------------------------------ 9. Constellations

void f_stars(const Data &d, float a, float dy) {
  // deterministic star field
  for (int i = 0; i < 90; i++) {
    const uint32_t h = hash32(i * 2654435761u + 0x9e3779b9u);
    const float x = 8 + (h & 0xFFFF) % 224;
    const float y = 8 + ((h >> 16) & 0xFFFF) % 224;
    const float r = ((h >> 8) & 7) == 0 ? 1.5f : 0.75f;
    jet_circle(x, y + dy, r, ((h >> 3) & 3) == 0 ? 0x808080 : 0xE0E0E0, a);
  }
  // a few constellation links, kept away from the clock
  for (int i = 0; i < 12; i++) {
    const uint32_t h = hash32(i * 97u + 17u);
    const float x = 20 + (h % 200), y = 20 + ((h >> 8) % 200);
    if (x > 70 && x < 170 && y > 90 && y < 175) continue;
    const float x2 = x + 20 + (h >> 16) % 30, y2 = y - 10 + (h >> 4) % 20;
    jet_line(x, y + dy, x2, y2 + dy, 0.7f, 0x3A3A3A, a);
  }
  char hm[8], b[24], bs[12];
  time_s(hm, sizeof hm, d); date_s(b, sizeof b, d); batt_s(bs, sizeof bs, d);
  char bp[16]; snprintf(bp, sizeof bp, "%s%%", bs);
  dot_text_c(hm, 120, 84 + dy, 5.0f, 6.5f, 1.0f, W, a, 0, true);
  jet_text(jet_font_16, b, 14, 14 + dy, DIM, a, 0, -1);
  weather_row(180, 22 + dy, W, a);
  // battery as a row of stars
  for (int i = 0; i < 10; i++) {
    const float x = 62 + i * 12.f;
    const bool on = d.batt_known && i < (d.pct + 9) / 10;
    jet_circle(x, 212 + dy, on ? 3.0f : 2.0f, on ? batt_col(d, W) : 0x383838, a);
  }
  text_c(jet_font_12, bp, 120, 192 + dy, DIM, a);
}

// ------------------------------------------------------------------ 10. Orbits

void f_orbits(const Data &d, float a, float dy) {
  const float cx = 120, cy = 120 + dy;
  jet_ring(cx, cy, 96, 3.0f, batt_f(d), batt_col(d, W), 0x262626, a);  // battery orbit
  jet_ring(cx, cy, 76, 1.3f, 0, 0, 0x262626, a);
  jet_ring(cx, cy, 54, 1.3f, 0, 0, 0x262626, a);
  jet_ring(cx, cy, 33, 1.1f, 0, 0, 0x262626, a);
  const float p1 = (d.second / 60.f) * TAU + 0.6f;
  const float p2 = (d.minute / 60.f) * TAU + 2.0f;
  const float p3 = ((d.hour % 12) / 12.f) * TAU + 4.2f;
  jet_circle(cx + cosf(p1) * 76, cy + sinf(p1) * 76, 4.0f, W, a);
  jet_circle(cx + cosf(p2) * 54, cy + sinf(p2) * 54, 5.0f, 0xFF7A1A, a);
  jet_circle(cx + cosf(p3) * 33, cy + sinf(p3) * 33, 3.0f, 0xBDBDBD, a);
  jet_glow(cx, cy, 28, 0xFFFFFF, 0.08f);
  char hm[8], b[24], bs[12];
  time_s(hm, sizeof hm, d); date_s(b, sizeof b, d); batt_s(bs, sizeof bs, d);
  char bp[16]; snprintf(bp, sizeof bp, "%s%%", bs);
  jet_text(jet_font_40, hm, cx, 82 + dy, W, a, 1, 0);
  text_c(jet_font_16, b, cx, 46 + dy, DIM, a);
  text_c(jet_font_16, bp, cx, 182 + dy, batt_col(d, DIM), a);
  weather_row(98, 204 + dy, DIM, a);
}

// ------------------------------------------------------------------ 11. Capsule hands

void f_capsules(const Data &d, float a, float dy) {
  const float cx = 120, cy = 122 + dy;
  jet_ring(cx, cy, 102, 3.0f, batt_f(d), batt_col(d, W), 0x242424, a);
  for (int i = 0; i < 60; i++) {
    const float an = i * TAU / 60.f;
    const float r0 = i % 5 == 0 ? 88 : 93, r1 = 98;
    jet_line(cx + sinf(an) * r0, cy - cosf(an) * r0, cx + sinf(an) * r1, cy - cosf(an) * r1,
             i % 5 == 0 ? 1.8f : 0.8f, i % 5 == 0 ? 0x9A9A9A : 0x3A3A3A, a);
  }
  const float ha = ((d.hour % 12) + d.minute / 60.f) * TAU / 12.f;
  const float ma = d.minute * TAU / 60.f;
  hand(cx, cy, ha, 47, 9.0f, W, a);
  hand(cx, cy, ma, 72, 6.0f, W, a);
  hand(cx, cy, d.second * TAU / 60.f, 86, 1.5f, 0xFF7A1A, a);
  jet_circle(cx, cy, 7.5f, W, a);
  jet_circle(cx, cy, 3.0f, 0x101010, a);
  char b[24]; date_s(b, sizeof b, d);
  jet_text(jet_font_16, b, 14, 18 + dy, DIM, a, 0, -1);
  weather_stack(206, 40 + dy, DIM, a);
  char bs[12]; batt_s(bs, sizeof bs, d); char bp[16]; snprintf(bp, sizeof bp, "%s%%", bs);
  jet_text(jet_font_12, bp, 16, 204 + dy, batt_col(d, DIM), a, 0, -1);
}

// ------------------------------------------------------------------ 12. Widgets

void f_widgets(const Data &d, float a, float dy) {
  char hm[8], b[24], bs[12];
  time_s(hm, sizeof hm, d); date_s(b, sizeof b, d); batt_s(bs, sizeof bs, d);
  char bp[16]; snprintf(bp, sizeof bp, "%s%%", bs);
  // time tile
  jet_rrect(8, 8 + dy, 144, 106 + dy, 18, TILE2, a);
  jet_text(jet_font_40, hm, 76, 34 + dy, W, a, 1, -1);
  // weather tile
  jet_rrect(150, 8 + dy, 232, 106 + dy, 18, TILE, a);
  cloud(190, 44 + dy, 14.f, W, a * 0.75f);
  jet_text(jet_font_16, WX_TEMP, 191, 70 + dy, W, a, 1, -1);
  // date disc
  jet_circle(47, 164 + dy, 35, TILE, a);
  text_c(jet_font_24, WD[d.wday % 7], 47, 154 + dy, W, a);
  text_c(jet_font_12, MON_U[d.mon % 12], 47, 176 + dy, DIM, a);
  // battery disc
  jet_circle(120, 164 + dy, 35, 0x222222, a);
  text_c(jet_font_24, bp, 120, 160 + dy, batt_col(d, W), a);
  // month tile
  date_words_s(b, sizeof b, d);
  jet_rrect(162, 128 + dy, 232, 206 + dy, 16, TILE, a);
  text_c(jet_font_16, b, 197, 166 + dy, DIM, a);
}

// ------------------------------------------------------------------ 13. Scale

void f_scale(const Data &d, float a, float dy) {
  char hm[8], b[24], bs[12];
  time_s(hm, sizeof hm, d); date_s(b, sizeof b, d); batt_s(bs, sizeof bs, d);
  char bp[16]; snprintf(bp, sizeof bp, "%s%%", bs);
  jet_text(jet_font_60, hm, 120, 66 + dy, W, a, 1, -1);
  jet_text(jet_font_12, b, 16, 14 + dy, DIM, a, 0, -1);
  weather_row(182, 22 + dy, W, a);
  // the hour scale
  const float x0 = 24, x1 = 216, y = 176 + dy;
  jet_rrect(x0, y - 2, x1, y + 2, 2, 0x262626, a);
  const float hk = (d.hour + d.minute / 60.f) / 24.f;
  jet_rrect(x0, y - 2, x0 + (x1 - x0) * hk, y + 2, 2, W, a);
  for (int i = 0; i <= 24; i++) {
    const float x = x0 + (x1 - x0) * i / 24.f;
    jet_line(x, y - (i % 6 == 0 ? 8 : 4), x, y - 3, i % 6 == 0 ? 1.2f : 0.8f,
             i % 6 == 0 ? 0x7A7A7A : 0x383838, a);
  }
  // minutes marker under the scale
  const float mk = d.minute / 60.f;
  jet_circle(x0 + (x1 - x0) * mk, y + 11, 2.2f, 0xFF7A1A, a);
  text_c(jet_font_16, bp, 120, 214 + dy, batt_col(d, DIM), a);
}

// ------------------------------------------------------------------ 14. Month

void f_month(const Data &d, float a, float dy) {
  char hm[8], bs[12], b[24];
  time_s(hm, sizeof hm, d); batt_s(bs, sizeof bs, d); date_s(b, sizeof b, d);
  char bp[16]; snprintf(bp, sizeof bp, "%s%%", bs);
  jet_text(jet_font_16, MON_U[d.mon % 12], 18, 14 + dy, DIM, a, 0, -1);
  const int last = days_in_month(d.year, d.mon);
  for (int day = 1; day <= last; day++) {
    const int c = (day - 1) % 7, r = (day - 1) / 7;
    const float x = 24 + c * 13.f, y = 54 + r * 18.f + dy;
    const bool cur = day == d.mday;
    jet_circle(x, y, cur ? 3.4f : 2.0f, cur ? 0xFF7A1A : 0x666666, a);
    if (cur) jet_circle(x, y, 1.2f, 0x101010, a);
  }
  jet_text(jet_font_24, hm, 180, 60 + dy, W, a, 1, -1);
  jet_text(jet_font_12, b, 180, 90 + dy, DIM, a, 1, -1);
  cloud(160, 124 + dy, 7.f, W, a * 0.75f);
  jet_text(jet_font_16, WX_TEMP, 174, 134 + dy, W, a, 0, -1);
  text_c(jet_font_16, bp, 180, 170 + dy, batt_col(d, DIM), a);
  batt_bar(154, 188 + dy, 210, 5, d, W, a);
}

// ------------------------------------------------------------------ 15. Cyberpunk

void f_cyber(const Data &d, float a, float dy) {
  char hm[8], b[24], bs[12];
  time_s(hm, sizeof hm, d); date_s(b, sizeof b, d); batt_s(bs, sizeof bs, d);
  char bp[16]; snprintf(bp, sizeof bp, "%s%%", bs);
  // date plaque
  jet_rrect(10, 12 + dy, 137, 38 + dy, 5, CYAN, a);
  jet_text(jet_font_16, b, 20, 15 + dy, 0x001015, a, 0, -1);
  // battery cells
  const int cells = 8, lit = d.batt_known ? (d.pct * cells + 99) / 100 : 0;
  for (int i = 0; i < cells; i++) {
    const float x = 176 + i * 7.0f;
    jet_rrect(x, 14 + dy, x + 4, 32 + dy, 0.4f, i < lit ? batt_col(d, CY_BAT) : 0x343014, a);
  }
  jet_text(jet_font_12, bp, 231, 34 + dy, batt_col(d, CY_BAT), a, 2, -1);
  // glitch shadow + clock
  jet_text(jet_font_60, hm, 122, 76 + dy, MAGENTA, a * 0.55f, 1, -1);
  jet_text(jet_font_60, hm, 120, 74 + dy, CYAN, a, 1, -1);
  // bottom weather plaque
  jet_rrect(96, 178 + dy, 230, 208 + dy, 6, MAGENTA, a);
  cloud(110, 190 + dy, 6.f, 0x15000B, a);
  snprintf(b, sizeof b, "%s %s", WX_TEMP, WX_WORD);
  jet_text(jet_font_16, b, 124, 184 + dy, 0x15000B, a, 0, -1);
  // status
  jet_text(jet_font_12, "SYS//OK", 14, 188 + dy, CYAN, a, 0, -1);
  if (d.second & 1) jet_rrect(78, 187 + dy, 86, 196 + dy, 0.6f, CYAN, a);
  // scanline accent
  jet_line(18, 54 + dy, 222, 54 + dy, 0.7f, 0x0A3A44, a);
}

// ------------------------------------------------------------------ 16. Terminal

void f_terminal(const Data &d, float a, float dy) {
  char hm[8], b[24], bs[12];
  time_s(hm, sizeof hm, d); date_s(b, sizeof b, d); batt_s(bs, sizeof bs, d);
  char bp[16]; snprintf(bp, sizeof bp, "%s%%", bs);
  // tabs
  jet_rrect(12, 10 + dy, 70, 32 + dy, 4, TM_GREEN, a);
  jet_text(jet_font_12, "CLOCK", 20, 13 + dy, 0x001408, a, 0, -1);
  jet_rrect(76, 10 + dy, 108, 32 + dy, 4, TM_DIM, a);
  jet_text(jet_font_12, "WX", 83, 13 + dy, 0x001408, a, 0, -1);
  jet_rrect(114, 10 + dy, 152, 32 + dy, 4, TM_DIM, a);
  jet_text(jet_font_12, "PWR", 120, 13 + dy, 0x001408, a, 0, -1);
  // green clock and terminal cursor
  jet_text(jet_font_60, hm, 20, 46 + dy, TM_GREEN, a, 0, -1);
  const int tw = jet_text_width(jet_font_60, hm);
  if (d.second & 1) jet_rrect(28 + tw, 58 + dy, 38 + tw, 96 + dy, 2, TM_GREEN, a);
  // rows
  jet_text(jet_font_12, "DATE", 20, 118 + dy, TM_DIM, a, 0, -1);
  jet_text(jet_font_16, b, 74, 112 + dy, TM_GREEN, a, 0, -1);
  jet_text(jet_font_12, "WX", 20, 148 + dy, TM_DIM, a, 0, -1);
  cloud(86, 143 + dy, 6.f, TM_GREEN, a);
  jet_text(jet_font_16, WX_TEMP, 102, 134 + dy, TM_GREEN, a, 0, -1);
  jet_text(jet_font_12, "PWR", 20, 180 + dy, TM_DIM, a, 0, -1);
  batt_bar(74, 174 + dy, 172, 7, d, TM_GREEN, a);
  jet_text(jet_font_16, bp, 184, 168 + dy, TM_GREEN, a, 0, -1);
  jet_text(jet_font_12, ">", 20, 208 + dy, TM_DIM, a, 0, -1);
}

// ------------------------------------------------------------------ 17. Dots and glyphs

void f_dots(const Data &d, float a, float dy) {
  char hm[8], b[24], bs[12];
  char hh[4], mm[4];
  time_s(hm, sizeof hm, d); date_s(b, sizeof b, d); batt_s(bs, sizeof bs, d);
  snprintf(hh, sizeof hh, "%02d", d.hour); snprintf(mm, sizeof mm, "%02d", d.minute);
  char bp[16]; snprintf(bp, sizeof bp, "%s%%", bs);
  dot_text_c(hh, 92, 48 + dy, 5.5f, 6.5f, 1.2f, W, a, 0, false);
  dot_text_c(mm, 148, 48 + dy, 5.5f, 6.5f, 1.2f, W, a, 0, false);
  jet_text(jet_font_16, b, 16, 18 + dy, DIM, a, 0, -1);
  jet_text(jet_font_16, bp, 224, 18 + dy, batt_col(d, W), a, 2, -1);
  // glyph strip: a row of short vertical bars, the charged part bright
  for (int i = 0; i < 18; i++) {
    const float x = 28 + i * 10.5f;
    const bool on = d.batt_known && i < (d.pct * 18 + 99) / 100;
    jet_rrect(x, 160 + dy, x + 4, 169 + dy, 1.5f, on ? batt_col(d, W) : 0x303030, a);
  }
  weather_row(68, 196 + dy, DIM, a);
  jet_text(jet_font_12, WX_WORD, 128, 197 + dy, DIM, a, 0, -1);
  if (d.second & 1) jet_circle(120, 218 + dy, 2.2f, RED, a);
  // dots around the strip ends
  jet_circle(18, 218 + dy, 2.5f, W, a);
  jet_circle(222, 218 + dy, 2.5f, W, a);
}

// ------------------------------------------------------------------ 18. Neon

void f_neon(const Data &d, float a, float dy) {
  char hm[8], b[24], bs[12];
  time_s(hm, sizeof hm, d); date_s(b, sizeof b, d); batt_s(bs, sizeof bs, d);
  char bp[16]; snprintf(bp, sizeof bp, "%s%%", bs);
  jet_glow(120, 76 + dy, 80, NN_PINK, 0.10f);
  jet_text(jet_font_60, hm, 120, 42 + dy, NN_PINK, a, 1, -1);
  jet_text(jet_font_16, b, 120, 24 + dy, NN_YELLOW, a, 1, -1);
  cloud(78, 174 + dy, 9.f, NN_CYAN, a * 0.8f);
  jet_text(jet_font_16, WX_TEMP, 92, 166 + dy, NN_CYAN, a, 0, -1);
  jet_text(jet_font_16, bp, 190, 166 + dy, batt_col(d, NN_GREEN), a, 1, -1);
  batt_bar(154, 188 + dy, 220, 5, d, NN_GREEN, a);
  jet_text(jet_font_12, WX_WORD, 92, 194 + dy, NN_CYAN, a, 0, -1);
}

// ------------------------------------------------------------------ 19. Pixels

void f_pixels(const Data &d, float a, float dy) {
  char hm[8], b[24], bs[12];
  char hh[4], mm[4];
  time_s(hm, sizeof hm, d); date_s(b, sizeof b, d); batt_s(bs, sizeof bs, d);
  snprintf(hh, sizeof hh, "%02d", d.hour); snprintf(mm, sizeof mm, "%02d", d.minute);
  char bp[16]; snprintf(bp, sizeof bp, "%s%%", bs);
  dot_text_c(hh, 91, 60 + dy, 6.0f, 6.0f, 1.2f, CREAM, a, 1);
  dot_text_c(mm, 149, 60 + dy, 6.0f, 6.0f, 1.2f, CREAM, a, 1);
  jet_text(jet_font_12, b, 14, 16 + dy, DIM2, a, 0, -1);
  // ten battery cells
  const int lit = d.batt_known ? (d.pct * 10 + 99) / 100 : 0;
  for (int i = 0; i < 10; i++) {
    const float x = 136 + i * 8.6f;
    jet_rrect(x, 12 + dy, x + 5.5f, 28 + dy, 1.0f, i < lit ? batt_col(d, CREAM) : 0x34302A, a);
  }
  jet_text(jet_font_12, bp, 228, 30 + dy, batt_col(d, DIM2), a, 2, -1);
  // pixel cloud and degrees
  cloud(92, 164 + dy, 13.f, CREAM, a * 0.75f);
  jet_text(jet_font_24, WX_TEMP, 154, 152 + dy, CREAM, a, 1, -1);
  jet_text(jet_font_12, WX_WORD, 154, 178 + dy, DIM2, a, 1, -1);
  // pixel ticks
  for (int i = 0; i < 7; i++) jet_rrect(44 + i * 24, 208 + dy, 48 + i * 24, 212 + dy, 0.6f, 0x55504A, a);
}

// ------------------------------------------------------------------ 20. Outline

void f_outline(const Data &d, float a, float dy) {
  char hm[8], b[24], bs[12];
  time_s(hm, sizeof hm, d); date_s(b, sizeof b, d); batt_s(bs, sizeof bs, d);
  char bp[16]; snprintf(bp, sizeof bp, "%s%%", bs);
  jet_rrect(10, 10 + dy, 229, 229 + dy, 32, 0x24231F, a);
  jet_rrect(13, 13 + dy, 226, 226 + dy, 29, 0, a);
  // battery line along the top of the glass
  jet_line(42, 16 + dy, 198, 16 + dy, 1.2f, 0x34302A, a);
  if (d.batt_known) jet_line(42, 16 + dy, 42 + 156 * batt_f(d), 16 + dy, 1.6f, batt_col(d, CREAM), a);
  jet_text(jet_font_16, b, 120, 30 + dy, DIM2, a, 1, 0);
  jet_text(jet_font_60, hm, 120, 76 + dy, CREAM, a, 1, 0);
  cloud(88, 162 + dy, 9.f, DIM2, a * 0.75f);
  jet_text(jet_font_16, WX_TEMP, 102, 154 + dy, CREAM, a, 0, -1);
  jet_text(jet_font_16, bp, 120, 200 + dy, batt_col(d, CREAM), a, 1, 0);
  jet_text(jet_font_12, WX_WORD, 102, 178 + dy, DIM2, a, 0, -1);
}

}  // namespace

void draw(int idx, float alpha, float dy, const Data &d) {
  if (alpha <= 0.002f) return;
  jet_clip_clear();
  switch (idx) {
    case 1: f_slash(d, alpha, dy); break;
    case 2: f_squares(d, alpha, dy); break;
    case 3: f_edge(d, alpha, dy); break;
    case 4: f_coil(d, alpha, dy); break;
    case 5: f_hill(d, alpha, dy); break;
    case 6: f_dayring(d, alpha, dy); break;
    case 7: f_sunrise(d, alpha, dy); break;
    case 8: f_arrows(d, alpha, dy); break;
    case 9: f_stars(d, alpha, dy); break;
    case 10: f_orbits(d, alpha, dy); break;
    case 11: f_capsules(d, alpha, dy); break;
    case 12: f_widgets(d, alpha, dy); break;
    case 13: f_scale(d, alpha, dy); break;
    case 14: f_month(d, alpha, dy); break;
    case 15: f_cyber(d, alpha, dy); break;
    case 16: f_terminal(d, alpha, dy); break;
    case 17: f_dots(d, alpha, dy); break;
    case 18: f_neon(d, alpha, dy); break;
    case 19: f_pixels(d, alpha, dy); break;
    case 20: f_outline(d, alpha, dy); break;
    default: break;
  }
}

const char *name(int idx) {
  if (idx < 1 || idx > COUNT) return "";
  return NAMES[idx - 1];
}

}  // namespace facealt

namespace facealt {
bool needs_second(int idx) {
  // These are the adaptations that actually animate within a minute: Arrow
  // field (seconds hand), Orbits (planet), Capsules (seconds hand), Cyberpunk
  // and Terminal (cursor blink), Dots (red dot blink).
  return idx == 8 || idx == 10 || idx == 11 || idx == 15 || idx == 16 || idx == 17;
}
}  // namespace facealt

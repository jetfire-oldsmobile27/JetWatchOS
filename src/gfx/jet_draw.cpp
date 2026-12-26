// jet_draw.cpp — рисование JetWatch прямо в кадровый буфер.
//
// Буфер 240x240 во внутренней RAM, пиксели уже в порядке байт дисплея (старший
// байт первым), поэтому DMA отдаёт его без преобразований.  Рисуем только внутри
// повреждённых полос (jdmg_x0/x1): стоимость кадра пропорциональна изменениям, а
// не площади экрана.
//
// Фигуры считаются построчно: заливка середины — пачкой, сглаживание — только на
// краю строки.  Поэтому полный перерисованный экран стоит единицы миллисекунд.
#include "jet_internal.h"

#include <math.h>

#pragma GCC optimize("O3", "fast-math")

static inline uint16_t rgb565(uint32_t rgb) {
  return __builtin_bswap16((uint16_t)(((rgb >> 8) & 0xF800) | ((rgb >> 5) & 0x07E0) | ((rgb >> 3) & 0x001F)));
}

static int gdim = 256;

void jet_dim(float k) {
  gdim = (int)(jet_clamp01(k) * 256.0f + 0.5f);
}

struct Paint {
  uint16_t c;
  int r5, g6, b5, A;  // A 0..256
};

static inline Paint paint(uint32_t rgb, float alpha) {
  Paint p;
  p.r5 = (((rgb >> 19) & 0x1F) * gdim) >> 8;
  p.g6 = (((rgb >> 10) & 0x3F) * gdim) >> 8;
  p.b5 = (((rgb >> 3) & 0x1F) * gdim) >> 8;
  p.c = __builtin_bswap16((uint16_t)((p.r5 << 11) | (p.g6 << 5) | p.b5));
  p.A = (int)(jet_clamp01(alpha) * 256.0f + 0.5f);
  return p;
}

static inline void blend_px(uint16_t *p, const Paint &P, int a) {  // a 0..256 уже с alpha
  if (a <= 0) return;
  if (a >= 256) {
    *p = P.c;
    return;
  }
  const uint16_t v = __builtin_bswap16(*p);
  int R = v >> 11, G = (v >> 5) & 63, B = v & 31;
  R += ((P.r5 - R) * a + 128) >> 8;
  G += ((P.g6 - G) * a + 128) >> 8;
  B += ((P.b5 - B) * a + 128) >> 8;
  *p = __builtin_bswap16((uint16_t)((R << 11) | (G << 5) | B));
}

// Общая обрезка (jet_clip) и повреждённые полосы
static int gcx0, gcy0, gcx1 = JET_W - 1, gcy1 = JET_H - 1;

void jet_clip(int x0, int y0, int x1, int y1) {
  gcx0 = x0 < 0 ? 0 : x0, gcy0 = y0 < 0 ? 0 : y0;
  gcx1 = x1 > JET_W - 1 ? JET_W - 1 : x1, gcy1 = y1 > JET_H - 1 ? JET_H - 1 : y1;
}
void jet_clip_clear() {
  gcx0 = 0, gcy0 = 0, gcx1 = JET_W - 1, gcy1 = JET_H - 1;
}

static inline bool clip_row(int y, int &x0, int &x1) {
  if (y < gcy0 || y > gcy1) return false;
  const int b = y >> 4;
  x0 = jdmg_x0[b] > gcx0 ? jdmg_x0[b] : gcx0;
  x1 = jdmg_x1[b] < gcx1 ? jdmg_x1[b] : gcx1;
  return x1 >= x0;
}

static inline void span_solid(int y, int x0, int x1, uint16_t c) {
  int cx0, cx1;
  if (!clip_row(y, cx0, cx1)) return;
  if (x0 < cx0) x0 = cx0;
  if (x1 > cx1) x1 = cx1;
  if (x0 > x1) return;
  uint16_t *row = jfb + y * JET_W;
  if ((x0 & 1) && x0 <= x1) row[x0++] = c;
  const uint32_t cc = c | ((uint32_t)c << 16);
  int n = (x1 - x0 + 1) >> 1;
  uint32_t *q = (uint32_t *)(row + x0);
  for (; n >= 8; n -= 8, q += 8) q[0] = cc, q[1] = cc, q[2] = cc, q[3] = cc, q[4] = cc, q[5] = cc, q[6] = cc, q[7] = cc;
  for (; n > 0; n--) *q++ = cc;
  if ((x1 & 1) == 0) row[x1] = c;
}

// Непрозрачная пачка — быстрой заливкой, полупрозрачная — сведением каждого пикселя
static inline void run_paint(int y, int a, int b, const Paint &P) {
  if (b < a) return;
  if (P.A >= 256) return span_solid(y, a, b, P.c);
  int cx0, cx1;
  if (!clip_row(y, cx0, cx1)) return;
  if (a < cx0) a = cx0;
  if (b > cx1) b = cx1;
  uint16_t *row = jfb + y * JET_W;
  for (int x = a; x <= b; x++) blend_px(row + x, P, P.A);
}

// Полоса xl..xr с горизонтальным сглаживанием; середина — одной заливкой
static inline void span_cov(int y, float xl, float xr, const Paint &P) {
  if (xr <= xl) return;
  int x0 = (int)floorf(xl - 0.5f), x1 = (int)ceilf(xr + 0.5f);
  int cx0, cx1;
  if (!clip_row(y, cx0, cx1)) return;
  if (x0 < cx0) x0 = cx0;
  if (x1 > cx1) x1 = cx1;
  if (x0 > x1) return;
  uint16_t *row = jfb + y * JET_W;
  int run = -1;
  for (int x = x0; x <= x1; x++) {
    float cov = fminf((float)x + 1.0f - xl, xr - (float)x);
    if (cov >= 0.996f) {
      if (run < 0) run = x;
      continue;
    }
    if (run >= 0) {
      run_paint(y, run, x - 1, P);
      run = -1;
    }
    if (P.A >= 256) {
      if (cov > 0) blend_px(row + x, P, (int)(jet_clamp01(cov) * 256.0f));
    } else if (cov > 0) {
      blend_px(row + x, P, (int)(jet_clamp01(cov) * P.A));
    }
  }
  if (run >= 0) run_paint(y, run, x1, P);
}

// Края полосы — только 2-3 пикселя, а не весь ряд
static inline void span_edges(int y, float xl, float xr, const Paint &P) {
  int cx0, cx1;
  if (!clip_row(y, cx0, cx1)) return;
  uint16_t *row = jfb + y * JET_W;
  const int a = (int)ceilf(xl), b = (int)floorf(xr) - 1;
  if (b < a) {
    int x0 = (int)floorf(xl - 0.5f), x1 = (int)ceilf(xr + 0.5f);
    if (x0 < cx0) x0 = cx0;
    if (x1 > cx1) x1 = cx1;
    for (int x = x0; x <= x1; x++) {
      const float cov = fminf((float)x + 1.0f - xl, xr - (float)x);
      if (cov > 0) blend_px(row + x, P, (int)(jet_clamp01(cov) * P.A));
    }
    return;
  }
  int lx = (int)floorf(xl) - 1;
  if (lx < cx0) lx = cx0;
  for (int x = lx; x < a && x <= cx1; x++) {
    const float cov = (float)x + 1.0f - xl;
    if (cov > 0) blend_px(row + x, P, (int)(jet_clamp01(cov) * P.A));
  }
  int rx = (int)ceilf(xr) + 1;
  if (rx > cx1) rx = cx1;
  for (int x = b + 1; x <= rx; x++) {
    if (x < cx0) continue;
    const float cov = xr - (float)x;
    if (cov > 0) blend_px(row + x, P, (int)(jet_clamp01(cov) * P.A));
  }
}

void jet_clear(int x0, int y0, int x1, int y1, uint32_t rgb) {
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > JET_W - 1) x1 = JET_W - 1;
  if (y1 > JET_H - 1) y1 = JET_H - 1;
  if (x0 > x1 || y0 > y1) return;
  const uint16_t c = rgb565(rgb);
  for (int y = y0; y <= y1; y++) span_solid(y, x0, x1, c);
}

void jet_rect(int x0, int y0, int x1, int y1, uint32_t rgb) {
  jet_clear(x0, y0, x1, y1, rgb);
}

// Закрасить середину полосы без прозрачности; для alpha<1 используем span_cov
static inline void fill_span(int y, float xl, float xr, const Paint &P) {
  if (P.A >= 256) {
    const int a = (int)ceilf(xl), b = (int)floorf(xr) - 1;
    if (b >= a) span_solid(y, a, b, P.c);
    span_edges(y, xl, xr, P);
  } else {
    span_cov(y, xl, xr, P);
  }
}

void jet_circle(float cx, float cy, float r, uint32_t rgb, float alpha) {
  if (r <= 0.4f) return;
  const Paint P = paint(rgb, alpha);
  if (!P.A) return;
  int y0 = (int)floorf(cy - r - 1), y1 = (int)ceilf(cy + r + 1);
  if (y0 < gcy0) y0 = gcy0;
  if (y1 > gcy1) y1 = gcy1;
  for (int y = y0; y <= y1; y++) {
    const float dy = y + 0.5f - cy, ady = fabsf(dy);
    if (ady > r + 1) continue;
    const float half = sqrtf(fmaxf(0.0f, r * r - dy * dy));
    if (ady > r - 0.5f || r < 2.5f) {
      // верх/низ круга: считаем покрытие по расстоянию
      int x0 = (int)floorf(cx - half - 1), x1 = (int)ceilf(cx + half + 1);
      if (x0 < gcx0) x0 = gcx0;
      if (x1 > gcx1) x1 = gcx1;
      uint16_t *row = jfb + y * JET_W;
      for (int x = x0; x <= x1; x++) {
        const float dx = x + 0.5f - cx;
        const float d = sqrtf(dx * dx + dy * dy) - r;
        const float cov = jet_clamp01(0.5f - d);
        if (cov > 0) blend_px(row + x, P, (int)(cov * P.A));
      }
    } else {
      fill_span(y, cx - half, cx + half, P);
    }
  }
}

void jet_glow(float cx, float cy, float r, uint32_t rgb, float alpha) {
  if (r <= 0.5f) return;
  const Paint P = paint(rgb, alpha);
  if (!P.A) return;
  int y0 = (int)floorf(cy - r), y1 = (int)ceilf(cy + r);
  if (y0 < gcy0) y0 = gcy0;
  if (y1 > gcy1) y1 = gcy1;
  const float rr = r * r;
  for (int y = y0; y <= y1; y++) {
    int cx0, cx1;
    if (!clip_row(y, cx0, cx1)) continue;
    int x0 = (int)floorf(cx - r), x1 = (int)ceilf(cx + r);
    if (x0 < cx0) x0 = cx0;
    if (x1 > cx1) x1 = cx1;
    uint16_t *row = jfb + y * JET_W;
    const float dy = y + 0.5f - cy;
    for (int x = x0; x <= x1; x++) {
      const float dx = x + 0.5f - cx;
      const float q = (dx * dx + dy * dy) / rr;
      if (q >= 1.0f) continue;
      const float k = 1.0f - q;
      blend_px(row + x, P, (int)(k * k * P.A));
    }
  }
}

void jet_rrect(float x0, float y0, float x1, float y1, float r, uint32_t rgb, float alpha) {
  if (x1 < x0) {
    const float t = x0;
    x0 = x1, x1 = t;
  }
  if (y1 < y0) {
    const float t = y0;
    y0 = y1, y1 = t;
  }
  const float hw = (x1 - x0) * 0.5f, hh = (y1 - y0) * 0.5f;
  const float cx = x0 + hw, cy = y0 + hh;
  float rr = r;
  if (rr > hw) rr = hw;
  if (rr > hh) rr = hh;
  if (rr < 0) rr = 0;
  const Paint P = paint(rgb, alpha);
  if (!P.A) return;
  const float ix = hw - rr, iy = hh - rr;
  int ya = (int)floorf(y0), yb = (int)ceilf(y1);
  if (ya < gcy0) ya = gcy0;
  if (yb > gcy1) yb = gcy1;
  for (int y = ya; y <= yb; y++) {
    const float dy = y + 0.5f - cy, ady = fabsf(dy);
    if (ady > hh + 0.5f) continue;
    float half;
    if (ady <= iy) {
      half = hw;
    } else {
      const float q = ady - iy;
      if (q > rr) continue;
      half = ix + sqrtf(fmaxf(0.0f, rr * rr - q * q));
    }
    if (ady > hh - 0.5f || rr < 1.5f) {
      // верх/низ: пиксельное расстояние до скруглённого прямоугольника
      int xa = (int)floorf(cx - half - 1), xb = (int)ceilf(cx + half + 1);
      if (xa < gcx0) xa = gcx0;
      if (xb > gcx1) xb = gcx1;
      uint16_t *row = jfb + y * JET_W;
      for (int x = xa; x <= xb; x++) {
        const float px = x + 0.5f;
        const float qx = fabsf(px - cx) - ix;
        const float qy = fabsf(dy) - iy;
        const float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
        const float d = fminf(fmaxf(qx, qy), 0.0f) + sqrtf(ox * ox + oy * oy) - rr;
        const float cov = jet_clamp01(0.5f - d);
        if (cov > 0) blend_px(row + x, P, (int)(cov * P.A));
      }
    } else {
      fill_span(y, cx - half, cx + half, P);
    }
  }
}

void jet_line(float x0, float y0, float x1, float y1, float w, uint32_t rgb, float alpha) {
  const Paint P = paint(rgb, alpha);
  const float hw = w * 0.5f;
  int ya = (int)floorf(fminf(y0, y1) - hw - 1), yb = (int)ceilf(fmaxf(y0, y1) + hw + 1);
  if (ya < gcy0) ya = gcy0;
  if (yb > gcy1) yb = gcy1;
  const float dx = x1 - x0, dy = y1 - y0;
  const float len2 = dx * dx + dy * dy;
  if (len2 < 1e-6f) return jet_circle(x0, y0, hw, rgb, alpha);
  for (int y = ya; y <= yb; y++) {
    int cx0, cx1;
    if (!clip_row(y, cx0, cx1)) continue;
    int xa = (int)floorf(fminf(x0, x1) - hw - 1), xb = (int)ceilf(fmaxf(x0, x1) + hw + 1);
    if (xa < cx0) xa = cx0;
    if (xb > cx1) xb = cx1;
    uint16_t *row = jfb + y * JET_W;
    for (int x = xa; x <= xb; x++) {
      const float px = x + 0.5f - x0, py = y + 0.5f - y0;
      float t = (px * dx + py * dy) / len2;
      t = t < 0 ? 0 : t > 1 ? 1 : t;
      const float ex = px - dx * t, ey = py - dy * t;
      const float cov = jet_clamp01(0.5f - (sqrtf(ex * ex + ey * ey) - hw));
      if (cov > 0) blend_px(row + x, P, (int)(cov * P.A));
    }
  }
}

void jet_blit_display(int x, int y, const uint16_t *src, int w, int h, float alpha) {
  if (!src) return;
  const int A = alpha >= 1 ? 256 : (alpha <= 0 ? 0 : (int)(alpha * 256));
  if (!A) return;
  for (int j = 0; j < h; j++) {
    const int yy = y + j;
    if (yy < 0 || yy >= JET_H) continue;
    int cx0, cx1;
    if (!clip_row(yy, cx0, cx1)) continue;
    const uint16_t *s = src + j * w;
    uint16_t *row = jfb + yy * JET_W;
    if (A >= 256) {
      int s0 = cx0 - x, s1 = cx1 - x;
      if (s0 < 0) s0 = 0;
      if (s1 >= w) s1 = w - 1;
      if (s0 <= s1) memcpy(row + x + s0, s + s0, (size_t)(s1 - s0 + 1) * 2);
      continue;
    }
    for (int i = 0; i < w; i++) {
      const int xx = x + i;
      if (xx < cx0 || xx > cx1) continue;
      const uint16_t c = s[i];
      {
        const uint16_t d = row[xx];
        const int r = (((c >> 11) & 31) * A + ((d >> 11) & 31) * (256 - A)) >> 8;
        const int g = (((c >> 5) & 63) * A + ((d >> 5) & 63) * (256 - A)) >> 8;
        const int b = ((c & 31) * A + (d & 31) * (256 - A)) >> 8;
        row[xx] = (uint16_t)((r << 11) | (g << 5) | b);
      }
    }
  }
}

void jet_image565(int x, int y, int w, int h, const uint16_t *src, int sw, int sh, float alpha) {
  if (!src || w <= 0 || h <= 0 || sw <= 0 || sh <= 0) return;
  const Paint P = paint(0xFFFFFF, alpha);
  for (int j = 0; j < h; j++) {
    const int yy = y + j;
    if (yy < 0 || yy >= JET_H) continue;
    int cx0, cx1;
    if (!clip_row(yy, cx0, cx1)) continue;
    const int sy = j * sh / h;
    uint16_t *row = jfb + yy * JET_W;
    for (int i = 0; i < w; i++) {
      const int xx = x + i;
      if (xx < cx0 || xx > cx1) continue;
      const int sx = i * sw / w;
      const uint16_t c = __builtin_bswap16(src[sy * sw + sx]);
      if (P.A >= 256) row[xx] = c;
      else blend_px(row + xx, P, P.A);
    }
  }
}


void jet_image565_circle(float cx, float cy, float r, const uint16_t *src, int sw, int sh, float alpha) {
  if (!src || sw <= 0 || sh <= 0 || r <= 0) return;
  const Paint P = paint(0xFFFFFF, alpha);
  const float rr = r * r;
  const int xa = (int)floorf(cx - r), xb = (int)ceilf(cx + r);
  const int ya = (int)floorf(cy - r), yb = (int)ceilf(cy + r);
  for (int j = ya; j <= yb; j++) {
    if (j < 0 || j >= JET_H) continue;
    int cx0, cx1;
    if (!clip_row(j, cx0, cx1)) continue;
    const int sy = (int)((j - cy + r) * (sh - 1) / (2.0f * r));
    if (sy < 0 || sy >= sh) continue;
    uint16_t *row = jfb + j * JET_W;
    const float dy = j - cy;
    for (int i = xa; i <= xb; i++) {
      if (i < cx0 || i > cx1) continue;
      const float dx = i - cx;
      if (dx * dx + dy * dy > rr) continue;
      const int sx = (int)((i - cx + r) * (sw - 1) / (2.0f * r));
      if (sx < 0 || sx >= sw) continue;
      const uint16_t c = __builtin_bswap16(src[sy * sw + sx]);
      if (P.A >= 256) row[i] = c;
      else blend_px(row + i, P, P.A);
    }
  }
}

void jet_triangle(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t rgb, float alpha) {
  const Paint P = paint(rgb, alpha);
  if (!P.A) return;
  const float minx = fminf(x0, fminf(x1, x2)), maxx = fmaxf(x0, fmaxf(x1, x2));
  const float miny = fminf(y0, fminf(y1, y2)), maxy = fmaxf(y0, fmaxf(y1, y2));
  int ya = (int)floorf(miny), yb = (int)ceilf(maxy);
  if (ya < gcy0) ya = gcy0;
  if (yb > gcy1) yb = gcy1;
  const float d = (y1 - y2) * (x0 - x2) + (x2 - x1) * (y0 - y2);
  if (fabsf(d) < 1e-6f) return;
  for (int y = ya; y <= yb; y++) {
    int cx0, cx1;
    if (!clip_row(y, cx0, cx1)) continue;
    int xa = (int)floorf(minx), xb = (int)ceilf(maxx);
    if (xa < cx0) xa = cx0;
    if (xb > cx1) xb = cx1;
    uint16_t *row = jfb + y * JET_W;
    for (int x = xa; x <= xb; x++) {
      int cov = 0;  // 2x2 подпикселя — края треугольника сглажены
      for (int sy = 0; sy < 2; sy++)
        for (int sx = 0; sx < 2; sx++) {
          const float px = x + (sx + 0.5f) * 0.5f, py = y + (sy + 0.5f) * 0.5f;
          const float a = ((y1 - y2) * (px - x2) + (x2 - x1) * (py - y2)) / d;
          const float b = ((y2 - y0) * (px - x2) + (x0 - x2) * (py - y2)) / d;
          if (a >= 0 && b >= 0 && a + b <= 1) cov++;
        }
      if (cov) blend_px(row + x, P, (P.A * cov) >> 2);
    }
  }
}

// Быстрое полное кольцо: построчно, только края со сглаживанием
static void ring_full(float cx, float cy, float r, float hw, uint32_t rgb, float alpha) {
  const Paint P = paint(rgb, alpha);
  if (!P.A) return;
  const float ro = r + hw, ri = r - hw;
  int y0 = (int)floorf(cy - ro - 1), y1 = (int)ceilf(cy + ro + 1);
  if (y0 < gcy0) y0 = gcy0;
  if (y1 > gcy1) y1 = gcy1;
  for (int y = y0; y <= y1; y++) {
    const float dy = y + 0.5f - cy, ady = fabsf(dy);
    if (ady > ro + 1) continue;
    const float outer = sqrtf(fmaxf(0.0f, ro * ro - dy * dy));
    const float inner = ady < ri ? sqrtf(fmaxf(0.0f, ri * ri - dy * dy)) : 0;
    if (ady > ro - 0.5f || ady > ri - 0.5f && ady < ri + 0.5f) {
      // горизонтальные края кольца — пиксельно
      int xa = (int)floorf(cx - outer - 1), xb = (int)ceilf(cx + outer + 1);
      if (xa < gcx0) xa = gcx0;
      if (xb > gcx1) xb = gcx1;
      uint16_t *row = jfb + y * JET_W;
      for (int x = xa; x <= xb; x++) {
        const float dx = x + 0.5f - cx;
        const float d = sqrtf(dx * dx + dy * dy);
        const float cov = jet_clamp01(0.5f - fabsf(d - r) + hw);
        if (cov > 0) blend_px(row + x, P, (int)(cov * P.A));
      }
    } else {
      const float xl = cx - outer, xm0 = cx - inner, xm1 = cx + inner, xr = cx + outer;
      if (inner > 0) {
        fill_span(y, xl, xm0, P);
        fill_span(y, xm1, xr, P);
      } else {
        fill_span(y, xl, xr, P);
      }
    }
  }
}

// Угол от 12 часов по часовой, 0..2pi
static inline float angle_of(float dx, float dy) {
  float a = atan2f(dx, -dy);
  if (a < 0) a += 6.2831853f;
  return a;
}

static void ring_part(float cx, float cy, float r, float hw, float a0, float a1, uint32_t rgb, float alpha) {
  const Paint P = paint(rgb, alpha);
  if (!P.A) return;
  const float ro = r + hw;
  int y0 = (int)floorf(cy - ro - 1), y1 = (int)ceilf(cy + ro + 1);
  if (y0 < gcy0) y0 = gcy0;
  if (y1 > gcy1) y1 = gcy1;
  const float span = a1 - a0;
  for (int y = y0; y <= y1; y++) {
    int cx0, cx1;
    if (!clip_row(y, cx0, cx1)) continue;
    int xa = (int)floorf(cx - ro - 1), xb = (int)ceilf(cx + ro + 1);
    if (xa < cx0) xa = cx0;
    if (xb > cx1) xb = cx1;
    uint16_t *row = jfb + y * JET_W;
    for (int x = xa; x <= xb; x++) {
      const float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
      const float dist = sqrtf(dx * dx + dy * dy);
      const float rad = jet_clamp01(0.5f - fabsf(dist - r) + hw);
      if (!rad) continue;
      const float ang = angle_of(dx, dy);
      float da = ang - a0;
      if (da < 0) da += 6.2831853f;
      if (da > span) continue;
      const float dc = fminf(da, span - da);
      const float cap = jet_clamp01(0.5f - (hw * 0.5f - dc * r));
      blend_px(row + x, P, (int)(rad * cap * P.A));
    }
  }
}

void jet_ring(float cx, float cy, float r, float w, float frac, uint32_t rgb, uint32_t track, float alpha) {
  frac = jet_clamp01(frac);
  if (track) ring_full(cx, cy, r, w * 0.5f, track, alpha);
  if (frac >= 0.999f) {
    ring_full(cx, cy, r, w * 0.5f, rgb, alpha);
  } else if (frac > 0) {
    ring_part(cx, cy, r, w * 0.5f, 0.0f, frac * 6.2831853f, rgb, alpha);
  }
}

void jet_arc(float cx, float cy, float r, float hw, float a0, float a1, uint32_t rgb, float alpha) {
  if (a1 <= a0) return;
  ring_part(cx, cy, r, hw, a0, a1, rgb, alpha);
}

// ============================================================================
//  Буквы
// ============================================================================
static inline int nib(const uint8_t *row, int i) {
  const uint8_t b = row[i >> 1];
  return (i & 1) ? (b & 0xF) : (b >> 4);
}

void jet_mask(const JetMask &m, float x, float y, uint32_t rgb, float alpha, int32_t bg, float scale) {
  if (m.w <= 0 || m.h <= 0) return;
  const Paint P = paint(rgb, alpha);
  if (!P.A) return;
  const int X = (int)floorf(x + 0.5f);
  const int Y = (int)floorf(y);
  const float fy = y - Y;
  const int w = m.w;

  // Масштаб (сжатие длинных подписей): билинейная выборка маски
  if (scale < 0.999f || scale > 1.001f) {
    if (scale < 0.2f) return;
    const int dw = (int)ceilf(w * scale), dh = (int)ceilf(m.h * scale);
    const float inv = 1.0f / scale;
    for (int j = 0; j < dh; j++) {
      const int yy = Y + j;
      if (yy < 0 || yy >= JET_H) continue;
      int cx0, cx1;
      if (!clip_row(yy, cx0, cx1)) continue;
      float sy = (j + 0.5f) * inv - 0.5f;
      int r0 = (int)floorf(sy);
      float wy = sy - r0;
      int r1 = r0 + 1;
      if (r0 < 0) r0 = 0, wy = 0;
      if (r1 < 0) r1 = 0;
      if (r0 >= m.h) r0 = m.h - 1;
      if (r1 >= m.h) r1 = m.h - 1;
      const uint8_t *s0 = m.bits + r0 * ((w + 1) >> 1);
      const uint8_t *s1 = m.bits + r1 * ((w + 1) >> 1);
      uint16_t *row = jfb + yy * JET_W;
      for (int i = 0; i < dw; i++) {
        const int xx = X + i;
        if (xx < cx0 || xx > cx1) continue;
        float sx = (i + 0.5f) * inv - 0.5f;
        int c0 = (int)floorf(sx);
        float wx = sx - c0;
        int c1 = c0 + 1;
        if (c0 < 0) c0 = 0, wx = 0;
        if (c1 < 0) c1 = 0;
        if (c0 >= w) c0 = w - 1;
        if (c1 >= w) c1 = w - 1;
        const float v00 = nib(s0, c0), v10 = nib(s0, c1);
        const float v01 = nib(s1, c0), v11 = nib(s1, c1);
        const float v = (v00 * (1 - wx) + v10 * wx) * (1 - wy) + (v01 * (1 - wx) + v11 * wx) * wy;
        if (v < 0.2f) continue;
        const int a = (int)((v * 17.0f * P.A) / 255.0f + 0.5f);
        if (a) blend_px(row + xx, P, a > 256 ? 256 : a);
      }
    }
    return;
  }

  // Буквы на сплошном фоне: 16 готовых цветов, запись без чтения и смешивания
  if (bg >= 0 && P.A >= 256 && fy < 0.001f) {
    uint16_t lut[16];
    const int br5 = (((bg >> 19) & 0x1F) * gdim) >> 8;
    const int bg6 = (((bg >> 10) & 0x3F) * gdim) >> 8;
    const int bb5 = (((bg >> 3) & 0x1F) * gdim) >> 8;
    for (int v = 0; v < 16; v++) {
      const int r = br5 + ((P.r5 - br5) * v) / 15;
      const int g = bg6 + ((P.g6 - bg6) * v) / 15;
      const int b = bb5 + ((P.b5 - bb5) * v) / 15;
      lut[v] = __builtin_bswap16((uint16_t)((r << 11) | (g << 5) | b));
    }
    for (int r = 0; r < m.h; r++) {
      const int e0 = m.ext[r * 2], e1 = m.ext[r * 2 + 1];
      if (e0 > e1) continue;
      const uint8_t *src = m.bits + r * ((w + 1) >> 1);
      const int yy = Y + r;
      if (yy < 0 || yy >= JET_H) continue;
      int cx0, cx1;
      if (!clip_row(yy, cx0, cx1)) continue;
      int xa = X + e0, xb = X + e1;
      if (xa < cx0) xa = cx0;
      if (xb > cx1) xb = cx1;
      uint16_t *row = jfb + yy * JET_W;
      for (int x = xa; x <= xb; x++) {
        const int v = nib(src, x - X);
        if (v) row[x] = lut[v];
      }
    }
    return;
  }
  for (int r = 0; r < m.h; r++) {
    const int e0 = m.ext[r * 2], e1 = m.ext[r * 2 + 1];
    if (e0 > e1) continue;
    const uint8_t *src = m.bits + r * ((w + 1) >> 1);
    for (int pass = 0; pass < (fy > 0.001f ? 2 : 1); pass++) {
      const int yy = Y + r + pass;
      if (yy < 0 || yy >= JET_H) continue;
      int cx0, cx1;
      if (!clip_row(yy, cx0, cx1)) continue;
      int xa = X + e0, xb = X + e1;
      if (xa < cx0) xa = cx0;
      if (xb > cx1) xb = cx1;
      if (xa > xb) continue;
      const int wgt = pass ? (int)(fy * 256.0f + 0.5f) : 256 - (int)(fy * 256.0f + 0.5f);
      if (wgt <= 0) continue;
      uint16_t *row = jfb + yy * JET_W;
      for (int x = xa; x <= xb; x++) {
        const int v = nib(src, x - X);
        if (!v) continue;
        const int a0 = (v * 17 * P.A) >> 8;
        const int a = (a0 * wgt) >> 8;
        if (a) blend_px(row + x, P, a);
      }
    }
  }
}

int jet_text_width(const JetFont &f, const char *s, float scale) {
  int w = 0;
  while (*s) {
    const uint32_t cp = jet_utf8_next(s);
    const JetMask *m = jet_glyph(f, cp);
    if (m) w += m->adv;
    else if (cp == ' ') w += f.size / 3;
  }
  return (int)(w * scale + 0.5f);
}

void jet_text(const JetFont &f, const char *s, float x, float y, uint32_t rgb, float alpha, int align, int32_t bg,
              float scale) {
  int total = jet_text_width(f, s, scale);
  float pen = align == 1 ? x - total * 0.5f : align == 2 ? x - total : x;
  while (*s) {
    const uint32_t cp = jet_utf8_next(s);
    const JetMask *m = jet_glyph(f, cp);
    if (!m) {
      if (cp == ' ') pen += f.size / 3;
      continue;
    }
    jet_mask(*m, pen + m->ox * scale, y + m->oy * scale, rgb, alpha, bg, scale);
    pen += m->adv * scale;
  }
}

float jet_text_mid(const JetFont &f, const char *s) {
  const JetMask *ref = jet_glyph(f, '0');
  if (!ref) ref = jet_glyph(f, 'A');
  if (!ref) return f.ascent * 0.5f;
  (void)s;
  return ref->oy + ref->h * 0.5f;
}

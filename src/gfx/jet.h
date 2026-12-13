// jet.h — JetWatch UI engine: own display driver, own touch driver, own drawing.
//
// The panel is an ST7789 (240x240, SPI).  There is no TE line on this board, so the
// engine paints into an internal framebuffer and pushes only the damaged 16-row bands.
// When nothing changes, no frames are drawn at all and the SPI bus stays quiet.
//
//   update(dt)  — 60 Hz, fixed dt; move things and mark what changed (jet_damage)
//   draw()      — only damaged bands: repaint everything that touches them
//
// Everything the UI needs (text, rounded rects, rings, springs) lives here; no LVGL.
#pragma once
#include <Arduino.h>
#include <math.h>
#include <stdint.h>
#include "jet_font.h"

#define JET_W 240
#define JET_H 240
#define JET_ROWS 16
#define JET_BANDS ((JET_H + JET_ROWS - 1) / JET_ROWS)

// ---------------- life cycle ----------------
struct JetConfig {
  uint8_t brightness = 255;
  bool touch = true;
};
typedef void (*JetUpdate)(float dt);
typedef void (*JetDraw)();
bool jet_begin(JetUpdate update, JetDraw draw, const JetConfig &cfg = JetConfig());
void jet_loop();  // call from loop(); frame task does the real work

// ---------------- time ----------------
uint32_t jet_ms();
uint32_t jet_us();

// ---------------- damage ----------------
void jet_damage(int x0, int y0, int x1, int y1);
void jet_damage_f(float x0, float y0, float x1, float y1);
void jet_damage_all();
bool jet_has_damage();
extern volatile bool jet_hold;  // пауза отрисовки (снимок экрана по порту)
const uint16_t *jet_fb();      // кадровый буфер (для снимка/отладки)

// ---------------- drawing (only inside draw) ----------------
// Colors are 0xRRGGBB, alpha 0..1.  Every primitive clips itself to the damaged bands.
void jet_clear(int x0, int y0, int x1, int y1, uint32_t rgb = 0);
void jet_rect(int x0, int y0, int x1, int y1, uint32_t rgb);
void jet_rrect(float x0, float y0, float x1, float y1, float r, uint32_t rgb, float alpha = 1);
void jet_circle(float cx, float cy, float r, uint32_t rgb, float alpha = 1);
// Мягкое радиальное свечение: ядро (1 - d²/r²)².
void jet_glow(float cx, float cy, float r, uint32_t rgb, float alpha = 1);
void jet_line(float x0, float y0, float x1, float y1, float w, uint32_t rgb, float alpha = 1);
void jet_triangle(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t rgb, float alpha = 1);
// Ring: radius r (middle of the stroke), width w; frac 0..1 from 12 o'clock clockwise.
void jet_ring(float cx, float cy, float r, float w, float frac, uint32_t rgb, uint32_t track = 0, float alpha = 1);
// Arc between angles a0..a1 (radians, 0 = 12 o'clock, clockwise), thickness 2*hw.
void jet_arc(float cx, float cy, float r, float hw, float a0, float a1, uint32_t rgb, float alpha = 1);
// bg >= 0 — текст лежит на сплошном фоне bg: буквы считаются готовыми цветами (без смешивания)
void jet_mask(const JetMask &m, float x, float y, uint32_t rgb, float alpha = 1, int32_t bg = -1,
              float scale = 1);
// Картинка RGB565 (родной порядок, как в памяти телефона), с масштабом
void jet_image565(int x, int y, int w, int h, const uint16_t *src, int sw, int sh, float alpha = 1);
// Картинка, вписанная в круг радиуса r (границы круга — по краям квадрата изображения).
void jet_image565_circle(float cx, float cy, float r, const uint16_t *src, int sw, int sh, float alpha = 1);
// Снимок готового кадра / блит без преобразования цвета (для переходов)
void jet_snapshot(uint16_t *dst);
void jet_blit_display(int x, int y, const uint16_t *src, int w, int h, float alpha = 1);
// Обрезка всех дальнейших фигур прямоугольником (сбрасывается jet_clip_clear)
void jet_clip(int x0, int y0, int x1, int y1);
void jet_clip_clear();
// Глобальное затемнение цвета (для переходов): 1 — как есть, 0 — чёрный.
// Дешевле, чем альфа на каждый пиксель. Сбросить jet_dim(1).
void jet_dim(float k);
void jet_text(const JetFont &f, const char *s, float x, float y, uint32_t rgb, float alpha = 1, int align = 0,
              int32_t bg = -1, float scale = 1);
int jet_text_width(const JetFont &f, const char *s, float scale = 1);
float jet_text_mid(const JetFont &f, const char *s);

// ---------------- display ----------------
void jet_brightness(uint8_t level);
uint8_t jet_brightness_get();
void jet_display_on(bool on);
bool jet_display_is_on();
bool jet_touch_present();  // сырое касание есть прямо сейчас (для пробуждения экрана)

// ---------------- touch ----------------
struct JetTouchSample {
  int16_t x, y;
  uint32_t t_us;
};
int jet_touch_samples(JetTouchSample *out, int max);

enum : uint8_t { JET_EDGE_NONE, JET_EDGE_TOP, JET_EDGE_BOTTOM, JET_EDGE_LEFT, JET_EDGE_RIGHT };
struct JetFinger {
  bool down, pressed, released, tap, dragging, drag_start, horiz;
  uint8_t edge;
  float x, y, x0, y0;
  float vx, vy;
  uint32_t t0;
};
extern JetFinger jet_finger;
void jet_finger_update();

bool jet_boot_pressed();  // BOOT (GPIO0) was pressed since the last call
bool jet_boot_down();     // BOOT (GPIO0) is held now
bool jet_power_pressed(); // short press of the AXP2101 power key

// ---------------- springs / easing ----------------
struct JetSpring {
  float x, v, target;
};
struct JetSpringK {
  float m00, m01, m10, m11;
};
JetSpringK jet_spring(float response, float damping);
void jet_spring_run(JetSpring &s, const JetSpringK &k, float dt);
static inline void jet_spring_set(JetSpring &s, float v) {
  s.x = s.target = v, s.v = 0;
}
#define JET_M3_DEFAULT 0.281f, 1.0f
#define JET_M3_FAST 0.168f, 1.0f
#define JET_M3X_DEFAULT 0.336f, 0.75f
#define JET_M3X_FAST 0.222f, 0.70f
float jet_rubber(float d, float k = 0.55f);
float jet_ease_out(float t);
float jet_ease_in_out(float t);
static inline float jet_clamp01(float v) {
  return v < 0 ? 0 : v > 1 ? 1 : v;
}
static inline float jet_lerp(float a, float b, float t) {
  return a + (b - a) * t;
}

// ---------------- battery (AXP2101) ----------------
// Часы PCF8563 на плате: есть ли время и какое
bool jet_rtc_now(int &year, int &mon, int &day, int &hour, int &min, int &sec);

struct JetBattery {
  bool ok, present, usb, charging;
  int8_t percent;
  uint16_t mv;
};
JetBattery jet_battery();
JetBattery jet_battery_now();  // без 2-секундного кэша (для быстрого VBUS-триггера)
// Зарядный ток AXP2101: только 100/200/300/400 мА, выше 400 не выставляется.
uint16_t jet_charge_current_ma();
bool jet_set_charge_current_ma(uint16_t ma);
// Питание GNSS-рейки (DC3/DC4/BLDO1): включать только на время приложения
// «Скорость». На Plus-ревизии GNSS сидит на BLDO1, на старой — на DC3,
// на LS550G нужны DC4 (0.85 В) и BLDO1.
bool jet_gps_power(bool on);  // true — рельсы удалось переключить
// Диагностика: текущая частота, состояние экрана и включённые рельсы PMU.
void jet_power_report();

// ---------------- system ----------------
void jet_set_cpu_mhz(uint32_t mhz);
void jet_power_save(bool on);  // 160 МГц на экране, 80 МГц в простое; BLE остаётся
bool jet_power_save_get();
void *jet_i2c_bus();  // IDF i2c_master_bus_handle_t (PMU/RTC/BMA423)
void jet_logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define JET_LOG(...) jet_logf(__VA_ARGS__)

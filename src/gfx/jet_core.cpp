// jet_core.cpp — кадры, повреждения, палец, пружины.
//
// Кадр рисуется только если что-то изменилось.  В покое задача спит, таймер 60 Гц
// её не будит на работу: пришли — проверили, что повреждений нет, и снова спать.
// На шину в таком кадре не уходит ни байта.
#include "jet_internal.h"

#include <Arduino.h>
#include <driver/gpio.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <stdarg.h>

#pragma GCC optimize("O3", "fast-math")

uint16_t *jfb;
int16_t jdmg_x0[JET_BANDS], jdmg_x1[JET_BANDS];

volatile bool jet_hold;

static JetUpdate m_update;
static JetDraw m_draw;
static bool m_display_on = true;
static TaskHandle_t frame_task;
static esp_timer_handle_t frame_timer;

// ---------------- время ----------------
const uint16_t *jet_fb() {
  return jfb;
}

uint32_t jet_us() {
  return (uint32_t)esp_timer_get_time();
}
uint32_t jet_ms() {
  return (uint32_t)(esp_timer_get_time() / 1000);
}

// ---------------- повреждения ----------------
static inline void reset_damage() {
  for (int b = 0; b < JET_BANDS; b++) jdmg_x0[b] = JET_W, jdmg_x1[b] = -1;
}

void jet_damage(int x0, int y0, int x1, int y1) {
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > JET_W - 1) x1 = JET_W - 1;
  if (y1 > JET_H - 1) y1 = JET_H - 1;
  if (x0 > x1 || y0 > y1) return;
  const int b0 = y0 >> 4, b1 = y1 >> 4;
  for (int b = b0; b <= b1; b++) {
    if (x0 < jdmg_x0[b]) jdmg_x0[b] = (int16_t)x0;
    if (x1 > jdmg_x1[b]) jdmg_x1[b] = (int16_t)x1;
  }
}

void jet_damage_f(float x0, float y0, float x1, float y1) {
  jet_damage((int)floorf(x0) - 1, (int)floorf(y0) - 1, (int)ceilf(x1) + 1, (int)ceilf(y1) + 1);
}

void jet_snapshot(uint16_t *dst) {
  if (dst) memcpy(dst, jfb, (size_t)JET_W * JET_H * 2);
}


void jet_damage_all() {
  jet_damage(0, 0, JET_W - 1, JET_H - 1);
}

bool jet_has_damage() {
  for (int b = 0; b < JET_BANDS; b++)
    if (jdmg_x1[b] >= jdmg_x0[b]) return true;
  return false;
}

// ---------------- отправка ----------------
static uint16_t *packbuf;

static void flush_frame() {
  jd_lock();
  for (int b = 0; b < JET_BANDS; b++) {
    const int x0 = jdmg_x0[b], x1 = jdmg_x1[b];
    if (x1 < x0) continue;
    const int y = b * JET_ROWS;
    const int rows = (y + JET_ROWS <= JET_H) ? JET_ROWS : (JET_H - y);
    const int w = x1 - x0 + 1;
    if (w == JET_W) {
      // полноширинные полосы подряд: окно ставим один раз, дальше пиксели идут
      // подряд кусками по 64 строки — без команд окна между пачками
      int e = b;
      while (e + 1 < JET_BANDS && jdmg_x0[e + 1] == 0 && jdmg_x1[e + 1] == JET_W - 1) e++;
      const int y2 = (e + 1) * JET_ROWS;
      const int big = (y2 <= JET_H ? y2 : JET_H) - y;
      jd_window(0, y, JET_W, big);
      // jfb может лежать в PSRAM; SPI DMA отдаём только из внутреннего
      // packbuf. Копируем по 64 строки — так 112 КБ остаются свободными
      // во внутренней RAM для Wi-Fi/BLE, а не заняты кадром.
      for (int r = 0; r < big; r += 64) {
        const int cr = big - r > 64 ? 64 : big - r;
        memcpy(packbuf, jfb + (y + r) * JET_W, (size_t)cr * JET_W * 2);
        jd_pixels(packbuf, cr * JET_W * 2);
      }
      b = e;
    } else {
      for (int r = 0; r < rows; r++)
        memcpy(packbuf + r * w, jfb + (y + r) * JET_W + x0, w * 2);
      jd_send(x0, y, w, rows, packbuf);
    }
  }
  jd_unlock();
}

// ---------------- палец ----------------
JetFinger jet_finger;

static void finger_now(float &x, float &y, float &vx, float &vy, bool &raw) {
  JetTouchSample s[8];
  const int n = jet_touch_samples(s, 8);
  raw = n > 0;
  if (!n) return;
  int k = 0;
  while (k + 1 < n && s[0].t_us - s[k + 1].t_us <= 60000) k++;
  if (k) {
    const float span = (int32_t)(s[0].t_us - s[k].t_us) * 1e-6f;
    vx = (s[0].x - s[k].x) / span, vy = (s[0].y - s[k].y) / span;
  } else {
    vx = vy = 0;
  }
  const uint32_t ft = jet_us();
  int j = 0;
  while (j + 1 < n && (int32_t)(s[j].t_us - ft) > 0) j++;
  if (j == 0) {
    const float ahead = fminf((int32_t)(ft - s[0].t_us) * 1e-6f, 0.008f);
    x = s[0].x + vx * ahead, y = s[0].y + vy * ahead;
  } else if ((int32_t)(s[j].t_us - ft) > 0) {
    x = s[j].x, y = s[j].y;
  } else {
    const float u = (float)(int32_t)(ft - s[j].t_us) / (float)(int32_t)(s[j - 1].t_us - s[j].t_us);
    x = s[j].x + (s[j - 1].x - s[j].x) * u;
    y = s[j].y + (s[j - 1].y - s[j].y) * u;
  }
  // экстраполяция по скорости может вынести палец за экран — прижимаем
  if (x < 0) x = 0;
  else if (x > JET_W - 1) x = JET_W - 1;
  if (y < 0) y = 0;
  else if (y > JET_H - 1) y = JET_H - 1;
}

void jet_finger_update() {
  JetFinger &f = jet_finger;
  float x, y, vx, vy;
  bool raw;
  finger_now(x, y, vx, vy, raw);
  const bool down = raw && m_display_on;
  const bool was = f.down;
  f.pressed = down && !was;
  f.released = !down && was;
  f.tap = false;
  f.drag_start = false;
  if (f.pressed) {
    f.x0 = x, f.y0 = y, f.t0 = jet_ms();
    f.dragging = false;
    f.edge = y < 36 ? JET_EDGE_TOP : y > JET_H - 36 ? JET_EDGE_BOTTOM : x < 30 ? JET_EDGE_LEFT
             : x > JET_W - 30 ? JET_EDGE_RIGHT : JET_EDGE_NONE;
  }
  if (down) {
    f.x = x, f.y = y, f.vx = vx, f.vy = vy;
    if (!f.dragging && (fabsf(x - f.x0) > 10 || fabsf(y - f.y0) > 10)) {
      f.dragging = f.drag_start = true;
      f.horiz = fabsf(x - f.x0) > fabsf(y - f.y0);
    }
  }
  if (f.released && !f.dragging && jet_ms() - f.t0 < 400) f.tap = true;
  f.down = down;
}

// ---------------- пружины и кривые ----------------
JetSpringK jet_spring(float response, float damping) {
  const float w = 6.2831853f / response;
  const float z = damping < 0.05f ? 0.05f : damping;
  JetSpringK k;
  // Шаг на 1/60 с — как в Compose: точное решение, не Эйлер
  const float dt = 1.0f / 60.0f;
  const float e = expf(-z * w * dt);
  if (z >= 0.9999f) {  // критическое демпфирование: wd = 0, формула через предел
    k.m00 = e * (1.0f + w * dt);
    k.m01 = e * dt;
    k.m10 = -e * w * w * dt;
    k.m11 = e * (1.0f - w * dt);
    return k;
  }
  const float wd = w * sqrtf(1.0f - z * z);
  const float c = cosf(wd * dt), s = sinf(wd * dt);
  k.m00 = e * (c + z * w / wd * s);
  k.m01 = e * (s / wd);
  k.m10 = e * (-w * w / wd * s);
  k.m11 = e * (c - z * w / wd * s);
  return k;
}

void jet_spring_run(JetSpring &sp, const JetSpringK &k, float dt) {
  const float dx = sp.x - sp.target;
  const float v = sp.v;
  sp.x = sp.target + k.m00 * dx + k.m01 * v;
  sp.v = k.m10 * dx + k.m11 * v;
  if (fabsf(sp.x - sp.target) < 0.05f && fabsf(sp.v) < 0.5f) {
    sp.x = sp.target;
    sp.v = 0;
  }
  (void)dt;
}

float jet_rubber(float d, float k) {
  const float s = d < 0 ? -1.0f : 1.0f;
  const float a = fabsf(d);
  return s * (1.0f - 1.0f / (a * k / 120.0f + 1.0f)) * 120.0f;
}

float jet_ease_out(float t) {
  t = jet_clamp01(t);
  const float u = 1.0f - t;
  return 1.0f - u * u * u;
}

float jet_ease_in_out(float t) {
  t = jet_clamp01(t);
  return t * t * (3.0f - 2.0f * t);
}

// ---------------- питание/дисплей ----------------
void jet_brightness(uint8_t level) {
  jd_brightness(level);
}

uint8_t jet_brightness_get() {
  return jd_brightness_get();
}
static volatile uint32_t frame_hz = 60;

static void frame_set_hz(uint32_t hz) {
  if (!frame_timer || hz == frame_hz) return;
  // restart атомарно меняет период уже запущенного таймера. Отдельные
  // stop/start оставляли окно, в котором таймер мог остаться остановленным.
  const esp_err_t e = esp_timer_restart(frame_timer, 1000000 / hz);
  if (e == ESP_OK) frame_hz = hz;
  JET_LOG("frame: %u Hz (%s)\n", (unsigned)hz, esp_err_to_name(e));
}

void jet_display_on(bool on) {
  const bool was_on = m_display_on;
  m_display_on = on;
  jd_power(on);
  // После sleep in панель показывает старый GRAM, а ленивая отрисовка шлёт
  // только изменившиеся полосы. Поэтому любой выход из выключенного экрана
  // обязан отправить целиком весь кадр (в первую очередь циферблат), иначе
  // секундная дуга/статические элементы дают артефакты поверх старого кадра.
  if (on && !was_on) jet_damage_all();
  // Погашенный экран не нужно обновлять 60 раз в секунду: оставляем 10 Гц
  // для опроса кнопок/касания и таймаутов. Это заметно уменьшает число
  // пробуждений ядра, пока часы лежат без движения.
  frame_set_hz(on ? 60 : 10);
}
bool jet_display_is_on() {
  return m_display_on;
}

bool jet_touch_present() {
  JetTouchSample s;
  return jet_touch_samples(&s, 1) > 0;
}

static uint32_t batt_at;
static JetBattery batt_cache;

JetBattery jet_battery() {
  if (jet_ms() - batt_at > 2000) {
    batt_at = jet_ms();
    batt_cache = jpmu_battery();
  }
  return batt_cache;
}

JetBattery jet_battery_now() {
  batt_at = jet_ms();
  batt_cache = jpmu_battery();
  return batt_cache;
}

// ---------------- кадры ----------------
static void frame_cb(void *) {
  BaseType_t woken = pdFALSE;
  if (frame_task) vTaskNotifyGiveFromISR(frame_task, &woken);
  if (woken) portYIELD_FROM_ISR();
}

static uint32_t stat_ticks;
static uint32_t stat_at, stat_frames, stat_max_us, stat_sum_us, stat_draw_us, stat_flush_us, stat_px, stat_bands;

static void frame_task_body(void *) {
  ulTaskNotifyTake(pdTRUE, 0);
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    stat_ticks++;
    const uint32_t t0 = jet_us();
    jet_finger_update();
    if (m_update) m_update(1.0f / (float)frame_hz);
    if (!jet_has_damage()) {
      if (jet_ms() - stat_at > 5000) {
        stat_at = jet_ms();
        JET_LOG("ticks: %lu/5s\n", (unsigned long)stat_ticks);
        if (stat_frames) {
          JET_LOG("frames: %lu/5s, avg %.2f ms (draw %.2f, flush %.2f), max %.2f, px/frame %lu, bands %.1f\n",
                  (unsigned long)stat_frames, stat_sum_us / 1000.0f / stat_frames,
                  stat_draw_us / 1000.0f / stat_frames, stat_flush_us / 1000.0f / stat_frames,
                  stat_max_us / 1000.0f, (unsigned long)(stat_px / stat_frames),
                  (float)stat_bands / stat_frames);
        }
        stat_frames = stat_sum_us = stat_max_us = stat_draw_us = stat_flush_us = stat_px = stat_bands = stat_ticks = 0;
      }
      continue;
    }
    // Чёрный фон под всем, что перерисовываем: экран — чёрный
    for (int b = 0; b < JET_BANDS; b++) {
      const int x0 = jdmg_x0[b], x1 = jdmg_x1[b];
      if (x1 < x0) continue;
      const int y = b * JET_ROWS;
      const int ye = y + JET_ROWS <= JET_H ? y + JET_ROWS - 1 : JET_H - 1;
      jet_clear(x0, y, x1, ye, 0);
    }
    int bands = 0, px = 0;
    for (int b = 0; b < JET_BANDS; b++) {
      if (jdmg_x1[b] < jdmg_x0[b]) continue;
      bands++;
      px += (jdmg_x1[b] - jdmg_x0[b] + 1) * JET_ROWS;
    }
    const uint32_t t1 = jet_us();
    if (m_draw) m_draw();
    const uint32_t t2 = jet_us();
    flush_frame();
    stat_draw_us += t2 - t1;
    stat_flush_us += jet_us() - t2;
    stat_bands += bands;
    stat_px += px;
    const uint32_t dt = jet_us() - t0;
    stat_frames++;
    stat_sum_us += dt;
    if (dt > stat_max_us) stat_max_us = dt;
    reset_damage();
    if (jet_ms() - stat_at > 5000) {
      stat_at = jet_ms();
      JET_LOG("ticks: %lu/5s\n", (unsigned long)stat_ticks);
      JET_LOG("frames: %lu/5s, avg %.2f ms (draw %.2f, flush %.2f), max %.2f, px/frame %lu, bands %.1f\n",
              (unsigned long)stat_frames, stat_sum_us / 1000.0f / stat_frames,
              stat_draw_us / 1000.0f / stat_frames, stat_flush_us / 1000.0f / stat_frames,
              stat_max_us / 1000.0f, (unsigned long)(stat_px / stat_frames),
              (float)stat_bands / stat_frames);
      stat_frames = stat_sum_us = stat_max_us = stat_draw_us = stat_flush_us = stat_px = stat_bands = stat_ticks = 0;
    }
  }
}

bool jet_begin(JetUpdate update, JetDraw draw, const JetConfig &cfg) {
  m_update = update;
  m_draw = draw;
  setCpuFrequencyMhz(240);

  gpio_config_t boot = {};
  boot.pin_bit_mask = 1ull << 0;
  boot.mode = GPIO_MODE_INPUT;
  boot.pull_up_en = GPIO_PULLUP_ENABLE;
  gpio_config(&boot);

  jpmu_begin();
  delay(60);
  jd_begin(cfg.brightness);
  if (cfg.touch) jt_begin();

  // Кадр — 112 КБ. Держим его в PSRAM, а во внутренней RAM оставляем
  // только 64-строчный буфер отправки. Иначе Wi-Fi, которому нужна именно
  // внутренняя RAM, не может подняться (свободно ~25 КБ).
  bool fb_psram = true;
  jfb = (uint16_t *)heap_caps_aligned_alloc(16, JET_W * JET_H * 2,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!jfb) {
    fb_psram = false;
    JET_LOG("jet: PSRAM fb failed, using internal\n");
    jfb = (uint16_t *)heap_caps_aligned_alloc(16, JET_W * JET_H * 2,
                                              MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  }
  packbuf = (uint16_t *)heap_caps_aligned_alloc(16, JET_W * 64 * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!jfb || !packbuf) {
    JET_LOG("jet: no framebuffer memory\n");
    return false;
  }
  memset(jfb, 0, JET_W * JET_H * 2);
  reset_damage();

  // чистим панель от мусора; jfb может быть в PSRAM
  for (int y = 0; y < JET_H; y += JET_ROWS) {
    const int rows = y + JET_ROWS <= JET_H ? JET_ROWS : JET_H - y;
    memcpy(packbuf, jfb + y * JET_W, (size_t)rows * JET_W * 2);
    jd_send(0, y, JET_W, rows, packbuf);
  }
  jd_brightness(cfg.brightness);  // подсветка — уже на чёрном

  xTaskCreatePinnedToCore(frame_task_body, "jet_frame", 4096, nullptr, 6, &frame_task, 1);
  esp_timer_create_args_t ta = {};
  ta.callback = frame_cb;
  ta.name = "jet_tick";
  if (esp_timer_create(&ta, &frame_timer) == ESP_OK) esp_timer_start_periodic(frame_timer, 1000000 / frame_hz);
  JET_LOG("jet: %d MHz, fb %d KB %s, %d bands\n", (int)(getCpuFrequencyMhz()), (JET_W * JET_H * 2) / 1024, fb_psram ? "PSRAM" : "internal", JET_BANDS);
  return true;
}

void jet_loop() {
  // На погашенном экране главный цикл тоже можно будить реже: BLE-очередь,
  // шагомер и будильник не требуют 100 Гц. 30 Гц оставляем для жеста взмаха.
  delay(m_display_on ? 10 : 30);
}

void jet_set_cpu_mhz(uint32_t mhz) {
  setCpuFrequencyMhz(mhz);
}

void jet_logf(const char *fmt, ...) {
  if (jet_hold) return;  // не вклиниваться в снимок кадра по USB
  char buf[192];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  Serial.print(buf);
}

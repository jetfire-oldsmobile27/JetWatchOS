// steps_service.cpp — BMA423 (SensorLib, аппаратный шагомер) + NVS.
#include "steps_service.h"

#include <Arduino.h>
#include <Preferences.h>
#include <SensorBMA423.hpp>
#include <Wire.h>
#include <driver/i2c_master.h>
#include <driver/gpio.h>
#include <time.h>

#include "gfx/jet.h"

static SensorBMA423 s_bma;
static i2c_master_dev_handle_t s_dev;
static Preferences s_prefs;
static bool s_ready;
static uint32_t s_raw_last;
static uint32_t s_today;
static uint32_t s_written;
static int32_t s_day = -1;
static uint32_t s_last_poll;
static uint32_t s_last_save;
static bool s_hw_seen;
static bool s_sw_enabled = false;
static uint8_t s_bma_addr = 0x19;
static volatile bool s_bma_irq;
static void IRAM_ATTR bma_isr(void *) { s_bma_irq = true; }
static bool s_aps_on;
static uint32_t s_event_ms;
static bool s_sw_armed = true;
static bool s_sw_init;
static uint32_t s_sw_last_ms, s_sw_last_step;
static float s_sw_g, s_sw_prev;
static float s_sw_interval = 500;   // EMA интервала шагов, мс
static uint32_t s_sw_refr = 300;    // адаптивный рефрактерный период, мс

#define STEP_GOAL 10000
#define HIST_DAYS 7

struct StepDay {
  int32_t day;   // year * 400 + yday, -1 — пусто
  uint32_t n;
};
static StepDay s_hist[HIST_DAYS];

static int32_t day_key_now() {
  const time_t t = time(nullptr);
  if (t < 1735689600) return -1;  // часы ещё не выставлены
  struct tm tm;
  localtime_r(&t, &tm);
  return (int32_t)(tm.tm_year + 1900) * 400 + tm.tm_yday;
}

static void hist_archive(int32_t day, uint32_t n) {
  if (day < 0) return;
  for (int i = HIST_DAYS - 1; i > 0; i--) s_hist[i] = s_hist[i - 1];
  s_hist[0] = {day, n};
}

static void save_state() {
  s_prefs.putInt("day", s_day);
  s_prefs.putUInt("n", s_today);
  s_prefs.putBytes("hist", s_hist, sizeof(s_hist));
  s_written = s_today;
  s_last_save = millis();
}

static bool bma_io(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len, bool write_reg, bool is_write) {
  if (!s_dev) return false;
  (void)addr;
  // BMA423 не любит длинные burst-чтения (feature config — 64 байта):
  // читаем кусками, а запись feature config делаем одним burst.
  const size_t CH = 16;
  if (write_reg && is_write) {
    // ВАЖНО: feature config (0x5E, 64 байта) пишем одним burst. Разбиение
    // записи ломает конфигурацию step counter.
    uint8_t tmp[66];
    if (len > sizeof(tmp) - 1) return false;
    tmp[0] = reg;
    memcpy(tmp + 1, buf, len);
    return i2c_master_transmit(s_dev, tmp, len + 1, 100) == ESP_OK;
  }
  if (write_reg) return i2c_master_transmit_receive(s_dev, &reg, 1, buf, len, 100) == ESP_OK;
  if (is_write) return i2c_master_transmit(s_dev, buf, len, 50) == ESP_OK;
  return i2c_master_receive(s_dev, buf, len, 50) == ESP_OK;
}

static uint32_t bma_hal(SensorCommCustomHal::Operation op, void *p1, void *p2) {
  (void)p2;
  switch (op) {
    case SensorCommCustomHal::OP_DELAY: delay((uint32_t)(uintptr_t)p1); return 0;
    case SensorCommCustomHal::OP_DELAYMICROSECONDS: delayMicroseconds((uint32_t)(uintptr_t)p1); return 0;
    case SensorCommCustomHal::OP_MILLIS: return millis();
    default: return 0;
  }
}

static bool bma_feat_select0(uint8_t addr) {
  uint8_t z = 0;
  return bma_io(addr, 0x5B, &z, 1, true, true) && bma_io(addr, 0x5C, &z, 1, true, true);
}

static bool bma_aps(uint8_t addr, bool on) {
  uint8_t v = 0;
  if (!bma_io(addr, 0x7C, &v, 1, true, false)) return false;
  v = on ? (uint8_t)(v | 0x01) : (uint8_t)(v & ~0x01);
  const bool ok = bma_io(addr, 0x7C, &v, 1, true, true);
  delay(1);
  return ok;
}

static bool bma_feat_setup(uint8_t addr) {
  // Окно feature-config задаётся 0x5B/0x5C; читать 64 байта нужно ОДНИМ
  // burst-транзакцией, иначе BMA423 отдаёт не тот участок (и нули).
  if (!bma_feat_select0(addr)) return false;
  uint8_t fc[64] = {};
  if (!bma_io(addr, 0x5E, fc, sizeof(fc), true, false)) return false;
  JET_LOG("steps: fc before %02X %02X\n", fc[0x36], fc[0x37]);
  // watermark = 1 (младшие 10 бит), enable step counter (0x10) и
  // step detector (0x08) — старшие биты слова 0x36/0x37.
  fc[0x36] = 0x01;
  // Старая прошивка после холодного старта даёт ровно 0x38 (step detector
  // 0x08 + step counter 0x10 + activity 0x20). Бит 0x80 из config-файла
  // НЕ сохраняем: именно лишний 0x80 оставлял движок выключенным.
  fc[0x37] = 0x18;
  if (!bma_io(addr, 0x5E, fc, sizeof(fc), true, true)) return false;
  if (!bma_feat_select0(addr)) return false;
  uint8_t chk[64] = {};
  if (!bma_io(addr, 0x5E, chk, sizeof(chk), true, false)) return false;
  JET_LOG("steps: fc after %02X %02X\n", chk[0x36], chk[0x37]);
  return (chk[0x37] & 0x18) == 0x18;
}

bool steps_begin() {
  i2c_master_bus_handle_t bus = (i2c_master_bus_handle_t)jet_i2c_bus();
  if (!bus) return false;
  uint8_t addr = 0x19;
  s_bma_addr = addr;
  if (i2c_master_probe(bus, addr, 50) != ESP_OK) {
    addr = 0x18;
    s_bma_addr = addr;
    if (i2c_master_probe(bus, addr, 50) != ESP_OK) {
      JET_LOG("steps: BMA423 not found\n");
      return false;
    }
  }
  i2c_device_config_t dc = {};
  dc.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  dc.device_address = addr;
  dc.scl_speed_hz = 400000;
  if (i2c_master_bus_add_device(bus, &dc, &s_dev) != ESP_OK) return false;
  // НЕ делаем soft reset: старая прошивка после холодного старта работает
  // без него, а сброс BMA оставляет step-движок выключенным даже при верном
  // feature-config. На холодном старте чип уже в чистом состоянии.
  if (!s_bma.begin(bma_io, bma_hal)) {
    JET_LOG("steps: BMA423 init failed\n");
    return false;
  }
  uint8_t istat = 0;
  bma_io(addr, 0x2A, &istat, 1, true, false);
  JET_LOG("steps: internal_stat=0x%02X (%s)\n", istat,
          istat == 0x01 ? "ASIC_INITIALIZED" : "NOT initialized");
  // Максимально повторяем последовательность старой прошивки (LilyGoLib),
  // но перед каждым доступом к feature-config ставим окно 0x5B/0x5C в 0.
  // Окно feature-config должно быть 0 ДО setRemapAxes, иначе запись уходит
  // в другой участок и remap остаётся заводским (00/2E вместо 81/3C).
  bma_feat_select0(addr);
  s_bma.setRemapAxes(SensorBMA423::REMAP_BOTTOM_LAYER_TOP_RIGHT_CORNER);
  // Никакого полного read-modify-write feature-config, кроме библиотечных
  // вызовов: лишняя запись 64 байт могла сбрасывать step-движок.
  bma_feat_select0(addr);
  s_bma.setStepCounterWatermark(1);
  const bool cfg = s_bma.configAccelerometer();
  s_bma.configInterrupt();
  bma_feat_select0(addr);
  const bool allfeat = s_bma.enableFeature(
      SensorBMA423::FEATURE_STEP_CNTR | SensorBMA423::FEATURE_ACTIVITY |
      SensorBMA423::FEATURE_TILT | SensorBMA423::FEATURE_WAKEUP |
      SensorBMA423::FEATURE_ANY_MOTION | SensorBMA423::FEATURE_NO_MOTION, true);
  // Как в старой прошивке: второй configAccelerometer после feature-config.
  s_bma.configAccelerometer();
  gpio_config_t ig = {};
  ig.pin_bit_mask = 1ull << 14;
  ig.mode = GPIO_MODE_INPUT;
  ig.pull_down_en = GPIO_PULLDOWN_ENABLE;
  ig.intr_type = GPIO_INTR_POSEDGE;
  gpio_config(&ig);
  gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
  gpio_isr_handler_add((gpio_num_t)14, bma_isr, nullptr);
  bma_feat_select0(addr);
  s_bma.enablePedometerIRQ();
  s_bma.enableTiltIRQ();
  s_bma.enableWakeupIRQ();
  s_bma.enableAnyNoMotionIRQ();
  s_bma.enableActivityIRQ();
  const bool acc = s_bma.enableAccelerometer();
  bma_feat_select0(addr);
  const bool ped_after = s_bma.enablePedometer(true);
  delay(10);
  s_raw_last = s_bma.getPedometerCounter();
  uint8_t fc[64] = {};
  bma_feat_select0(addr);
  bma_io(addr, 0x5E, fc, 64, true, false);
  JET_LOG("steps: init cfg=%d all=%d acc=%d ped=%d raw=%lu fc=%02X/%02X rev=%02X\n",
          cfg, allfeat, acc, ped_after, (unsigned long)s_raw_last, fc[0x36], fc[0x37], fc[0x3A]);
  uint8_t pwr = 0, ac0 = 0, ac1 = 0, ist0 = 0, ist1 = 0;
  bma_io(addr, 0x7D, &pwr, 1, true, false);
  bma_io(addr, 0x40, &ac0, 1, true, false);
  bma_io(addr, 0x41, &ac1, 1, true, false);
  bma_io(addr, 0x1C, &ist0, 1, true, false);
  bma_io(addr, 0x1D, &ist1, 1, true, false);
  JET_LOG("steps: regs pwr=%02X acc=%02X/%02X int=%02X/%02X\n", pwr, ac0, ac1, ist0, ist1);
  // Bosch reference keeps APS enabled after config; latch IRQ so the 500 ms
  // poll can actually see a step-status bit.
  uint8_t latch = 1;
  bma_io(addr, 0x55, &latch, 1, true, true);
  bma_aps(addr, false);
  s_aps_on = false;
  uint8_t pconf2 = 0;
  bma_io(addr, 0x7C, &pconf2, 1, true, false);
  JET_LOG("steps: after APS latch=%u pconf=0x%02X\n", latch, pconf2);

  s_prefs.begin("steps", false);
  s_day = s_prefs.getInt("day", -1);
  s_today = s_prefs.getUInt("n", 0);
  if (s_prefs.getBytesLength("hist") == sizeof(s_hist)) s_prefs.getBytes("hist", s_hist, sizeof(s_hist));
  else for (auto &d : s_hist) d = {-1, 0};

  const int32_t today_key = day_key_now();
  if (s_day != today_key && today_key >= 0) {
    if (s_day >= 0 && s_today) hist_archive(s_day, s_today);
    s_day = today_key;
    s_today = 0;
    save_state();
  }
  s_ready = true;
  JET_LOG("steps: BMA423 ok, today %lu, day %ld\n", (unsigned long)s_today, (long)s_day);
  return true;
}

void steps_tick() {
  if (!s_ready) return;
  const uint32_t now = millis();
  if (now - s_last_poll < 500) return;
  s_last_poll = now;

  // Шагомер отдаёт событие по достижении watermark; читаем IRQ-статус.
  const uint16_t irq = s_bma.readIrqStatus();
  if (s_bma_irq) { s_bma_irq = false; JET_LOG("steps: int gpio edge\n"); }
  const bool ped = s_bma.isPedometer();
  if (irq) {
    // Любой feature-ивент: шаг, активность, наклон, пробуждение, движение
    JET_LOG("steps: irq status=0x%04X (step=%d act=%d tilt=%d any=%d)\n", irq,
            (irq & 0x02) ? 1 : 0, (irq & 0x04) ? 1 : 0, (irq & 0x08) ? 1 : 0, (irq & 0x40) ? 1 : 0);
    if (ped) s_event_ms = now;
  }
  const uint32_t raw = s_bma.getPedometerCounter();
  uint32_t delta = raw - s_raw_last;
  if (delta > 5000) delta = 0;  // счётчик сбросился/перезапустился
  s_raw_last = raw;

  const int32_t key = day_key_now();
  if (key >= 0 && key != s_day) {
    if (s_day >= 0) hist_archive(s_day, s_today);
    s_day = key;
    s_today = 0;
    s_written = 0;
    save_state();  // новый день сразу в NVS, даже если шагов ещё нет
  }
  if (delta) {
    s_hw_seen = true;
    s_event_ms = now;
    JET_LOG("steps: hw +%lu (raw %lu, today %lu)\n", (unsigned long)delta, (unsigned long)raw, (unsigned long)(s_today + delta));
  }
  s_today += delta;

  if (s_today - s_written >= 20 || (delta && now - s_last_save > 60000)) {
    save_state();
  }
}

void steps_sw_tick() {
  if (!s_ready || s_hw_seen || !s_sw_enabled) return;
  const uint32_t now = millis();
  if (now - s_sw_last_ms < 20) return;
  s_sw_last_ms = now;
  float ax, ay, az;
  if (!steps_accel(ax, ay, az)) return;
  const float m = sqrtf(ax * ax + ay * ay + az * az);
  if (!s_sw_init) {
    s_sw_init = true;
    s_sw_g = m;
    s_sw_prev = 0;
    s_sw_armed = true;
    s_sw_interval = 500;
    s_sw_refr = 300;
    return;
  }
  const float d = m - s_sw_g;
  // Медленно следим за гравитацией; шаг — передний фронт импульса.
  s_sw_g += d * 0.02f;
  const float TH = 0.070f;
  // Полный цикл: передний фронт вверх, затем возврат вниз (мягкий порог).
  if (!s_sw_armed && d < -0.015f) s_sw_armed = true;
  if (s_sw_armed && d > TH && s_sw_prev <= TH) {
    const uint32_t dt_ms = now - s_sw_last_step;
    if (dt_ms > s_sw_refr) {
      s_sw_last_step = now;
      s_sw_armed = false;
      s_event_ms = now;
      ++s_today;
      // Адаптация каденса: бег даёт короткие интервалы → короткий рефрактер.
      s_sw_interval += (dt_ms - s_sw_interval) * 0.3f;
      float refr = s_sw_interval * 0.55f;
      if (refr < 170) refr = 170;
      if (refr > 700) refr = 700;
      s_sw_refr = (uint32_t)refr;
      JET_LOG("steps: sw +1 (d=%.3f int=%.0fms today=%lu)\n", d, s_sw_interval, (unsigned long)s_today);
      if (s_today - s_written >= 20 || now - s_last_save > 60000) save_state();
    }
  }
  s_sw_prev = d;
}

uint32_t steps_today() {
  return s_today;
}

uint32_t steps_raw() {
  return s_ready ? s_bma.getPedometerCounter() : 0;
}

bool steps_accel(float &ax, float &ay, float &az) {
  if (!s_ready) return false;
  int16_t x, y, z;
  if (!s_bma.getAccelerometer(x, y, z)) return false;
  // BMA423 на плате: +x к 12 часам, +y вправо. Внутренняя система:
  // +x вправо, +y к 12 часам (как remap() в старой прошивке).
  ax = y / 512.0f;
  ay = x / 512.0f;
  az = z / 512.0f;
  return true;
}

float steps_temperature() {
  if (!s_ready) return 0;
  return s_bma.getTemperature(SensorBMA423::TEMP_DEG);
}

void steps_clear_all() {
  if (!s_ready) return;
  s_today = 0;
  s_written = 0;
  s_day = day_key_now();
  for (auto &d : s_hist) d = {-1, 0};
  save_state();
  JET_LOG("steps: cleared\n");
}

void steps_set_today(uint32_t n) {
  if (!s_ready) return;
  if (n > 500000) n = 500000;
  // Телефон присылает абсолютное значение; не даём ему откатить шаги,
  // которые уже добавил аппаратный счётчик часов.
  if (n < s_today) n = s_today;
  const int32_t key = day_key_now();
  if (key >= 0 && key != s_day) {
    if (s_day >= 0) hist_archive(s_day, s_today);
    s_day = key;
  }
  s_today = n;
  save_state();
  JET_LOG("steps: set today %lu by phone\n", (unsigned long)n);
}

int steps_history(int32_t *day_keys, uint32_t *counts, int max) {
  int n = 0;
  // сегодня первым
  if (s_day >= 0 && n < max) {
    day_keys[n] = s_day;
    counts[n] = s_today;
    n++;
  }
  for (int i = 0; i < HIST_DAYS && n < max; i++) {
    if (s_hist[i].day < 0) continue;
    if (s_hist[i].day == s_day) continue;
    day_keys[n] = s_hist[i].day;
    counts[n] = s_hist[i].n;
    n++;
  }
  return n;
}

void steps_sw_enabled(bool on) {
  s_sw_enabled = on;
  s_sw_init = false;
  s_sw_armed = true;
  s_sw_prev = 0;
  s_sw_interval = 500;
  s_sw_refr = 300;
  JET_LOG("steps: software %s\n", on ? "on" : "off");
}

bool steps_sw_is_enabled() {
  return s_sw_enabled;
}

uint32_t steps_event_ms() {
  return s_event_ms;
}

void steps_set_aps(bool on) {
  if (!s_dev) return;
  bma_aps(s_bma_addr, on);
  s_aps_on = on;
  JET_LOG("steps: APS %s\n", on ? "on" : "off");
}

void steps_set_accel_legacy(bool legacy) {
  if (!s_ready) return;
  const bool aps = s_aps_on;
  bma_aps(s_bma_addr, false);
  s_bma.disableAccelerometer();
  s_bma.configAccelerometer(legacy ? SensorBMA423::RANGE_2G : SensorBMA423::RANGE_4G,
                            legacy ? SensorBMA423::ODR_100HZ : SensorBMA423::ODR_200HZ,
                            SensorBMA423::BW_NORMAL_AVG4,
                            SensorBMA423::PERF_CONTINUOUS_MODE);
  s_bma.configInterrupt();
  bma_feat_setup(s_bma_addr);
  bma_feat_select0(s_bma_addr);
  s_bma.enableFeature(SensorBMA423::FEATURE_STEP_CNTR | SensorBMA423::FEATURE_ACTIVITY |
                          SensorBMA423::FEATURE_TILT | SensorBMA423::FEATURE_WAKEUP |
                          SensorBMA423::FEATURE_ANY_MOTION | SensorBMA423::FEATURE_NO_MOTION, true);
  bma_feat_select0(s_bma_addr);
  s_bma.enablePedometerIRQ();
  s_bma.enableAccelerometer();
  bma_feat_select0(s_bma_addr);
  s_bma.enablePedometer(true);
  uint8_t latch = 1;
  bma_io(s_bma_addr, 0x55, &latch, 1, true, true);
  s_raw_last = s_bma.getPedometerCounter();
  s_aps_on = aps;
  bma_aps(s_bma_addr, aps);
  JET_LOG("steps: accel %s (100Hz/2G), APS %s, raw=%lu\n", legacy ? "legacy" : "default",
          aps ? "on" : "off", (unsigned long)s_raw_last);
}

void steps_dump() {
  if (!s_dev) return;
  const uint8_t addr = 0;  // используется для адреса окна ниже
  uint8_t fc[64] = {};
  uint8_t pconf = 0;
  bma_io(addr, 0x7C, &pconf, 1, true, false);
  const bool ap = (pconf & 0x01) != 0;
  if (ap) bma_aps(addr, false);
  bma_feat_select0(addr);
  const bool fcr = bma_io(addr, 0x5E, fc, 64, true, false);
  if (ap) bma_aps(addr, true);
  uint8_t imap[3] = {}, io = 0, init = 0, pctrl = 0;
  bma_io(addr, 0x56, imap, 3, true, false);
  bma_io(addr, 0x53, &io, 1, true, false);
  bma_io(addr, 0x59, &init, 1, true, false);
  bma_io(addr, 0x7D, &pctrl, 1, true, false);
  JET_LOG("steps: dump fc_ok=%d fc36=%02X fc37=%02X remap=%02X/%02X cfgid=%02X/%02X\n",
          fcr, fc[0x36], fc[0x37], fc[0x3E], fc[0x3F], fc[0x3C], fc[0x3D]);
  JET_LOG("steps: dump imap=%02X/%02X/%02X io=0x%02X init=0x%02X pconf=0x%02X pctrl=0x%02X\n",
          imap[0], imap[1], imap[2], io, init, pconf, pctrl);
  JET_LOG("steps: dump p04..p0f=%02X %02X %02X %02X %02X %02X %02X %02X\n",
          fc[0x04], fc[0x06], fc[0x08], fc[0x0A], fc[0x0C], fc[0x0E], fc[0x10], fc[0x12]);
}

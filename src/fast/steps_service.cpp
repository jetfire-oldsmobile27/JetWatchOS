// steps_service.cpp — BMA423 (SensorLib, аппаратный шагомер) + NVS.
#include "steps_service.h"

#include <Arduino.h>
#include <Preferences.h>
#include <SensorBMA423.hpp>
#include <driver/i2c_master.h>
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
  if (write_reg) {
    for (size_t off = 0; off < len; off += CH) {
      const size_t n = len - off < CH ? len - off : CH;
      const uint8_t r = (uint8_t)(reg + off);
      if (i2c_master_transmit_receive(s_dev, &r, 1, buf + off, n, 50) != ESP_OK) return false;
    }
    return true;
  }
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

bool steps_begin() {
  i2c_master_bus_handle_t bus = (i2c_master_bus_handle_t)jet_i2c_bus();
  if (!bus) return false;
  uint8_t addr = 0x19;
  if (i2c_master_probe(bus, addr, 50) != ESP_OK) {
    addr = 0x18;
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
  // После холодного старта/сбоя конфигурации BMA423 — программный сброс.
  uint8_t rst = 0xB6;
  bma_io(addr, 0x7E, &rst, 1, true, true);
  delay(50);
  if (!s_bma.begin(bma_io, bma_hal)) {
    JET_LOG("steps: BMA423 init failed\n");
    return false;
  }
  const bool cfg = s_bma.configAccelerometer();
  const bool acc = s_bma.enableAccelerometer();
  const bool ped = s_bma.enablePedometer(true);
  s_bma.enablePedometerIRQ();
  const bool wm = s_bma.setStepCounterWatermark(1);
  const bool feat = s_bma.enableFeature(SensorBMA423::FEATURE_STEP_CNTR, true);
  delay(10);
  s_raw_last = s_bma.getPedometerCounter();
  JET_LOG("steps: init cfg=%d acc=%d ped=%d wm=%d feat=%d raw=%lu\n", cfg, acc, ped, wm, feat,
          (unsigned long)s_raw_last);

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
  if (delta) JET_LOG("steps: +%lu (raw %lu, today %lu)\n", (unsigned long)delta, (unsigned long)raw, (unsigned long)(s_today + delta));
  s_today += delta;

  if (s_today - s_written >= 20 || (delta && now - s_last_save > 60000)) {
    save_state();
  }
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

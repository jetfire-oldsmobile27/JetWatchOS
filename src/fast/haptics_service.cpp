// haptics_service.cpp — DRV2605 на общей шине I2C (0x5A), библиотека SensorLib.
#include "haptics_service.h"

#include <Arduino.h>
#include <SensorDRV2605.hpp>
#include <driver/i2c_master.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "gfx/jet.h"

static SensorDRV2605 s_drv;
static i2c_master_dev_handle_t s_dev;
static bool s_ok;
static bool s_enabled = true;

static bool drv_io(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len, bool write_reg, bool is_write) {
  if (!s_dev) return false;
  if (write_reg && is_write) {
    uint8_t tmp[32];
    if (len > sizeof(tmp) - 1) return false;
    tmp[0] = reg;
    memcpy(tmp + 1, buf, len);
    return i2c_master_transmit(s_dev, tmp, len + 1, 50) == ESP_OK;
  }
  if (write_reg) return i2c_master_transmit_receive(s_dev, &reg, 1, buf, len, 50) == ESP_OK;
  if (is_write) return i2c_master_transmit(s_dev, buf, len, 50) == ESP_OK;
  return i2c_master_receive(s_dev, buf, len, 50) == ESP_OK;
}

bool haptics_begin() {
  i2c_master_bus_handle_t bus = (i2c_master_bus_handle_t)jet_i2c_bus();
  if (!bus) return false;
  if (i2c_master_probe(bus, 0x5A, 50) != ESP_OK) {
    JET_LOG("haptics: DRV2605 not found\n");
    return false;
  }
  i2c_device_config_t dc = {};
  dc.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  dc.device_address = 0x5A;
  dc.scl_speed_hz = 400000;
  if (i2c_master_bus_add_device(bus, &dc, &s_dev) != ESP_OK) return false;
  if (!s_drv.begin(drv_io)) {
    JET_LOG("haptics: DRV2605 init failed\n");
    return false;
  }
  s_drv.selectLibrary(1);
  s_drv.setMode(SensorDRV2605::MODE_INTTRIG);
  s_drv.useERM();
  s_drv.setWaveform(0, 1);
  s_drv.setWaveform(1, 0);
  s_ok = true;
  JET_LOG("haptics: DRV2605 ok\n");
  return true;
}

void haptics_enabled(bool on) {
  s_enabled = on;
}

bool haptics_available() {
  return s_ok;
}

static uint32_t s_last_ms;
static volatile bool s_pattern_running;
static TaskHandle_t s_pattern_task;

static void play(uint8_t effect, bool force = false) {
  if (!s_ok || !s_enabled || s_pattern_running) return;
  const uint32_t now = millis();
  if (!force && now - s_last_ms < 22) return;  // не спамим шину при быстрой прокрутке
  s_last_ms = now;
  s_drv.setWaveform(0, effect);
  s_drv.setWaveform(1, 0);
  s_drv.run();
}

static void timer_pattern_task(void *) {
  // RTP-режим даёт точные длительности, а не фиксированные ROM-эффекты.
  // Амплитуда 255 — максимальная; для более сильного сигнала держим её
  // дольше и добавляем больше длинных импульсов.
  s_drv.setMode(SensorDRV2605::MODE_REALTIME);
  s_drv.setRealtimeValue(255);
  vTaskDelay(pdMS_TO_TICKS(1000));
  s_drv.setRealtimeValue(0);
  vTaskDelay(pdMS_TO_TICKS(90));
  for (int i = 0; i < 8; i++) {
    s_drv.setRealtimeValue(255);
    vTaskDelay(pdMS_TO_TICKS(110));
    s_drv.setRealtimeValue(0);
    if (i != 7) vTaskDelay(pdMS_TO_TICKS(80));
  }
  s_drv.setMode(SensorDRV2605::MODE_INTTRIG);
  s_drv.setWaveform(0, 1);
  s_drv.setWaveform(1, 0);
  s_pattern_running = false;
  s_pattern_task = nullptr;
  vTaskDelete(nullptr);
}

void haptics_timer_alert() {
  if (!s_ok || !s_enabled || s_pattern_running) return;
  s_pattern_running = true;
  BaseType_t ok = xTaskCreatePinnedToCore(timer_pattern_task, "haptics_alert", 3072,
                                           nullptr, 4, &s_pattern_task, 0);
  if (ok != pdPASS) {
    s_pattern_running = false;
    s_pattern_task = nullptr;
  }
}

static void splash_pattern_task(void *) {
  s_drv.setMode(SensorDRV2605::MODE_REALTIME);
  s_drv.setRealtimeValue(255);
  vTaskDelay(pdMS_TO_TICKS(1000));
  s_drv.setRealtimeValue(0);
  s_drv.setMode(SensorDRV2605::MODE_INTTRIG);
  s_drv.setWaveform(0, 1);
  s_drv.setWaveform(1, 0);
  s_pattern_running = false;
  s_pattern_task = nullptr;
  vTaskDelete(nullptr);
}

void haptics_splash() {
  if (!s_ok || !s_enabled || s_pattern_running) return;
  s_pattern_running = true;
  BaseType_t ok = xTaskCreatePinnedToCore(splash_pattern_task, "haptics_splash", 3072,
                                           nullptr, 4, &s_pattern_task, 0);
  if (ok != pdPASS) {
    s_pattern_running = false;
    s_pattern_task = nullptr;
  }
}

void haptics_click() {
  play(4);  // Sharp Click 100%
}

void haptics_tick() {
  play(5);  // Sharp Click 60% — шаг плитки/строки
}

void haptics_bump() {
  play(2);  // Strong Click 60% — край списка или новый экран
}

void haptics_notify() {
  play(1, true);  // Strong Click 100%
}

void haptics_timer_remind() {
  // 1000-ms Alert 100%: длинный непрерывный сигнал вместо прежнего короткого
  // Strong Click — напоминание о таймере слышно и чувствуется заметно сильнее.
  play(16, true);
}

void haptics_alarm() {
  // 1000-ms Alert 100% вместо короткого Buzz 1. Будильник вызывает это
  // каждые 0.8 с, поэтому сигнал идёт почти без паузы и на полной амплитуде.
  play(16, true);
}

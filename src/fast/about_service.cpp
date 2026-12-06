// about_service.cpp — сэмплы для карточек «Об устройстве».
#include "about_service.h"

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <freertos/task.h>

#include "gfx/jet.h"
#include "steps_service.h"

static AboutData s_d;
static bool s_active;
static uint32_t s_ver, s_mver;
static uint32_t s_slow_at, s_motion_at;
static uint64_t s_prev_us;
static uint32_t s_prev_idle0, s_prev_idle1;
static bool s_cpu_ready;
static TaskStatus_t s_tasks[40];

static void sample_cpu() {
  uint32_t total = 0;
  const UBaseType_t n = uxTaskGetSystemState(s_tasks, 40, &total);
  if (!n) return;
  TaskHandle_t i0 = xTaskGetIdleTaskHandleForCPU(0);
  TaskHandle_t i1 = xTaskGetIdleTaskHandleForCPU(1);
  uint32_t idle0 = 0, idle1 = 0;
  uint32_t stack_min = 0xFFFFFFFFu;
  uint8_t ready = 0;
  for (UBaseType_t i = 0; i < n; i++) {
    if (s_tasks[i].xHandle == i0) idle0 = s_tasks[i].ulRunTimeCounter;
    if (s_tasks[i].xHandle == i1) idle1 = s_tasks[i].ulRunTimeCounter;
    if (s_tasks[i].eCurrentState == eReady) ready++;
    const uint32_t st = s_tasks[i].usStackHighWaterMark * sizeof(StackType_t);
    if (st < stack_min) stack_min = st;
  }
  s_d.task_count = n;
  s_d.task_ready = ready;
  s_d.stack_min = stack_min == 0xFFFFFFFFu ? 0 : stack_min;
  const uint64_t now = esp_timer_get_time();
  if (s_cpu_ready && now > s_prev_us) {
    const float elapsed_us = (float)(now - s_prev_us);
    if (elapsed_us > 1000) {
      // ulRunTimeCounter здесь в микросекундах (CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER)
      float l0 = 100.0f * (1.0f - (idle0 - s_prev_idle0) / elapsed_us);
      float l1 = 100.0f * (1.0f - (idle1 - s_prev_idle1) / elapsed_us);
      s_d.load0 = l0 < 0 ? 0 : l0 > 100 ? 100 : l0;
      s_d.load1 = l1 < 0 ? 0 : l1 > 100 ? 100 : l1;
    }
  }
  s_prev_us = now;
  s_prev_idle0 = idle0;
  s_prev_idle1 = idle1;
  s_cpu_ready = true;
}

static void push_hist() {
  if (s_d.hist_n < ABOUT_HIST) {
    const int i = s_d.hist_n++;
    s_d.cpu0_hist[i] = s_d.load0;
    s_d.cpu1_hist[i] = s_d.load1;
    s_d.temp_hist[i] = s_d.temp_c;
  } else {
    memmove(s_d.cpu0_hist, s_d.cpu0_hist + 1, (ABOUT_HIST - 1) * sizeof(float));
    memmove(s_d.cpu1_hist, s_d.cpu1_hist + 1, (ABOUT_HIST - 1) * sizeof(float));
    memmove(s_d.temp_hist, s_d.temp_hist + 1, (ABOUT_HIST - 1) * sizeof(float));
    s_d.cpu0_hist[ABOUT_HIST - 1] = s_d.load0;
    s_d.cpu1_hist[ABOUT_HIST - 1] = s_d.load1;
    s_d.temp_hist[ABOUT_HIST - 1] = s_d.temp_c;
  }
}

void about_begin() {
  memset(&s_d, 0, sizeof(s_d));
  s_d.heap_total = heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  s_d.ps_total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
  s_d.batt_pct = -1;
  about_tick();
}

void about_cpu_poll() { sample_cpu(); }

void about_set_active(bool on) {
  s_active = on;
}

uint32_t about_version() { return s_ver; }
uint32_t about_motion_version() { return s_mver; }
const AboutData &about_data() { return s_d; }

void about_tick() {
  const uint32_t now = millis();
  if (s_active && now - s_motion_at >= 50) {
    s_motion_at = now;
    float ax, ay, az;
    if (steps_accel(ax, ay, az)) {
      s_d.ax = ax; s_d.ay = ay; s_d.az = az;
      s_d.g = sqrtf(ax * ax + ay * ay + az * az);
      s_mver++;
    }
  }
  if (!s_active || now - s_slow_at < 250) return;
  s_slow_at = now;
  sample_cpu();
  s_d.heap_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  s_d.ps_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  const JetBattery b = jet_battery();
  s_d.batt_ok = b.ok; s_d.batt_present = b.present; s_d.charging = b.charging; s_d.usb = b.usb;
  s_d.batt_pct = b.percent; s_d.batt_mv = b.mv;
  const float t = steps_temperature();
  if (t > -20 && t < 100) s_d.temp_c = t;
  push_hist();
  s_ver++;
}

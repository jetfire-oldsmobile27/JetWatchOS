// about_service.h — «Об устройстве»: процессор, память, батарея, движение, температура.
#pragma once
#include <stdint.h>

#define ABOUT_HIST 64

struct AboutData {
  float load0, load1;                 // загрузка ядер, %
  uint32_t heap_free, heap_total;     // внутренняя RAM, байт
  uint32_t ps_free, ps_total;         // PSRAM, байт
  int8_t batt_pct;
  uint16_t batt_mv;
  bool batt_ok, batt_present, charging, usb;
  float ax, ay, az, g;                // акселерометр, g
  float temp_c;                       // температура чипа BMA423
  uint8_t task_count, task_ready;     // задачи FreeRTOS
  uint16_t stack_min;                 // минимум свободного стека, байт
  float cpu0_hist[ABOUT_HIST], cpu1_hist[ABOUT_HIST], temp_hist[ABOUT_HIST];
  int hist_n;
};

void about_begin();
void about_tick();           // из loop(), когда экран открыт
void about_set_active(bool on);
void about_cpu_poll();
const AboutData &about_data();
uint32_t about_version();        // медленные данные (4 Гц)
uint32_t about_motion_version(); // акселерометр (20 Гц)

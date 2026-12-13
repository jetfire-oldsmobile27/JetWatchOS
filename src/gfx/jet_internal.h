// jet_internal.h — общие внутренности движка (не для UI).
#pragma once
#include "jet.h"

extern uint16_t *jfb;                          // 240x240, пиксели уже в порядке байт дисплея
extern int16_t jdmg_x0[JET_BANDS], jdmg_x1[JET_BANDS];

// hw: display
void jd_begin(uint8_t brightness);
void jd_send(int x0, int y, int w, int rows, const uint16_t *src);  // строки упакованы
void jd_window(int x0, int y, int w, int rows);
void jd_pixels(const void *src, int bytes);
void jd_brightness(uint8_t level);
uint8_t jd_brightness_get();
void jd_power(bool on);
// Сериализация команд панели с отправкой кадра из кадровой задачи.
void jd_lock();
void jd_unlock();

// hw: touch
bool jt_begin();
int jt_samples(JetTouchSample *out, int max);
bool jpmu_begin();
JetBattery jpmu_battery();
bool jpmu_rtc(int &year, int &mon, int &day, int &hour, int &min, int &sec);

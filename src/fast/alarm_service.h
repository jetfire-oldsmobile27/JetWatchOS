// alarm_service.h — один будильник: время, включение, срабатывание, NVS.
#pragma once
#include <stdint.h>

bool alarm_begin();
void alarm_tick();  // из loop(): проверка наступления минуты

uint16_t alarm_minutes();  // 0..1439
bool alarm_enabled();
bool alarm_ringing();
void alarm_set_minutes(uint16_t m);
void alarm_set_enabled(bool on);
void alarm_flush();  // сохранить в NVS (после перетаскивания)
void alarm_dismiss();  // выключить звонок и будильник
void alarm_force_ring();  // отладка: показать звонок сейчас

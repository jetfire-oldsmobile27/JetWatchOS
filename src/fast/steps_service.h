// steps_service.h — шагомер BMA423: сегодняшние шаги и история по дням.
#pragma once
#include <stdint.h>

bool steps_begin();        // при старте: датчик + загрузка из NVS
void steps_tick();         // из loop(): раз в 500 мс читает счётчик
void steps_sw_tick();      // программный детектор по акселерометру (fallback)
void steps_sw_enabled(bool on);
bool steps_sw_is_enabled();
uint32_t steps_today();
bool steps_accel(float &ax, float &ay, float &az);
float steps_temperature();
uint32_t steps_raw();  // сырой счётчик BMA423 (для отладки)
uint32_t steps_event_ms();  // millis() последнего события шагомера (для зелёной точки)
void steps_dump();           // отладка: дамп feature config и прерываний
void steps_set_accel_legacy(bool legacy);  // 100 Гц/2G вместо 200 Гц/4G
void steps_set_aps(bool on);              // Advanced Power Save
void steps_set_today(uint32_t n);  // шаги с телефона (BLE steps_set)
void steps_clear_all();            // отладка: стереть сегодня и историю
// История для BLE: до max дней, свежие первыми. Возвращает число записей.
int steps_history(int32_t *day_keys, uint32_t *counts, int max);

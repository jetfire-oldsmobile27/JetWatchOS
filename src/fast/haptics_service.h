// haptics_service.h — вибромотор DRV2605 (ERM), эффекты касания и уведомления.
#pragma once
#include <stdint.h>

bool haptics_begin();
void haptics_enabled(bool on);
bool haptics_available();
void haptics_click();    // короткий отклик на касание
void haptics_tick();     // лёгкий тик при прокрутке списка
void haptics_bump();     // край списка / смена экрана
void haptics_notify();   // заметная вибрация уведомления
void haptics_alarm();    // длинная сильная вибрация будильника
void haptics_timer_alert();  // 1000 мс сильно + 8 импульсов по 110 мс
void haptics_timer_remind(); // длинное сильное напоминание, пока таймер не сброшен
void haptics_splash();     // 1 секунда непрерывной сильной вибрации (заставка)

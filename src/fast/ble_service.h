// ble_service.h — BLE-протокол с телефоном (Nordic UART, JSON-строки).
//
// UUID и формат сообщений — как в старом src/core/BleService: служебный сервис
// 6E400001-…, RX 6E400002 (телефон пишет), TX 6E400003 (часы уведомляют).
// Команды и ответы — по одному JSON на строку, всегда с "id" и "ok".
#pragma once

enum { BLE_UI_OFF = 0, BLE_UI_LOOKING = 1, BLE_UI_CONNECTED = 2 };

// Экран «Телефон»: действия
void ble_ui_pair();    // включить радио и начать поиск телефона (окно 120 с)
void ble_ui_autostart();  // как pair, но без окна: реклама до подключения
void ble_ui_cancel();  // прекратить поиск / выключить
void ble_ui_unpair();  // отключить телефон и выключить

int ble_ui_state();
int ble_ui_left_s();   // секунд окна поиска (0 — не ищем)
int ble_ui_since_s();  // секунд с последнего пакета/подключения (для «обновлено …»)

void ble_service_tick();  // из loop(): таймауты, перезапуск рекламы
void ble_service_poll();  // из loop(): разбор принятых строк
void ble_debug_line(const char *json);  // прогнать строку протокола и ответить в USB-порт

// Метаданные плеера от телефона (cmd media_state) и команды телефону
typedef void (*BleMediaState)(const char *title, const char *artist, bool playing, int vol, int vol_max, int pos_ms, int dur_ms);
void ble_set_media_sink(BleMediaState sink);
void ble_media_send(const char *cmd);  // {"cmd":"media_play_pause"} и т.п.
void ble_media_send_vol(int vol);      // абсолютная громкость 0..100
void ble_media_send_seek(int pos_ms);  // перемотка, мс

typedef void (*BleNotifySink)(const char *app, const char *title, const char *body, const char *icon);
void ble_set_notify_sink(BleNotifySink sink);

typedef void (*BleTimeoutSink)(int seconds);
void ble_set_timeout_sink(BleTimeoutSink sink);

typedef void (*BlePowerSink)(bool on);
void ble_set_power_save_sink(BlePowerSink sink);

// wifi_service.h — Wi-Fi только внутри приложения «ПК».
#pragma once
#include <stdint.h>
#include "module_result.h"

enum WifiAppState {
  WIFI_APP_OFF = 0,
  WIFI_APP_STARTING,
  WIFI_APP_CONNECTING,
  WIFI_APP_CONNECTED,
  WIFI_APP_ERROR,
  WIFI_APP_STOPPING,
};

void wifi_app_begin();          // создать очередь/задачу, Wi-Fi ещё не поднят
void wifi_app_enter();          // поднять стек и начать подключение
void wifi_app_leave();          // остановить и полностью деинициализировать стек
void wifi_app_tick();           // из loop(): таймаут подключения
bool wifi_app_send(const char *path);  // GET, только когда connected
int wifi_app_state();
const char *wifi_app_status();
const char *wifi_app_result();
uint32_t wifi_app_version();
jw::result::ModuleError wifi_app_error();

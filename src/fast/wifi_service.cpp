// wifi_service.cpp — собственный цикл Wi-Fi (ESP-IDF) с полным deinit.
#include "wifi_service.h"

#include <Arduino.h>
#include <esp_event.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <string.h>

#include "gfx/jet.h"
#include "module_result.h"

using jw::result::ModuleError;
using jw::result::Result;

#define WIFI_SSID "JetLegacy_Bus"
#define WIFI_PASS "50504022"
#define WIFI_SERVER "192.168.31.149"
#define WIFI_PORT 8083

struct WifiCmd {
  uint8_t kind;  // 0 start, 1 stop, 2 get
  char path[40];
};

static QueueHandle_t s_q;
static TaskHandle_t s_task;
static volatile int s_state = WIFI_APP_OFF;
static volatile uint32_t s_version;
static char s_status[64] = "Wi-Fi выключен";
static char s_result[64];
static volatile ModuleError s_error = ModuleError::Ok;
static uint32_t s_started_ms;
static bool s_netif_inited;
static bool s_event_loop;
static esp_netif_t *s_sta_netif;
static esp_event_handler_instance_t s_wifi_handler;
static esp_event_handler_instance_t s_ip_handler;
static bool s_handlers;

static void stop_stack();

static void bump(const char *status) {
  if (status) strlcpy(s_status, status, sizeof(s_status));
  s_version++;
  JET_LOG("wifi: state=%d %s\n", (int)s_state, s_status);
}

static void set_state(int st, const char *status) {
  s_state = st;
  bump(status);
}

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
  (void)arg;
  if (base == WIFI_EVENT) {
    if (id == WIFI_EVENT_STA_START) {
      esp_wifi_connect();
    } else if (id == WIFI_EVENT_STA_CONNECTED) {
      if (s_state == WIFI_APP_CONNECTING || s_state == WIFI_APP_STARTING)
        set_state(WIFI_APP_CONNECTING, "Wi-Fi: получение адреса");
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
      if (s_state == WIFI_APP_STOPPING) return;
      s_error = ModuleError::NotAvailable;
      set_state(WIFI_APP_ERROR, "Wi-Fi: нет связи");
    }
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    s_error = ModuleError::Ok;
    set_state(WIFI_APP_CONNECTED, "Wi-Fi подключён");
  }
}

static Result start_stack() {
  if (s_state == WIFI_APP_CONNECTED || s_state == WIFI_APP_CONNECTING) return {};
  JET_LOG("wifi: init, heap=%u largest=%u\n",
          (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
          (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  set_state(WIFI_APP_STARTING, "Wi-Fi: запуск");

  // Any failure must tear down partially created netif/event loop/Wi-Fi,
  // otherwise that memory is lost until reboot.
  auto fail = [](ModuleError err, const char *msg) -> Result {
    JET_LOG("wifi: %s\n", msg);
    s_error = err;
    stop_stack();
    s_error = err;
    set_state(WIFI_APP_ERROR, msg);
    return std::unexpected(err);
  };

  // Software policy: the app services are paused when the display is off.
  // Distinguish "power save is on" from the ordinary screen-off state.
  if (!jet_display_is_on()) {
    return fail(jet_power_save_get() ? ModuleError::PowerSaveEnabled : ModuleError::ScreenOff,
                jet_power_save_get() ? "Wi-Fi: включено энергосбережение" : "Wi-Fi: экран выключен");
  }

  if (!s_event_loop) {
    esp_err_t e = esp_event_loop_create_default();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) {
      JET_LOG("wifi: event loop err %s\n", esp_err_to_name(e));
      return fail(e == ESP_ERR_NO_MEM ? ModuleError::InsufficientMemory : ModuleError::Internal,
                  "Wi-Fi: ошибка event loop");
    }
    s_event_loop = true;
  }
  if (!s_netif_inited) {
    esp_err_t e = esp_netif_init();
    if (e != ESP_OK) {
      JET_LOG("wifi: netif init err %s\n", esp_err_to_name(e));
      return fail(e == ESP_ERR_NO_MEM ? ModuleError::InsufficientMemory : ModuleError::Internal,
                  "Wi-Fi: ошибка netif");
    }
    s_netif_inited = true;
  }
  if (!s_sta_netif) {
    s_sta_netif = esp_netif_create_default_wifi_sta();
    if (!s_sta_netif) return fail(ModuleError::InsufficientMemory, "Wi-Fi: ошибка STA netif");
  }
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  cfg.static_tx_buf_num = 4;
  cfg.dynamic_tx_buf_num = 8;
  cfg.cache_tx_buf_num = 2;
  cfg.static_rx_buf_num = 2;
  cfg.dynamic_rx_buf_num = 8;
  esp_err_t e = esp_wifi_init(&cfg);
  if (e != ESP_OK) {
    JET_LOG("wifi: esp_wifi_init err %s\n", esp_err_to_name(e));
    return fail(e == ESP_ERR_NO_MEM ? ModuleError::InsufficientMemory : ModuleError::Internal,
                e == ESP_ERR_NO_MEM ? "Wi-Fi: нет памяти" : "Wi-Fi: ошибка запуска");
  }
  esp_wifi_set_storage(WIFI_STORAGE_RAM);
  e = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, nullptr, &s_wifi_handler);
  if (e == ESP_OK)
    e = esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, nullptr, &s_ip_handler);
  if (e != ESP_OK) {
    JET_LOG("wifi: event handlers err %s\n", esp_err_to_name(e));
    return fail(ModuleError::Internal, "Wi-Fi: ошибка событий");
  }
  s_handlers = true;
  wifi_config_t wc = {};
  strlcpy((char *)wc.sta.ssid, WIFI_SSID, sizeof(wc.sta.ssid));
  strlcpy((char *)wc.sta.password, WIFI_PASS, sizeof(wc.sta.password));
  wc.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
  e = esp_wifi_set_mode(WIFI_MODE_STA);
  if (e == ESP_OK) e = esp_wifi_set_config(WIFI_IF_STA, &wc);
  if (e == ESP_OK) e = esp_wifi_start();
  if (e != ESP_OK) {
    JET_LOG("wifi: start err %s\n", esp_err_to_name(e));
    return fail(e == ESP_ERR_NO_MEM ? ModuleError::InsufficientMemory : ModuleError::Internal,
                "Wi-Fi: ошибка запуска");
  }
  s_started_ms = millis();
  s_error = ModuleError::Ok;
  set_state(WIFI_APP_CONNECTING, "Wi-Fi: подключение");
  return {};
}

static void stop_stack() {
  const int prev = s_state;
  set_state(WIFI_APP_STOPPING, "Wi-Fi: выключение");
  const uint32_t before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (prev == WIFI_APP_CONNECTING || prev == WIFI_APP_CONNECTED || prev == WIFI_APP_ERROR) {
    esp_wifi_disconnect();
  }
  if (s_handlers) {
    esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, s_wifi_handler);
    esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, s_ip_handler);
    s_handlers = false;
  }
  esp_wifi_stop();
  esp_err_t de = esp_wifi_deinit();
  if (s_sta_netif) {
    esp_netif_destroy_default_wifi(s_sta_netif);
    s_sta_netif = nullptr;
  }
  esp_err_t nd = ESP_OK;
  if (s_netif_inited) {
    nd = esp_netif_deinit();
    if (nd == ESP_OK) s_netif_inited = false;
  }
  esp_err_t ed = ESP_OK;
  if (s_event_loop) {
    ed = esp_event_loop_delete_default();
    if (ed == ESP_OK) s_event_loop = false;
  }
  // Низкоуровневая проверка: Wi-Fi обязан быть НЕ инициализирован.
  wifi_mode_t mode = WIFI_MODE_NULL;
  const esp_err_t me = esp_wifi_get_mode(&mode);
  esp_netif_t *left = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  const uint32_t after = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  const bool ok = (me == ESP_ERR_WIFI_NOT_INIT) && left == nullptr;
  JET_LOG("wifi: deinit %s (deinit=%s netif=%s loop=%s mode_err=%s sta_if=%p heap %u->%u)\n",
          ok ? "VERIFIED" : "FAILED", esp_err_to_name(de), esp_err_to_name(nd), esp_err_to_name(ed),
          esp_err_to_name(me), left, (unsigned)before, (unsigned)after);
  s_error = ModuleError::Ok;
  set_state(WIFI_APP_OFF, "Wi-Fi выключен");
}

static bool http_get(const char *path) {
  if (s_state != WIFI_APP_CONNECTED) return false;
  char url[96];
  snprintf(url, sizeof(url), "http://%s:%d%s", WIFI_SERVER, WIFI_PORT, path);
  esp_http_client_config_t cfg = {};
  cfg.url = url;
  cfg.timeout_ms = 3000;
  cfg.method = HTTP_METHOD_GET;
  esp_http_client_handle_t cl = esp_http_client_init(&cfg);
  if (!cl) {
    strlcpy(s_result, "HTTP init failed", sizeof(s_result));
    s_version++;
    return false;
  }
  const esp_err_t err = esp_http_client_perform(cl);
  const int code = err == ESP_OK ? esp_http_client_get_status_code(cl) : -1;
  esp_http_client_cleanup(cl);
  snprintf(s_result, sizeof(s_result), err == ESP_OK ? "HTTP %d" : "HTTP error %s", code,
           esp_err_to_name(err));
  JET_LOG("wifi: GET %s -> %s\n", path, s_result);
  s_version++;
  return err == ESP_OK && code >= 200 && code < 300;
}

static void wifi_task(void *) {
  for (;;) {
    WifiCmd c;
    if (xQueueReceive(s_q, &c, portMAX_DELAY) != pdTRUE) continue;
    if (c.kind == 0) {
      (void)start_stack();  // при ошибке сам чистит стек и выставляет s_error
    } else if (c.kind == 1) {
      stop_stack();
    } else if (c.kind == 2) {
      http_get(c.path);
    }
  }
}

void wifi_app_begin() {
  if (s_q) return;
  s_q = xQueueCreate(6, sizeof(WifiCmd));
  if (!s_q) JET_LOG("wifi: queue failed\n");
}

void wifi_app_enter() {
  if (!s_q) return;
  // Повторное открытие приложения не должно запускать второй esp_wifi_init
  // поверх уже поднимающегося/подключённого стека.
  if (s_state == WIFI_APP_STARTING || s_state == WIFI_APP_CONNECTING ||
      s_state == WIFI_APP_CONNECTED) return;
  s_result[0] = 0;
  s_error = ModuleError::Ok;
  if (!s_task) {
    // Стек обязательно во внутренней RAM: WiFi init временно отключает кэш
    // flash, и задача со стеком в PSRAM ловит esp_task_stack_is_sane_cache_disabled.
    BaseType_t ok = xTaskCreatePinnedToCore(wifi_task, "wifi_app", 7168, nullptr, 3, &s_task, 0);
    JET_LOG("wifi: task %s\n", ok == pdPASS ? "ready" : "failed");
  }
  WifiCmd c = {};
  c.kind = 0;
  xQueueSend(s_q, &c, 0);
  set_state(WIFI_APP_STARTING, "Wi-Fi: запуск");
}

void wifi_app_leave() {
  if (!s_q) return;
  if (s_state == WIFI_APP_OFF || s_state == WIFI_APP_STOPPING) return;
  WifiCmd c = {};
  c.kind = 1;
  xQueueSend(s_q, &c, 0);
  set_state(WIFI_APP_STOPPING, "Wi-Fi: выключение");
}

bool wifi_app_send(const char *path) {
  if (!s_q || s_state != WIFI_APP_CONNECTED || !path) return false;
  WifiCmd c = {};
  c.kind = 2;
  strlcpy(c.path, path, sizeof(c.path));
  return xQueueSend(s_q, &c, 0) == pdTRUE;
}

void wifi_app_tick() {
  if (s_state == WIFI_APP_CONNECTING && s_started_ms && millis() - s_started_ms > 15000) {
    s_started_ms = 0;
    s_error = ModuleError::Timeout;
    set_state(WIFI_APP_ERROR, "Wi-Fi: таймаут");
    WifiCmd c = {};
    c.kind = 1;
    if (s_q) xQueueSend(s_q, &c, 0);
  }
}

int wifi_app_state() { return s_state; }
const char *wifi_app_status() { return s_status; }
const char *wifi_app_result() { return s_result; }
uint32_t wifi_app_version() { return s_version; }
jw::result::ModuleError wifi_app_error() { return s_error; }

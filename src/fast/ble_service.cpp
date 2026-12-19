// ble_service.cpp — NimBLE + Nordic UART + JSON-протокол (совместим с JetWatchApp).
#include "ble_service.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <NimBLEDevice.h>
#include <esp_heap_caps.h>
#include <freertos/queue.h>
#include <sys/time.h>

#include "gfx/jet.h"
#include "steps_service.h"
#include "alarm_service.h"
#include "album_art.h"
#include "psram_allocator.h"
#include <time.h>

#define BLE_NAME "TWatchS3"
#define BLE_SERVICE "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
#define BLE_RX "6e400002-b5a3-f393-e0a9-e50e24dcca9e"
#define BLE_TX "6e400003-b5a3-f393-e0a9-e50e24dcca9e"
#define BLE_PAIR_S 120
#define BLE_LINE 512

static NimBLEServer *s_srv;
static NimBLECharacteristic *s_rx, *s_tx;
static bool s_inited;
static volatile int s_state = BLE_UI_OFF;
static volatile uint32_t s_deadline;    // конец окна поиска (millis)
static volatile uint32_t s_last_seen;   // последний пакет/подключение
static volatile bool s_user_stop = true;
static volatile uint32_t s_restart_at;  // перезапустить рекламу после разрыва

struct BleLine {
  char s[BLE_LINE];
};
static QueueHandle_t s_q;
static StaticQueue_t s_q_ctl;
static jet::mem::Block s_q_store;
static bool s_dbg_serial;
static BleMediaState s_media_sink;
static BleTimeoutSink s_timeout_sink;
static BlePowerSink s_power_sink;
static BleNotifySink s_notify_sink;
extern bool ui_brightness_locked();
extern bool ui_power_save_state();

static void handle_line(const char *s);

static void send_json(JsonDocument &d) {
  char out[300];
  const size_t n = serializeJson(d, out, sizeof(out));
  if (!n || n + 2 > sizeof(out)) return;
  out[n] = '\n';
  out[n + 1] = 0;
  if (s_dbg_serial) {
    Serial.write((const uint8_t *)out, n + 1);
    return;
  }
  if (!s_tx || s_state != BLE_UI_CONNECTED) return;
  s_tx->setValue((const uint8_t *)out, n + 1);
  s_tx->notify();
}

class SrvCB : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer *srv, NimBLEConnInfo &info) override {
    NimBLEDevice::stopAdvertising();
    s_state = BLE_UI_CONNECTED;
    s_last_seen = millis();
    s_deadline = 0;
    JET_LOG("ble: connected %s\n", info.getAddress().toString().c_str());
  }
  void onDisconnect(NimBLEServer *srv, NimBLEConnInfo &info, int reason) override {
    JET_LOG("ble: disconnected reason=%d\n", reason);
    if (s_user_stop) {
      s_state = BLE_UI_OFF;
      return;
    }
    s_state = BLE_UI_LOOKING;
    s_deadline = 0;  // после разрыва ждём телефон без окна
    s_restart_at = millis() + 300;  // из колбэка стека — только флаг
  }
};

class RxCB : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic *c, NimBLEConnInfo &info) override {
    std::string v = c->getValue();
    s_last_seen = millis();
    if (!s_q) return;
    static char line[BLE_LINE];
    static size_t n;
    for (char ch : v) {
      if (ch == '\n' || ch == '\r') {
        if (n) {
          line[n] = 0;
          BleLine l{};
          strlcpy(l.s, line, sizeof(l.s));
          xQueueSend(s_q, &l, 0);
          n = 0;
        }
      } else if (n < sizeof(line) - 1) {
        line[n++] = ch;
      }
    }
  }
};
static SrvCB s_srv_cb;
static RxCB s_rx_cb;

static bool ble_init() {
  if (s_inited) return true;
  if (!s_q) {
    // 32 строки по 512 байт — 16 КБ. Держим их в PSRAM, а очередь
    // создаём статически: управляющая структура остаётся во внутренней RAM.
    bool psram_queue = false;
    auto storage = jet::mem::Block::create(sizeof(BleLine) * 32);
    if (storage) {
      s_q_store = std::move(*storage);
      s_q = xQueueCreateStatic(32, sizeof(BleLine),
                               static_cast<uint8_t *>(s_q_store.data()), &s_q_ctl);
      psram_queue = s_q != nullptr;
    }
    if (!s_q) s_q = xQueueCreate(32, sizeof(BleLine));  // fallback: internal RAM
    JET_LOG("ble: queue %u bytes %s\n", (unsigned)(sizeof(BleLine) * 32),
            psram_queue ? "PSRAM" : "internal");
  }
  if (!s_q) return false;
  NimBLEDevice::init(BLE_NAME);
  NimBLEDevice::setMTU(517);
  s_srv = NimBLEDevice::createServer();
  if (!s_srv) return false;
  s_srv->setCallbacks(&s_srv_cb);
  auto *svc = s_srv->createService(BLE_SERVICE);
  s_rx = svc->createCharacteristic(BLE_RX, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  s_tx = svc->createCharacteristic(BLE_TX, NIMBLE_PROPERTY::NOTIFY);
  s_rx->setCallbacks(&s_rx_cb);
  auto *adv = NimBLEDevice::getAdvertising();
  adv->addServiceUUID(BLE_SERVICE);
  adv->enableScanResponse(true);
  adv->setAppearance(0x00C0);
  adv->setMinInterval(160);
  adv->setMaxInterval(320);
  s_inited = true;
  JET_LOG("ble: init, free internal %u KB\n", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
  return true;
}

void ble_ui_pair() {
  if (!ble_init()) return;
  s_user_stop = false;
  s_restart_at = 0;
  NimBLEDevice::startAdvertising();
  s_state = BLE_UI_LOOKING;
  s_deadline = millis() + BLE_PAIR_S * 1000;
  JET_LOG("ble: advertising as %s\n", BLE_NAME);
}

void ble_ui_autostart() {
  if (!ble_init()) return;
  s_user_stop = false;
  s_restart_at = 0;
  NimBLEDevice::startAdvertising();
  s_state = BLE_UI_LOOKING;
  s_deadline = 0;
  JET_LOG("ble: autostart advertising\n");
}

void ble_ui_cancel() {
  if (!s_inited) return;
  s_user_stop = true;
  NimBLEDevice::stopAdvertising();
  if (s_srv) {
    auto peers = s_srv->getPeerDevices();
    for (auto h : peers) s_srv->disconnect(h);
  }
  s_state = BLE_UI_OFF;
  s_deadline = 0;
}

void ble_ui_unpair() {
  if (!s_inited) return;
  s_user_stop = true;
  NimBLEDevice::stopAdvertising();
  if (s_srv) {
    auto peers = s_srv->getPeerDevices();
    for (auto h : peers) s_srv->disconnect(h);
  }
  s_state = BLE_UI_OFF;
  s_deadline = 0;
}

int ble_ui_state() { return s_state; }
int ble_ui_left_s() {
  if (s_state != BLE_UI_LOOKING || !s_deadline) return 0;
  const int32_t d = (int32_t)(s_deadline - millis());
  return d > 0 ? (d + 999) / 1000 : 0;
}
int ble_ui_since_s() {
  if (!s_last_seen) return -1;
  return (int32_t)(millis() - s_last_seen) / 1000;
}

void ble_set_media_sink(BleMediaState sink) {
  s_media_sink = sink;
}

void ble_set_notify_sink(BleNotifySink sink) {
  s_notify_sink = sink;
}

void ble_set_timeout_sink(BleTimeoutSink sink) {
  s_timeout_sink = sink;
}

void ble_set_power_save_sink(BlePowerSink sink) {
  s_power_sink = sink;
}

static void ble_send_raw(const char *json) {
  if (!s_tx || s_state != BLE_UI_CONNECTED || !json) return;
  JET_LOG("ble tx: %s\n", json);
  s_tx->setValue((const uint8_t *)json, strlen(json));
  s_tx->notify();
}

void ble_media_send(const char *cmd) {
  if (!cmd) return;
  char out[80];
  const int n = snprintf(out, sizeof(out), "{\"cmd\":\"%s\"}\n", cmd);
  if (n > 0 && n < (int)sizeof(out)) ble_send_raw(out);
}

void ble_media_send_vol(int vol) {
  char out[64];
  if (vol < 0) vol = 0;
  if (vol > 100) vol = 100;
  snprintf(out, sizeof(out), "{\"cmd\":\"media_vol_set\",\"vol\":%d}\n", vol);
  ble_send_raw(out);
}

void ble_media_send_seek(int pos_ms) {
  char out[64];
  if (pos_ms < 0) pos_ms = 0;
  snprintf(out, sizeof(out), "{\"cmd\":\"media_seek\",\"pos\":%d}\n", pos_ms);
  ble_send_raw(out);
}

void ble_service_tick() {
  if (s_restart_at && (int32_t)(millis() - s_restart_at) >= 0) {
    s_restart_at = 0;
    if (!s_user_stop && s_state != BLE_UI_CONNECTED) NimBLEDevice::startAdvertising();
  }
  if (s_state == BLE_UI_LOOKING && s_deadline && (int32_t)(millis() - s_deadline) >= 0) {
    JET_LOG("ble: pairing window expired\n");
    ble_ui_cancel();
  }
}

static void reply(JsonDocument &d, int id, bool ok) {
  d["id"] = id;
  d["ok"] = ok;
  send_json(d);
}

static int b64_decode(const char *s, uint8_t *out, int max) {
  int val = 0, bits = -8, n = 0;
  for (; *s; s++) {
    const char c = *s;
    int d;
    if (c >= 'A' && c <= 'Z') d = c - 'A';
    else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
    else if (c >= '0' && c <= '9') d = c - '0' + 52;
    else if (c == '+') d = 62;
    else if (c == '/') d = 63;
    else if (c == '=') break;
    else continue;
    val = (val << 6) | d;
    bits += 6;
    if (bits >= 0) {
      if (n < max) out[n++] = (uint8_t)((val >> bits) & 0xFF);
      bits -= 8;
    }
  }
  return n;
}

static void handle_line(const char *s) {
  JsonDocument d;
  if (deserializeJson(d, s) != DeserializationError::Ok) {
    JsonDocument r;
    r["ok"] = false;
    r["err"] = "json";
    send_json(r);
    return;
  }
  const int id = d["id"] | 0;
  const char *cmd = d["cmd"] | "";
  if (!cmd[0]) return;
  // Не логируем art_data: одна строка содержит ~430 символов base64 и
  // задерживает приём сильнее, чем сам BLE-обмен.
  if (strcmp(cmd, "art_data") != 0) JET_LOG("ble rx: %s\n", s);

  if (!strcmp(cmd, "ping")) {
    JsonDocument r;
    r["fw"] = "1.0.0-fast";
    const JetBattery b = jet_battery();
    if (b.ok) r["batt"] = b.percent;
    r["ps"] = ui_power_save_state();
    reply(r, id, true);
  } else if (!strcmp(cmd, "brightness")) {
    if (ui_brightness_locked()) {
      JsonDocument r;
      r["err"] = "flashlight";
      reply(r, id, false);
    } else {
      int v = d["v"] | -1;
      if (v < 20) v = 20;
      if (v > 255) v = 255;
      jet_brightness((uint8_t)v);
      JsonDocument r;
      reply(r, id, true);
    }
  } else if (!strcmp(cmd, "time_sync")) {
    const long long t = d["unix"] | 0LL;
    if (t > 1735689600LL) {
      const timeval tv = {(time_t)t, 0};
      settimeofday(&tv, nullptr);
    }
    const int tz = d["tz"] | 0;  // секунды к востоку от UTC
    if (d["tz"].is<int>()) {
      char tzs[24];
      const int a = tz < 0 ? -tz : tz;
      snprintf(tzs, sizeof(tzs), "UTC%c%d:%02d", tz >= 0 ? '-' : '+', a / 3600, (a % 3600) / 60);
      setenv("TZ", tzs, 1);
      tzset();
    }
    JsonDocument r;
    reply(r, id, true);
  } else if (!strcmp(cmd, "bt")) {
    const bool on = d["on"] | true;
    JsonDocument r;
    reply(r, id, true);
    if (on) ble_ui_pair();
    else ble_ui_cancel();
  } else if (!strcmp(cmd, "media_state")) {
    if (s_media_sink)
      s_media_sink(d["title"] | "", d["artist"] | "", d["playing"] | false, d["vol"] | 0, d["vol_max"] | 0, d["pos"] | 0, d["dur"] | 0);
    JsonDocument r;
    reply(r, id, true);
  } else if (!strcmp(cmd, "timeout")) {
    const int sec = d["s"] | 0;
    if (s_timeout_sink) s_timeout_sink(sec);
    JsonDocument r;
    reply(r, id, true);
  } else if (!strcmp(cmd, "power_save")) {
    const bool on = d["on"] | false;
    if (s_power_sink) s_power_sink(on);
    JsonDocument r;
    r["ps"] = on;
    reply(r, id, true);
  } else if (!strcmp(cmd, "notify")) {
    if (s_notify_sink)
      s_notify_sink(d["app"] | "App", d["title"] | "", d["body"] | "", d["ico"] | "app");
    JsonDocument r;
    reply(r, id, true);
  } else if (!strcmp(cmd, "art_begin")) {
    art_begin(d["w"] | 64, d["h"] | 64);
    JsonDocument r;
    reply(r, id, true);
  } else if (!strcmp(cmd, "art_data")) {
    const int off = d["off"] | 0;
    uint8_t buf[512];
    const int n = b64_decode(d["data"] | "", buf, sizeof(buf));
    const bool ok = art_data(off, buf, n);
    if (!(d["noreply"] | false)) {
      JsonDocument r;
      if (!ok) r["err"] = "art";
      reply(r, id, ok);
    }
  } else if (!strcmp(cmd, "art_end")) {
    art_end();
    JsonDocument r;
    reply(r, id, true);
  } else if (!strcmp(cmd, "art_clear")) {
    art_clear();
    JsonDocument r;
    reply(r, id, true);
  } else if (!strcmp(cmd, "alarm_get")) {
    JsonDocument r;
    JsonArray arr = r["alarms"].to<JsonArray>();
    const uint16_t m = alarm_minutes();
    for (int i = 0; i < 5; i++) {
      JsonObject o = arr.add<JsonObject>();
      o["idx"] = i;
      o["en"] = (i == 0) ? alarm_enabled() : false;
      o["h"] = (i == 0) ? m / 60 : 0;
      o["m"] = (i == 0) ? m % 60 : 0;
      o["days"] = (i == 0) ? alarm_days() : 0;
      o["snooze"] = (i == 0) ? alarm_snooze_min() : 0;
    }
    reply(r, id, true);
  } else if (!strcmp(cmd, "alarm_set")) {
    const int idx = d["idx"] | 0;
    if (idx == 0) {
      const int h = d["h"] | 7;
      const int m = d["m"] | 0;
      if (h >= 0 && h < 24 && m >= 0 && m < 60) alarm_set_minutes((uint16_t)(h * 60 + m));
      if (d["days"].is<int>()) alarm_set_days((uint8_t)(d["days"] | jetalarm::DAYS_ALL));
      if (d["snooze"].is<int>()) alarm_set_snooze((uint8_t)(d["snooze"] | 10));
      alarm_set_enabled(d["en"] | true);
      alarm_flush();
    }
    JsonDocument r;
    reply(r, id, true);
  } else if (!strcmp(cmd, "steps_set")) {
    const uint32_t n = d["steps"] | 0u;
    steps_set_today(n);
    JsonDocument r;
    reply(r, id, true);
  } else if (!strcmp(cmd, "steps")) {
    int32_t keys[7];
    uint32_t counts[7];
    const int n = steps_history(keys, counts, 7);
    JsonDocument r;
    JsonArray arr = r["days"].to<JsonArray>();
    for (int i = 0; i < n; i++) {
      const int y = keys[i] / 400, yd = keys[i] % 400;
      struct tm t = {};
      t.tm_year = y - 1900;
      t.tm_mon = 0;
      t.tm_mday = 1 + yd;
      t.tm_hour = 12;
      const time_t tt = mktime(&t);
      struct tm o;
      localtime_r(&tt, &o);
      char ymd[16];
      snprintf(ymd, sizeof(ymd), "%04d-%02d-%02d", o.tm_year + 1900, o.tm_mon + 1, o.tm_mday);
      JsonObject d2 = arr.add<JsonObject>();
      d2["ymd"] = ymd;
      d2["steps"] = counts[i];
    }
    reply(r, id, true);
  } else {
    JsonDocument r;
    r["err"] = "unsupported";
    reply(r, id, false);
  }
}

void ble_debug_line(const char *json) {
  s_dbg_serial = true;
  handle_line(json);
  s_dbg_serial = false;
}

void ble_service_poll() {
  if (!s_q) return;
  BleLine l;
  while (xQueueReceive(s_q, &l, 0) == pdTRUE) handle_line(l.s);
}

#include "BleService.h"
#include "Protocol.h"         
#include "Database.h"
#include "PowerManager.h"
#include "AppManager.h"
#include "CrashLog.h"
#include "hal/hw.h"            
#include <NimBLEDevice.h>
#include <WiFi.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <string>
#include "core/SurvivalMode.hpp"
#include "core/WorkerPool.h"

static NimBLEServer*         s_srv  {nullptr};
static NimBLECharacteristic* s_tx   {nullptr};
static NimBLECharacteristic* s_rx   {nullptr};



struct BleLine { char s[256]; };
static QueueHandle_t s_q  {nullptr};

// ---------------------------------------------------------------------------
//  BLE TX
// ---------------------------------------------------------------------------
//  notify() может блокироваться на десятки миллисекунд (стек занят, телефон
//  не подтверждает). Раньше это происходило в loopTask и напрямую
//  останавливало LVGL (а в sendJson() — ещё и с delay(15) до 300 мс).
//  Теперь все исходящие сообщения складываются в очередь, а отправляет их
//  отдельная задача на core 0.
// ---------------------------------------------------------------------------
struct TxMsg { char* data; size_t len; };
static QueueHandle_t s_tx_q = nullptr;
static TaskHandle_t  s_tx_task = nullptr;

static void ble_tx_task(void*) {
    TxMsg m{};
    while (true) {
        if (xQueueReceive(s_tx_q, &m, portMAX_DELAY) != pdPASS) continue;
        if (!m.data) continue;

        if (s_tx && BleService::inst().active()) {
            const size_t chunk = 240;
            size_t off = 0;
            while (off < m.len) {
                size_t n = (m.len - off < chunk) ? (m.len - off) : chunk;
                s_tx->setValue(reinterpret_cast<const uint8_t*>(m.data + off), n);
                // 3 попытки × 8 мс — если стек занят, дропаем, телефон переспросит
                bool ok = false;
                for (int i = 0; i < 3; ++i) {
                    if (s_tx->notify()) { ok = true; break; }
                    vTaskDelay(pdMS_TO_TICKS(8));
                }
                if (!ok) {
                    Serial.printf("[BLE] notify drop off=%u\n", (unsigned)off);
                    break;
                }
                off += n;
            }
        }
        free(m.data);
    }
}

static void ble_tx_start()
{
    if (s_tx_task) return;

    if (!s_tx_q) s_tx_q = xQueueCreate(8, sizeof(TxMsg));
    if (!s_tx_q) {
        Serial.println("[BLE] tx queue alloc failed");
        return;
    }

    if (xTaskCreatePinnedToCore(ble_tx_task, "ble_tx", 5 * 1024,
                                nullptr, 4, &s_tx_task, /*core*/ 0) != pdPASS) {
        Serial.println("[BLE] tx task create failed");
        s_tx_task = nullptr;
    }
}

static bool ble_enqueue(const char* data, size_t len)
{
    if (!s_tx_q || !s_tx || !data) return false;

    char* copy = static_cast<char*>(malloc(len + 1));
    if (!copy) return false;
    memcpy(copy, data, len);
    copy[len] = 0;

    TxMsg m{copy, len};
    if (xQueueSend(s_tx_q, &m, 0) != pdPASS) {
        free(copy);
        Serial.println("[BLE] tx queue full, drop");
        return false;
    }
    return true;
}

void ble_set_active(bool on) { /* no-op, активность ведётся через PowerManager */ }

class SrvCB : public NimBLEServerCallbacks {
    void onConnect(NimBLEServer* s, NimBLEConnInfo& info) override {
        Serial.printf("[BLE] connected addr=%s\n",
                      info.getAddress().toString().c_str());
        s->updateConnParams(info.getConnHandle(), 24, 40, 0, 500);
    }
    void onDisconnect(NimBLEServer* s, NimBLEConnInfo& info, int reason) override {
        Serial.printf("[BLE] disconnected reason=%d\n", reason);
        // Этот колбэк выполняется в задаче стека NimBLE: спать здесь 300 мс
        // нельзя — задерживается весь BLE-стек. Перезапуск рекламы
        // откладываем в фоновый lane.
        if (!worker::post_bg([]() {
                vTaskDelay(pdMS_TO_TICKS(300));
                NimBLEDevice::startAdvertising();
            })) {
            NimBLEDevice::startAdvertising();
        }
    }
};
static SrvCB s_srv_cb;

BleService& BleService::inst() { static BleService m; return m; }

class RxCB : public NimBLECharacteristicCallbacks {
    void onWrite(NimBLECharacteristic* c, NimBLEConnInfo&) override {
        std::string v = c->getValue();
        auto& s = BleService::inst();
        for (char ch : v) {
            if (ch == '\n' || ch == '\r') {
                if (s._line_len > 0) {
                    s._line[s._line_len] = 0;
                    s.feedLine(s._line);
                    s._line_len = 0;
                }
            } else if (s._line_len < sizeof(s._line) - 1) {
                s._line[s._line_len++] = ch;
            }
        }
    }
};
static RxCB s_rx_cb;

void BleService::begin(const char* name)
{
    NimBLEDevice::init(name);
    NimBLEDevice::setMTU(247);
    s_srv = NimBLEDevice::createServer();
    s_srv->setCallbacks(&s_srv_cb);

    auto* svc = s_srv->createService(proto::SERVICE_UUID);
    s_rx = svc->createCharacteristic(proto::RX_UUID,
              NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
    s_tx = svc->createCharacteristic(proto::TX_UUID,
              NIMBLE_PROPERTY::NOTIFY);
    s_rx->setCallbacks(&s_rx_cb);

    auto* adv = NimBLEDevice::getAdvertising();
    adv->addServiceUUID(proto::SERVICE_UUID);
    adv->enableScanResponse(true);
    adv->setMinInterval(160);
    adv->setMaxInterval(320);
    NimBLEDevice::startAdvertising();

    ble_tx_start();
    _active = true;
}

void BleService::end()
{
    _active = false;
    if (s_srv) {
        auto peers = s_srv->getPeerDevices();
        for (auto h : peers) s_srv->disconnect(h);
    }
    NimBLEDevice::stopAdvertising();
    // НЕ deinit — оставляем стек живым, чтобы begin() снова работал
}

void BleService::_sendJson(JsonDocument& doc) {
    if (!_active || !s_tx) return;
    String out;
    serializeJson(doc, out);
    out += '\n';
    ble_enqueue(out.c_str(), out.length());
}

void BleService::feedLine(const char* s)
{
    if (!s_q) s_q = xQueueCreate(6, sizeof(BleLine));   
    BleLine l{}; strlcpy(l.s, s, sizeof(l.s));
    xQueueSend(s_q, &l, 0);                            
}

void BleService::poll()                                   // из loop(), т.е. из основного потока
{
    if (!s_q) return;
    BleLine l;
    while (xQueueReceive(s_q, &l, 0) == pdTRUE) {
        CRASH_MARK("ble.cmd");
        _handleLine(l.s);
    }
}

// events...
void BleService::eventStep(uint32_t total) {
    JsonDocument d; d["ev"]="step"; d["total"]=total; _sendJson(d);
}
void BleService::eventBattery(uint8_t pct, bool low) {
    JsonDocument d; d["ev"]="batt"; d["pct"]=pct; d["low"]=low; _sendJson(d);
}
void BleService::eventTrainingStart(const char* t, uint32_t ts) {
    JsonDocument d; d["ev"]="training_start"; d["type"]=t; d["ts"]=ts; _sendJson(d);
}
void BleService::eventTrainingEnd(uint32_t id, uint32_t s, uint32_t dist, uint32_t dur) {
    JsonDocument d; d["ev"]="training_end";
    d["id"]=id; d["steps"]=s; d["dist"]=dist; d["dur"]=dur; _sendJson(d);
}
void BleService::eventAlarm(uint8_t idx) {
    JsonDocument d; d["ev"]="alarm"; d["idx"]=idx; _sendJson(d);
}

// --- реплай ---
static void reply(JsonDocument& d, int id, bool ok)
{
    d["id"] = id; d["ok"] = ok;
    BleService::inst().sendJson(d);
}

void BleService::_handleLine(const char* s)
{
    JsonDocument d;
    if (deserializeJson(d, s) != DeserializationError::Ok) {
        Serial.printf("[BLE] bad json (%u): '%s'\n", (unsigned)strlen(s), s);
        JsonDocument r; r["ok"]=false; r["err"]="json"; sendJson(r);
        return;
    }

    int id = d["id"] | 0;
    const char* cmd = d["cmd"] | "";

    // Android BLE стек иногда шлёт пустые keepalive-пакеты
    if (!cmd[0] && id <= 0) {
        Serial.printf("[BLE] empty pkt (%u): '%s'\n", (unsigned)strlen(s), s);
        return;
    }

    Serial.printf("[BLE] rx cmd='%s' id=%d screen_off=%d\n",
              cmd, id, (int)PowerManager::inst().isScreenOff());
    auto& db = Database::inst();
    auto& cfg = db.config();

    if (!strcmp(cmd, "ping")) {
        JsonDocument r;
        r["fw"]   = proto::FIRMWARE_VER;
        r["batt"] = PowerManager::inst().batteryPct();
        r["ps"]   = cfg.power_save;
        reply(r, id, true);
    }
    else if (!strcmp(cmd, "wifi")) {
        const char* ssid = d["ssid"] | "";
        const char* pwd  = d["pwd"]  | "";
        strlcpy(cfg.wifi_ssid, ssid, sizeof(cfg.wifi_ssid));
        strlcpy(cfg.wifi_pwd,  pwd,  sizeof(cfg.wifi_pwd));
        cfg.wifi_on = true;
        db.saveConfig();

        // WiFi.begin()/стек могут занять сотни миллисекунд — не в loopTask.
        std::string s_ssid(cfg.wifi_ssid);
        std::string s_pwd(cfg.wifi_pwd);
        if (!worker::post_bg([s_ssid, s_pwd]() {
                wifi_conn_params_t p;
                p.ssid = s_ssid;
                p.password = s_pwd;
                hw_set_wifi_connect(p);
            })) {
            wifi_conn_params_t p;
            p.ssid = cfg.wifi_ssid;
            p.password = cfg.wifi_pwd;
            hw_set_wifi_connect(p);
        }

        JsonDocument r; reply(r, id, true);
    }
    else if (!strcmp(cmd, "wifi_off")) {
        cfg.wifi_on = false;
        db.saveConfig();
        worker::post_bg([]() { WiFi.disconnect(true); });
        JsonDocument r; reply(r, id, true);
    }
    else if (!strcmp(cmd, "bt")) {
        bool on = d["on"] | true;
        cfg.bt_on = on; db.saveConfig();
        JsonDocument r; reply(r, id, true);
        if (!on) {
            lv_timer_t* t = lv_timer_create([](lv_timer_t* t){
                BleService::inst().end();
                PowerManager::inst().setBtActive(false);
                lv_timer_del(t);
            }, 300, nullptr);
            lv_timer_set_repeat_count(t, 1);
        }
    }
    else if (!strcmp(cmd, "city")) {
        strlcpy(cfg.city, d["name"] | "Moscow", sizeof(cfg.city));
        cfg.lat = d["lat"] | 55.75f;
        cfg.lon = d["lon"] | 37.62f;
        db.saveConfig();
        JsonDocument r; reply(r, id, true);
    }
    else if (!strcmp(cmd, "brightness")) {
        cfg.brightness = d["v"] | 128;
        bool off = PowerManager::inst().isScreenOff();
        if (!off) {
            hw_set_disp_backlight(cfg.brightness);
        }
        db.saveConfig();

        Serial.printf("[BLE] brightness=%u screen_off=%d -> %s\n",
                    (unsigned)cfg.brightness, (int)off,
                    off ? "deferred (will apply on wake)" : "applied");

        JsonDocument r; reply(r, id, true);
    }
    else if (!strcmp(cmd, "timeout")) {
        cfg.disp_timeout_s = d["s"] | 15;
        PowerManager::inst().setScreenTimeout(cfg.disp_timeout_s * 1000UL);
        db.saveConfig();
        JsonDocument r; reply(r, id, true);
    }
    else if (!strcmp(cmd, "alarm_set")) {
        int idx = d["idx"] | 0;
        if (idx >= 0 && idx < 5) {
            cfg.alarms[idx].enabled   = d["en"] | false;
            cfg.alarms[idx].hour      = d["h"]  | 0;
            cfg.alarms[idx].minute    = d["m"]  | 0;
            cfg.alarms[idx].days_mask = d["days"] | 0;
            db.saveConfig();
            JsonDocument r; reply(r, id, true);
        } else {
            JsonDocument r; reply(r, id, false);
        }
    }
    else if (!strcmp(cmd, "alarm_get")) {
        JsonDocument r;
        JsonArray arr = r["alarms"].to<JsonArray>();
        for (int i = 0; i < 5; i++) {
            JsonObject o = arr.add<JsonObject>();
            o["idx"]=i;
            o["en"] =cfg.alarms[i].enabled;
            o["h"]  =cfg.alarms[i].hour;
            o["m"]  =cfg.alarms[i].minute;
            o["days"]=cfg.alarms[i].days_mask;
        }
        reply(r, id, true);
    }
    else if (!strcmp(cmd, "notify")) {
        extern void app_notifications_push(const char*, const char*,
                                           const char*, const char*);
        app_notifications_push(d["app"]   | "App",
                                d["title"] | "",
                                d["body"]  | "",
                                d["ico"]   | "");
        JsonDocument r; reply(r, id, true);
    }
    else if (!strcmp(cmd, "media_state")) {
        extern void app_music_set_state(const char*, const char*,
                                         bool, int, int);
        app_music_set_state(d["title"]   | "",
                            d["artist"]  | "",
                            d["playing"] | false,
                            d["vol"]     | 0,
                            d["vol_max"] | 0);
        JsonDocument r; reply(r, id, true);
    }
    else if (!strcmp(cmd, "steps")) {
        uint16_t days = d["days"] | 7;
        // Чтение JSON с FFat — в фон, ответ уйдёт из worker'а.
        if (!worker::post_bg([days, id]() {
                auto list = Database::inst().stepsRange(days);
                JsonDocument r;
                JsonArray arr = r["days"].to<JsonArray>();
                for (auto& sd : list) {
                    JsonObject o = arr.add<JsonObject>();
                    o["ymd"] = sd.ymd; o["steps"] = sd.steps;
                }
                r["id"] = id; r["ok"] = true;
                BleService::inst().sendJson(r);
            })) {
            auto list = db.stepsRange(days);
            JsonDocument r;
            JsonArray arr = r["days"].to<JsonArray>();
            for (auto& sd : list) {
                JsonObject o = arr.add<JsonObject>();
                o["ymd"] = sd.ymd; o["steps"] = sd.steps;
            }
            reply(r, id, true);
        }
    }
    else if (!strcmp(cmd, "training_list")) {
        if (!worker::post_bg([id]() {
                auto list = Database::inst().trainingList();
                JsonDocument r;
                JsonArray arr = r["items"].to<JsonArray>();
                for (auto& t : list) {
                    JsonObject o = arr.add<JsonObject>();
                    o["id"]=t.id; o["type"]=t.type; o["start"]=t.start_ts;
                    o["dur"]=t.duration_s; o["steps"]=t.steps; o["dist"]=t.distance_m;
                }
                r["id"] = id; r["ok"] = true;
                BleService::inst().sendJson(r);
            })) {
            auto list = db.trainingList();
            JsonDocument r;
            JsonArray arr = r["items"].to<JsonArray>();
            for (auto& t : list) {
                JsonObject o = arr.add<JsonObject>();
                o["id"]=t.id; o["type"]=t.type; o["start"]=t.start_ts;
                o["dur"]=t.duration_s; o["steps"]=t.steps; o["dist"]=t.distance_m;
            }
            reply(r, id, true);
        }
    }
    else if (!strcmp(cmd, "training_clear")) {
        uint32_t tid = d["tid"] | 0;
        worker::post_bg([tid, id]() {
            Database::inst().trainingClear(tid);
            JsonDocument r; r["id"] = id; r["ok"] = true;
            BleService::inst().sendJson(r);
        });
    }
    else if (!strcmp(cmd, "time_sync")) {
        time_t ts       = (time_t)(uint32_t)(d["unix"] | 0u);
        int    tz_sec   = d["tz"] | (int)(cfg.tz_offset_min * 60);

        if (ts < 1700000000) {           // мусор / не выставлено
            JsonDocument r; r["ok"] = false; r["err"] = "bad unix";
            reply(r, id, false);
            return;
        }

        time_t local_unix = ts + (time_t)tz_sec;
        struct tm local;
        gmtime_r(&local_unix, &local);

        Serial.printf("[TIME] rx unix=%ld tz=%ds -> %04d-%02d-%02d %02d:%02d:%02d\n",
                    (long)ts, tz_sec,
                    local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
                    local.tm_hour, local.tm_min, local.tm_sec);

        if (hw_get_device_online() & HW_RTC_ONLINE) {
            hw_rtc_set_tm(local);
        }

        // Дать datacache шанс перечитать RTC — иначе forceTodayFlush
        // увидит старый s_time. Один прямой вызов hw_get_date_time надёжнее,
        // чем ждать тикер.
        struct tm tt = {};
        hw_get_date_time(tt);
        if (tt.tm_year + 1900 >= 2024) {
            Database::inst().forceTodayFlush();
        }

        cfg.tz_offset_min = (int16_t)(tz_sec / 60);
        db.saveConfig();

        JsonDocument r;
        r["ok"]    = true;
        r["local"] = (uint32_t)local_unix;
        reply(r, id, true);
    }
    else if (!strcmp(cmd, "steps_set")) {
        uint32_t s = d["steps"] | 0u;
        db.setStepsToday(s);
        db.flushSteps();
        JsonDocument r; reply(r, id, true);
    }
    else if (!strcmp(cmd, "power_save")) {
        bool on = d["on"] | true;
        cfg.power_save = on;
        db.saveConfig();
        PowerManager::inst().setPowerSave(on);
        JsonDocument r; reply(r, id, true);
    }
    else if (!strcmp(cmd, "survival")) {
        bool on = d["on"] | true;
        if (on) {
            JsonDocument r;
            reply(r, id, true);
            // Пауза нужна, чтобы TX-задача успела отправить ответ. Раньше
            // delay(700) блокировал loopTask/LVGL.
            if (!worker::post_bg([]() {
                    vTaskDelay(pdMS_TO_TICKS(900));
                    survival::armAndReboot(); // never returns!
                })) {
                delay(900);
                survival::armAndReboot();
            }
        } else {
            survival::disarmFromPhone();
            JsonDocument r;
            reply(r, id, true);
        }
    }
    else {
        JsonDocument r; r["err"] = "unknown cmd";
        reply(r, id, false);
    }
}

// BleService.cpp — зеркалит механизм, которым уже пользуются
// eventTrainingStart/eventTrainingEnd, но без обёртки "ev"
void BleService::sendJson(const char* json) {
    if (!_active || !s_tx || !json) return;

    String line(json);
    line += '\n';
    ble_enqueue(line.c_str(), line.length());
}
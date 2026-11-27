#include "Database.h"
#include "core/DataCache.hpp"
#include "core/WorkerPool.h"
#include <FFat.h>
#include <ArduinoJson.h>
#include "PowerManager.h"
#include <freertos/FreeRTOS.h>
#include <algorithm>

static const char* F_CFG   = "/cfg.json";
static const char* F_STEPS = "/steps.json";
static const char* F_TRAIN = "/train.json";

Database& Database::inst() { static Database m; return m; }

// ---------------------------------------------------------------------------
//  helpers
// ---------------------------------------------------------------------------

static bool plausible_tm(const struct tm& t)
{
    int y = t.tm_year + 1900;
    return y >= 2024 && y <= 2035 &&
           t.tm_mon >= 0 && t.tm_mon <= 11 &&
           t.tm_mday >= 1 && t.tm_mday <= 31;
}

static void format_ymd(const struct tm& t, char out[11])
{
    snprintf(out, 11, "%04d-%02d-%02d",
             t.tm_year + 1900, t.tm_mon + 1, t.tm_mday);
}

// RAII-захват файлового мьютекса: FFat не любит параллельные открытия.
namespace {
struct FileLock {
    SemaphoreHandle_t m;
    bool held = false;
    explicit FileLock(SemaphoreHandle_t mux) : m(mux) {
        if (m) held = (xSemaphoreTake(m, pdMS_TO_TICKS(3000)) == pdTRUE);
    }
    ~FileLock() { if (held) xSemaphoreGive(m); }
    explicit operator bool() const { return held; }
};
}

// ---------------------------------------------------------------------------
//  begin
// ---------------------------------------------------------------------------

void Database::_applyDefaults()
{
    _cfg = UserConfig{};
    strncpy(_cfg.city, "Moscow", sizeof(_cfg.city)-1);
    _cfg.lat = 55.75f; _cfg.lon = 37.62f;
    _cfg.brightness    = 128;
    _cfg.keyboard_bl   = 128;
    _cfg.disp_timeout_s = 15;
    _cfg.bt_on   = true;
    _cfg.wifi_on = true;
    strlcpy(_cfg.wifi_ssid, "JetLegacy_Bus", sizeof(_cfg.wifi_ssid));
    strlcpy(_cfg.wifi_pwd,  "50504022",      sizeof(_cfg.wifi_pwd));
    _cfg.gps_on = true;
    _cfg.gps_time_sync = false;
    _cfg.tz_offset_min = 180;
    for (int i=0;i<5;i++) _cfg.alarms[i].enabled = false;
    _cfg.face_idx = 0;
    _cfg.sounds_on = true;
    _cfg.power_save = false;
}

void Database::begin()
{
    if (!FFat.begin(true)) {
        Serial.println("[DB] FFat mount failed, retrying with format");
        if (!FFat.begin(true)) {
            Serial.println("[DB] FFat mount failed twice — read-only mode, writes will fail");
        }
    }

    size_t total = FFat.totalBytes();
    if (total == 0) {
        Serial.println("[DB] FFat volume is 0 bytes — partition table mismatch or flash issue");
    } else {
        Serial.printf("[DB] FFat mounted: %u bytes total, %u used, %u free\n",
                      total, FFat.usedBytes(), total - FFat.usedBytes());
    }

    if (!_file_mux) _file_mux = xSemaphoreCreateMutex();

    _applyDefaults();

    // ---- cfg ----
    File f = FFat.open(F_CFG, FILE_READ);
    if (f) {
        JsonDocument doc;
        if (deserializeJson(doc, f) == DeserializationError::Ok) {
            strlcpy(_cfg.city, doc["city"] | "Moscow", sizeof(_cfg.city));
            _cfg.lat = doc["lat"] | 55.75f;
            _cfg.lon = doc["lon"] | 37.62f;
            _cfg.brightness     = doc["brightness"] | 128;
            _cfg.keyboard_bl    = doc["kb_bl"] | 128;
            _cfg.disp_timeout_s = doc["timeout"] | 15;
            _cfg.bt_on = doc["bt_on"] | true;
            _cfg.face_idx = doc["face_idx"] | 0;
            _cfg.wifi_on = doc["wifi_on"] | _cfg.wifi_on;
            strlcpy(_cfg.wifi_ssid, doc["wifi_ssid"] | _cfg.wifi_ssid, sizeof(_cfg.wifi_ssid));
            strlcpy(_cfg.wifi_pwd,  doc["wifi_pwd"]  | _cfg.wifi_pwd,  sizeof(_cfg.wifi_pwd));
            _cfg.gps_on        = doc["gps_on"]        | _cfg.gps_on;
            _cfg.gps_time_sync = doc["gps_time_sync"] | _cfg.gps_time_sync;
            _cfg.tz_offset_min = doc["tz_offset_min"] | _cfg.tz_offset_min;
            _cfg.sounds_on = doc["sounds_on"] | _cfg.sounds_on;
            _cfg.power_save = doc["power_save"] | _cfg.power_save;
            JsonArray arr = doc["alarms"].as<JsonArray>();
            int i=0;
            for (JsonObject a : arr) {
                if (i>=5) break;
                _cfg.alarms[i].enabled  = a["en"] | false;
                _cfg.alarms[i].hour     = a["h"]  | 0;
                _cfg.alarms[i].minute   = a["m"]  | 0;
                _cfg.alarms[i].days_mask= a["d"]  | 0;
                i++;
            }
        }
        f.close();
    }

    // ---- день ----
    // RTC после потери питания может отдавать мусор (напр. 2040 год).
    // Не сеем таким временем _today_ymd — иначе каждый stepsToday() будет
    // ругаться "rollback" и считать шаги «в будущем».
    struct tm t{};
    hw_get_date_time(t);
    if (plausible_tm(t)) {
        format_ymd(t, _today_ymd);
        _steps_today = _loadStepsFileFor(_today_ymd);
        Serial.printf("[DB] today=%s steps=%u\n", _today_ymd, _steps_today);
    } else {
        _today_ymd[0] = 0;
        _steps_today = 0;
        Serial.println("[DB] RTC time invalid at boot — day will be adopted on first valid time");
    }

    if (_today_ymd[0] && !FFat.exists(F_STEPS)) {
        _persistSteps(_today_ymd, 0);
        Serial.println("[DB] steps.json seeded");
    }
}

// ---------------------------------------------------------------------------
//  config
// ---------------------------------------------------------------------------

std::string Database::_configJson() const
{
    JsonDocument doc;
    doc["city"]      = _cfg.city;
    doc["lat"]       = _cfg.lat;
    doc["lon"]       = _cfg.lon;
    doc["brightness"]= _cfg.brightness;
    doc["kb_bl"]     = _cfg.keyboard_bl;
    doc["timeout"]   = _cfg.disp_timeout_s;
    doc["bt_on"]     = _cfg.bt_on;
    doc["wifi_on"]   = _cfg.wifi_on;
    doc["wifi_ssid"] = _cfg.wifi_ssid;
    doc["wifi_pwd"]  = _cfg.wifi_pwd;
    doc["face_idx"]  = _cfg.face_idx;
    doc["gps_on"]        = _cfg.gps_on;
    doc["gps_time_sync"] = _cfg.gps_time_sync;
    doc["tz_offset_min"] = _cfg.tz_offset_min;
    doc["sounds_on"] = _cfg.sounds_on;
    doc["power_save"] = _cfg.power_save;

    JsonArray al = doc["alarms"].to<JsonArray>();
    for (int i=0;i<5;i++) {
        JsonObject a = al.add<JsonObject>();
        a["en"] = _cfg.alarms[i].enabled;
        a["h"]  = _cfg.alarms[i].hour;
        a["m"]  = _cfg.alarms[i].minute;
        a["d"]  = _cfg.alarms[i].days_mask;
    }

    std::string out;
    serializeJson(doc, out);
    return out;
}

void Database::_writeConfig(const char* data, size_t len)
{
    const char* TMP = "/cfg.tmp";

    FileLock lock(_file_mux);
    if (!lock) {
        Serial.println("[DB] save cfg: mutex timeout");
        return;
    }

    if (FFat.exists(TMP)) FFat.remove(TMP);
    File f = FFat.open(TMP, FILE_WRITE);
    if (!f) {
        Serial.println("[DB] save cfg: open failed");
        return;
    }
    size_t written = f.write(reinterpret_cast<const uint8_t*>(data), len);
    f.close();
    if (written != len) {
        Serial.printf("[DB] save cfg: short write %u/%u\n",
                      (unsigned)written, (unsigned)len);
        FFat.remove(TMP);
        return;
    }
    if (FFat.exists(F_CFG)) FFat.remove(F_CFG);
    if (!FFat.rename(TMP, F_CFG)) {
        Serial.println("[DB] save cfg: rename failed");
        FFat.remove(TMP);
    }
}

void Database::saveConfig()
{
    // Снимок делаем в вызывающем потоке — worker только пишет байты.
    std::string out = _configJson();

    // Захватываем копией (не move): если очередь переполнена, ниже нужен
    // исходный буфер для синхронной записи.
    if (!worker::post([out]() {
            Database::inst()._writeConfig(out.c_str(), out.size());
        })) {
        // Очередь переполнена — пишем синхронно, чтобы не потерять настройки.
        _writeConfig(out.c_str(), out.size());
    }
}

void Database::saveConfigNow()
{
    std::string out = _configJson();
    _writeConfig(out.c_str(), out.size());
}

// ---------------------------------------------------------------------------
//  steps
// ---------------------------------------------------------------------------

uint32_t Database::_loadStepsFileFor(const char* ymd)
{
    if (!ymd || !ymd[0]) return 0;

    FileLock lock(_file_mux);
    if (!lock) return 0;

    File f = FFat.open(F_STEPS, FILE_READ);
    if (!f) return 0;
    JsonDocument doc;
    uint32_t steps = 0;
    if (deserializeJson(doc, f) == DeserializationError::Ok) {
        steps = doc[ymd] | 0;
    }
    f.close();
    return steps;
}

void Database::_persistSteps(const char* ymd, uint32_t steps)
{
    if (!ymd || !ymd[0]) return;

    const char* TMP = "/steps.tmp";

    FileLock lock(_file_mux);
    if (!lock) {
        Serial.println("[DB] save steps: mutex timeout");
        return;
    }

    JsonDocument doc;
    File f = FFat.open(F_STEPS, FILE_READ);
    if (f) {
        auto err = deserializeJson(doc, f);
        f.close();
        if (err != DeserializationError::Ok) {
            Serial.printf("[DB] steps.json corrupted: %s\n", err.c_str());
            doc.clear();
        }
    }

    if (doc.size() > 30) {
        std::vector<std::string> keys;
        for (JsonPair kv : doc.as<JsonObject>()) keys.push_back(kv.key().c_str());
        std::sort(keys.begin(), keys.end());
        while (keys.size() > 30) {
            doc.remove(keys.front().c_str());
            keys.erase(keys.begin());
        }
    }
    doc[ymd] = steps;

    if (FFat.exists(TMP)) {
        if (!FFat.remove(TMP)) {
            Serial.println("[DB] steps tmp stale, remove failed");
        }
    }

    File t = FFat.open(TMP, FILE_WRITE);
    if (!t) {
        Serial.println("[DB] steps tmp open failed");
        return;
    }
    if (serializeJson(doc, t) == 0) {
        t.close(); FFat.remove(TMP);
        return;
    }
    t.close();

    if (FFat.exists(F_STEPS)) FFat.remove(F_STEPS);
    if (!FFat.rename(TMP, F_STEPS)) {
        Serial.println("[DB] steps rename failed");
        FFat.remove(TMP);
    }
}

void Database::_flushCurrentSteps()
{
    char ymd[11] = {0};
    uint32_t steps = 0;

    portENTER_CRITICAL(&_meta_mux);
    strlcpy(ymd, _today_ymd, sizeof(ymd));
    steps = _steps_today;
    portEXIT_CRITICAL(&_meta_mux);

    if (!ymd[0]) return;
    _persistSteps(ymd, steps);
}

void Database::flushSteps()
{
    // Коалесцируем: в очереди не должно быть больше одной записи счётчика.
    bool expected = false;
    if (!_steps_flush_queued.compare_exchange_strong(expected, true)) return;

    if (!worker::post([this]() {
            _steps_flush_queued = false;
            _flushCurrentSteps();
        })) {
        _steps_flush_queued = false;
        _flushCurrentSteps();
    }
}

void Database::_rolloverDay()
{
    if (!datacache::time_valid()) return;
    struct tm t = datacache::time();
    if (!plausible_tm(t)) return;

    char ymd[11];
    format_ymd(t, ymd);

    char  old_ymd[11] = {0};
    uint32_t old_steps = 0;
    bool  new_day  = false;
    bool  rollback = false;

    portENTER_CRITICAL(&_meta_mux);
    if (_today_ymd[0] == 0) {
        // Время впервые стало валидным (RTC потерял питание / был мусор).
        strlcpy(_today_ymd, ymd, sizeof(_today_ymd));
    } else {
        int cmp = strcmp(ymd, _today_ymd);
        if (cmp > 0) {
            strlcpy(old_ymd, _today_ymd, sizeof(old_ymd));
            old_steps = _steps_today;
            strlcpy(_today_ymd, ymd, sizeof(_today_ymd));
            _steps_today = 0;
            new_day = true;
        } else if (cmp < 0) {
            // Часы «поехали назад» (телефон синхронизировал время).
            // Раньше это игнорировалось навсегда: _today_ymd оставался в
            // будущем, и каждый вызов stepsToday() писал лог в UART.
            strlcpy(_today_ymd, ymd, sizeof(_today_ymd));
            if (strcmp(_rollback_logged, ymd) != 0) {
                strlcpy(_rollback_logged, ymd, sizeof(_rollback_logged));
                rollback = true;
            }
        }
    }
    portEXIT_CRITICAL(&_meta_mux);

    if (rollback) {
        Serial.printf("[DB] RTC moved back -> %s adopted\n", ymd);
    }
    if (new_day && old_ymd[0]) {
        // Прошлый день сохраняем отдельно: текущий счётчик уже обнулён.
        char keep[11];
        strlcpy(keep, old_ymd, sizeof(keep));
        uint32_t keep_steps = old_steps;
        if (!worker::post([keep, keep_steps]() {
                Database::inst()._persistSteps(keep, keep_steps);
            })) {
            _persistSteps(keep, keep_steps);
        }
    }
}

void Database::addSteps(uint32_t delta) {
    _rolloverDay();
    portENTER_CRITICAL(&_meta_mux);
    _steps_today += delta;
    portEXIT_CRITICAL(&_meta_mux);
}

uint32_t Database::stepsToday() {
    _rolloverDay();
    portENTER_CRITICAL(&_meta_mux);
    uint32_t v = _steps_today;
    portEXIT_CRITICAL(&_meta_mux);
    return v;
}

void Database::setStepsToday(uint32_t steps) {
    _rolloverDay();
    portENTER_CRITICAL(&_meta_mux);
    if (steps > _steps_today) {
        _steps_today = steps;
    }
    portEXIT_CRITICAL(&_meta_mux);
}

void Database::forceTodayFlush()
{
    _rolloverDay();
    flushSteps();
}

// ---------------------------------------------------------------------------
//  history
// ---------------------------------------------------------------------------

std::vector<StepDay> Database::stepsRange(uint16_t days_back)
{
    std::vector<StepDay> out;

    FileLock lock(_file_mux);
    if (!lock) return out;

    File f = FFat.open(F_STEPS, FILE_READ);
    if (!f) return out;
    JsonDocument doc;
    if (deserializeJson(doc, f) != DeserializationError::Ok) { f.close(); return out; }
    f.close();

    std::vector<std::string> keys;
    for (JsonPair kv : doc.as<JsonObject>()) keys.push_back(kv.key().c_str());
    std::sort(keys.begin(), keys.end());
    if (keys.size() > days_back) keys.erase(keys.begin(), keys.end() - days_back);

    for (auto& k : keys) {
        StepDay d{};
        strlcpy(d.ymd, k.c_str(), sizeof(d.ymd));
        d.steps = doc[k.c_str()] | 0;
        out.push_back(d);
    }
    return out;
}

// ---------------------------------------------------------------------------
//  trainings
// ---------------------------------------------------------------------------

uint32_t Database::trainingStart(const char* type)
{
    (void)type;
    return _next_training_id++;
}

void Database::trainingStop(uint32_t id, uint32_t dur_s, uint32_t steps, uint32_t dist_m)
{
    FileLock lock(_file_mux);
    if (!lock) {
        Serial.println("[DB] trainingStop: mutex timeout");
        return;
    }

    JsonDocument doc;
    File f = FFat.open(F_TRAIN, FILE_READ);
    if (f) { deserializeJson(doc, f); f.close(); }

    JsonArray arr = doc["items"].to<JsonArray>();
    JsonObject o = arr.add<JsonObject>();
    o["id"]    = id;
    o["type"]  = "walk";
    o["start"] = (uint32_t)time(nullptr);
    o["dur"]   = dur_s;
    o["steps"] = steps;
    o["dist"]  = dist_m;

    while (arr.size() > 200) arr.remove(0);

    f = FFat.open(F_TRAIN, FILE_WRITE);
    if (f) { serializeJson(doc, f); f.close(); }
}

std::vector<TrainingRecord> Database::trainingList()
{
    std::vector<TrainingRecord> out;

    FileLock lock(_file_mux);
    if (!lock) return out;

    File f = FFat.open(F_TRAIN, FILE_READ);
    if (!f) return out;
    JsonDocument doc;
    if (deserializeJson(doc, f) != DeserializationError::Ok) { f.close(); return out; }
    f.close();

    for (JsonObject o : doc["items"].as<JsonArray>()) {
        TrainingRecord r{};
        r.id         = o["id"]    | 0u;
        strlcpy(r.type, o["type"] | "walk", sizeof(r.type));
        r.start_ts   = o["start"] | 0u;
        r.duration_s = o["dur"]   | 0u;
        r.steps      = o["steps"] | 0u;
        r.distance_m = o["dist"]  | 0u;
        out.push_back(r);
    }
    return out;
}

void Database::trainingClear(uint32_t id)
{
    FileLock lock(_file_mux);
    if (!lock) return;

    JsonDocument doc;
    File f = FFat.open(F_TRAIN, FILE_READ);
    if (f) { deserializeJson(doc, f); f.close(); }

    if (id == 0) {
        doc["items"].clear();
    } else {
        JsonArray arr = doc["items"].as<JsonArray>();
        JsonArray keep = doc["items"].to<JsonArray>();
        keep.clear();
        for (JsonObject o : arr) {
            if ((o["id"] | 0u) != id) keep.add(o);
        }
    }
    f = FFat.open(F_TRAIN, FILE_WRITE);
    if (f) { serializeJson(doc, f); f.close(); }
}

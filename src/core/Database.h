#pragma once
#include <Arduino.h>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>
#include <time.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

struct StepDay {
    char ymd[11];
    uint32_t steps;
};

struct TrainingRecord {
    uint32_t id;
    char type[12];
    uint32_t start_ts;
    uint32_t duration_s;
    uint32_t steps;
    uint32_t distance_m;
};

struct AlarmEntry {
    bool enabled;
    uint8_t hour;
    uint8_t minute;
    uint8_t days_mask;
};

struct UserConfig {
    char city[32];
    float lat, lon;
    uint8_t brightness;
    uint8_t keyboard_bl;
    uint16_t disp_timeout_s;
    bool bt_on;
    char wifi_ssid[33];
    char wifi_pwd[65];
    bool wifi_on;
    AlarmEntry alarms[5];
    uint8_t face_idx = 0;
    bool    gps_on        = true;
    bool    gps_time_sync = false;
    int16_t tz_offset_min = 180;
    bool sounds_on = true;
    bool power_save = false;
    uint16_t goal{10'000};
};

class Database {
public:
    static Database& inst();
    void begin();

    void addSteps(uint32_t delta);
    uint32_t stepsToday();

    // Тяжёлые операции (FFat) — асинхронные: уходят в io-worker.
    void flushSteps();
    void saveConfig();

    // Синхронная запись конфига — только если данные критичны.
    void saveConfigNow();

    std::vector<StepDay> stepsRange(uint16_t days_back);

    uint32_t trainingStart(const char* type);
    void trainingStop(uint32_t id, uint32_t duration_s, uint32_t steps, uint32_t dist_m);
    std::vector<TrainingRecord> trainingList();
    void trainingClear(uint32_t id);

    UserConfig& config() { return _cfg; }
    void setStepsToday(uint32_t steps);

    void forceTodayFlush();

private:
    UserConfig _cfg{};
    uint32_t   _steps_today = 0;
    char       _today_ymd[11] = {0};
    char       _rollback_logged[11] = {0};
    uint32_t   _next_training_id = 1;

    SemaphoreHandle_t _file_mux = nullptr;
    portMUX_TYPE      _meta_mux = portMUX_INITIALIZER_UNLOCKED;

    std::atomic<bool> _steps_flush_queued{false};

    uint32_t _loadStepsFileFor(const char* ymd);
    void     _persistSteps(const char* ymd, uint32_t steps);
    void     _flushCurrentSteps();
    void     _writeConfig(const char* data, size_t len);
    std::string _configJson() const;

    void _rolloverDay();
    void _applyDefaults();
};

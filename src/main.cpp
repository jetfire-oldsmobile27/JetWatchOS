#include "hal/hw.h"

#include "apps/apps.h"
#include "apps/AppTask.h"
#include "core/AlarmManager.h"
#include "core/AppManager.h"
#include "core/BleService.h"
#include "core/CrashLog.h"
#include "core/Database.h"
#include "core/GpsLog.h"
#include "core/PowerManager.h"
#include "core/Protocol.h"
#include "core/DataCache.hpp"
#include "core/UiQueue.h"
#include "core/WorkerPool.h"
#include "ui/ui_common.h"
#include <FFat.h>
#include <LV_Helper.h>
#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
#include "core/SurvivalMode.hpp"
#include "ui/ui_splash.hpp"

#include <expected>

// ============================================================================
//  DMA-способный дисплей-прокси
// ============================================================================
//  Штатный beginLvglHelper(instance) для T-Watch S3 делает
//  board.useDMA() == false, поэтому LVGL получает draw-буферы в PSRAM.
//  Дальше esp_lcd на КАЖДУЮ SPI-транзакцию вынужден выделять внутренний
//  DMA-"bounce" буфер (setup_dma_priv_buffer), копировать туда пиксели и
//  освобождать. При фрагментации внутренней RAM heap_caps_aligned_alloc()
//  на 19–38 КБ падает:
//
//      spi_master: Failed to allocate priv TX buffer
//      lcd_panel.io.spi: spi transmit (queue) color failed
//      lcd_panel.st7789: panel_st7789_draw_bitmap: io tx color failed
//
//  Эти части кадра просто не доходят до панели — отсюда «замёрзшая»
//  половина экрана.
//
//  Прокси только переопределяет useDMA() -> true; сам beginLvglHelper
//  выделяет два буфера по (240*240/6)*2 = 19200 байт в MALLOC_CAP_DMA
//  (внутренняя RAM) и включает PARTIAL-режим. Тогда DMA работает напрямую
//  из буфера: без аллокаций в момент кадра, без memcpy из PSRAM и без
//  зависимости от фрагментации кучи.
// ============================================================================
class DmaDisplayProxy : public LilyGo_Display {
public:
    DmaDisplayProxy() : LilyGo_Display(SPI_DRIVER, /*full_refresh=*/false) {}

    // Если внутренней DMA-памяти на два буфера не хватает — откатываемся
    // к штатному PSRAM-пути (медленнее, но не assert() при старте).
    void setUseDma(bool on) { _use_dma = on; }

    void setRotation(uint8_t r) override { instance.setRotation(r); }
    uint8_t getRotation() override        { return instance.getRotation(); }

    void pushColors(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2,
                    uint16_t *color) override {
        instance.pushColors(x1, y1, x2, y2, color);
    }

    uint16_t width() override  { return instance.width(); }
    uint16_t height() override { return instance.height(); }

    uint8_t getPoint(int16_t *x, int16_t *y, uint8_t n) override {
        return instance.getPoint(x, y, n);
    }
    RotaryMsg_t getRotary() override { return instance.getRotary(); }
    int getKeyChar(char *c) override { return instance.getKeyChar(c); }

    bool hasTouch() override    { return instance.hasTouch(); }
    bool hasEncoder() override  { return instance.hasEncoder(); }
    bool hasKeyboard() override { return instance.hasKeyboard(); }
    void feedback(void *args) override { instance.feedback(args); }

    // Ключевое отличие от LilyGoDispSPI::useDMA() == false.
    bool useDMA() override { return _use_dma; }

private:
    bool _use_dma = true;
};

static DmaDisplayProxy g_lv_display;

// ============================================================================
//  BMA423 — педометр через IRQ (SENSOR_STEPS_UPDATED)
// ============================================================================
//  Опрос getPedometerCounter() в loop() — плохо:
//    * теряются события между опросами;
//    * на переполнении 0xFFFFFF -> 0 дельта считается неверно;
//    * параллельное чтение сбивает внутреннее окно счётчика в LilyGoLib.
//  Слушаем событие и считаем дельту через bma_step_delta().
//
#if defined(USING_BMA423_SENSOR)

#define BMA_STEP_MASK 0x00FFFFFFUL // счётчик BMA423 — 24-битный
#define BMA_STEP_MAX_DELTA 64u     // отсечка мусора I²C

static volatile uint32_t s_last_bma_steps = 0;
static bool s_bma_ready = false;

static bool bma_start() {
  uint32_t online = hw_get_device_online();
  Serial.printf("[BMA] online mask=0x%08lX, bma bit=%d\n",
                (unsigned long)online, (online & HW_BMA423_ONLINE) ? 1 : 0);

  if (!(online & HW_BMA423_ONLINE)) {
    Serial.println("[BMA] NOT ONLINE: проверь бит для BMA423 в LilyGoLib");
    return false;
  }

  bool a = instance.sensor.configAccelerometer();
  bool b = instance.sensor.enableAccelerometer();
  bool c = instance.sensor.enablePedometer();
  instance.sensor.enablePedometerIRQ();

  Serial.printf("[BMA] cfg=%d en=%d ped=%d\n", (int)a, (int)b, (int)c);

  s_last_bma_steps = instance.sensor.getPedometerCounter() & BMA_STEP_MASK;
  Serial.printf("[BMA] counter at boot=%lu\n", (unsigned long)s_last_bma_steps);

  return a && b && c;
}

// Корректная дельта 24-битного счётчика с учётом переполнения
static inline uint32_t bma_step_delta(uint32_t cur) {
  uint32_t prev = s_last_bma_steps;
  uint32_t delta;

  if (cur >= prev) {
    delta = cur - prev;
  } else {
    delta = (BMA_STEP_MASK + 1u) - prev + cur; // 0xFFFFFF -> 0x000000
  }
  s_last_bma_steps = cur;
  return delta;
}

static void on_sensor_event(DeviceEvent_t event, void *params, void *) {
  if (event != SENSOR_EVENT)
    return;

  switch (instance.getSensorEventType(params)) {

  case SENSOR_STEPS_UPDATED: {
    if (!s_bma_ready)
      return;

    uint32_t cur = instance.sensor.getPedometerCounter() & BMA_STEP_MASK;
    uint32_t delta = bma_step_delta(cur);

    if (delta == 0)
      return;
    if (delta > BMA_STEP_MAX_DELTA) {
      Serial.printf("[BMA] bogus delta=%lu ignored (cur=%lu)\n",
                    (unsigned long)delta, (unsigned long)cur);
      return;
    }

    Database::inst().addSteps(delta);

    // BLE-нотификация — не чаще раза в минуту
    static uint32_t last_notify = 0;
    uint32_t now = lv_tick_get();
    if (now - last_notify > 60000) {
      last_notify = now;
      BleService::inst().eventStep(Database::inst().stepsToday());
    }
    break;
  }

  case SENSOR_ACTIVITY_DETECTED:
  case SENSOR_TILT_DETECTED:
  case SENSOR_DOUBLE_TAP_DETECTED:
  case SENSOR_ANY_MOTION_DETECTED:
  default:
    break;
  }
}

#endif // USING_BMA423_SENSOR

// ============================================================================
//  PMU (коронка)
// ============================================================================
static void on_pmu_event(DeviceEvent_t, void *params, void *) {
  if (instance.getPMUEventType(params) != PMU_EVENT_KEY_CLICKED)
    return;
  AppManager::inst().onCrownClick();
}

// ============================================================================
//  Регистрация приложений
// ============================================================================
static void register_apps() {
  auto &m = AppManager::inst();
  m.registerApp("Steps", &img_monitoring, app_pedometer_make);
  m.registerApp("Music", &img_music, app_music_make);
  m.registerApp("Notifications", &img_notify, app_notifications_make);
  m.registerApp("Weather", &img_weather, app_weather_make);
  m.registerApp("Training", &img_run, app_training_make);
  m.registerApp("Alarm", &img_alarm, app_alarm_make);
  m.registerApp("Stopwatch", &img_timer, app_stopwatch_make);
  m.registerApp("Flashlight", &img_flash, app_flashlight_make);
  m.registerApp("IR", &img_test, app_ir_make);
  m.registerApp("Terminal", &img_test, app_terminal_make);
  m.registerApp("Settings", &img_settings, app_settings_make);
}

// ============================================================================
//  Синхронизация RTC с хоста по Serial (post-flash hook)
//  Формат:  "TS YYYY MM DD hh mm ss\n"  — локальное время
// ============================================================================
static void poll_serial_time_sync() {
  static char buf[48];
  static size_t len = 0;

  while (Serial.available()) {
    int ci = Serial.read();
    if (ci < 0)
      break;
    char c = (char)ci;

    if (c == '\r')
      continue;

    if (c == '\n') {
      buf[len] = 0;
      if (len > 3 && !strncmp(buf, "TS ", 3)) {
        int y, mo, d, h, mi, s;
        if (sscanf(buf + 3, "%d %d %d %d %d %d", &y, &mo, &d, &h, &mi, &s) ==
                6 &&
            y >= 2020 && y <= 2099 && mo >= 1 && mo <= 12 && d >= 1 &&
            d <= 31 && h >= 0 && h <= 23 && mi >= 0 && mi <= 59 && s >= 0 &&
            s <= 60) {
          struct tm t = {};
          t.tm_year = y - 1900;
          t.tm_mon = mo - 1;
          t.tm_mday = d;
          t.tm_hour = h;
          t.tm_min = mi;
          t.tm_sec = s;
          hw_rtc_set_tm(t);
          Serial.printf("[TIME] RTC set: "
                        "%04d-%02d-%02d %02d:%02d:%02d\n",
                        y, mo, d, h, mi, s);
        } else {
          Serial.println("[TIME] bad payload");
        }
      }
      len = 0;
    } else if (len < sizeof(buf) - 1) {
      buf[len++] = c;
    } else {
      len = 0; // overflow — сбрасываем буфер
    }
  }
}

// ============================================================================
//  setup / loop
// ============================================================================
void setup() {
  Serial.begin(115200);
  crash_init();

  // Инфраструктура многозадачности — до первого UI/фонового вызова.
  hw_i2c_begin();
  ui_queue_begin();
  worker::begin();

  instance.begin();
  instance.powerControl(POWER_RADIO, false);
  WiFi.mode(WIFI_OFF);

  // Сколько нужно LVGL: два PARTIAL-буфера по (w*h/6)*2 байт + запас.
  {
    size_t need = (size_t)instance.width() * instance.height() / 6 * 2 * 2 + 8 * 1024;
    size_t avail = heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    bool use_dma = avail >= need;
    g_lv_display.setUseDma(use_dma);
    Serial.printf("[LVGL] draw-buffers: need=%u dma_largest=%u -> %s\n",
                  (unsigned)need, (unsigned)avail,
                  use_dma ? "DMA(internal)" : "PSRAM fallback");
  }

  beginLvglHelper(g_lv_display);

  // ---- Splash с этого момента ----
  ui_splash_begin();
  ui_load_indicator_init();
  ui_splash_step("Display ready", 10);

  lv_display_t *d = lv_display_get_default();
  lv_draw_buf_t *db = lv_display_get_buf_active(d);
  Serial.printf("[LVGL] %dx%d  data=%p  data_size=%u  render_mode=%d dma_capable=%d\n",
                lv_display_get_horizontal_resolution(d),
                lv_display_get_vertical_resolution(d), db ? db->data : nullptr,
                db ? db->data_size : 0, lv_display_get_render_mode(d),
                (db && db->data) ? (int)esp_ptr_dma_capable(db->data) : 0);
  Serial.printf("[HEAP] boot: int=%u dma_largest=%u psram=%u\n",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL),
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

  ui_splash_step("Storage", 22);
  Database::inst().begin();

  ui_splash_step("Audio subsystem", 32);
  hw_audio_init();

  ui_splash_step("Background services", 45);
  datacache::begin();
  AlarmManager::inst().begin();
  crash_persist();
  gpslog::begin();
  PowerManager::inst().begin();

  ui_splash_step("Building UI", 62);
  register_apps();
  AppManager::inst().begin();
  ui_caffeine_init();

  ui_splash_step("Sensors", 78);
#if defined(USING_BMA423_SENSOR)
  instance.onEvent(on_sensor_event, SENSOR_EVENT, nullptr);
  s_bma_ready = bma_start();
  Serial.printf("[BMA] ready=%d\n", (int)s_bma_ready);
#endif

  auto &cfg = Database::inst().config();

  ui_splash_step("Radio link", 90);
  if (cfg.bt_on) {
    BleService::inst().begin(proto::DEVICE_NAME);
    PowerManager::inst().setBtActive(true);
  }

  ui_splash_step("Power", 96);
  instance.onEvent(on_pmu_event, POWER_EVENT, nullptr);
  hw_set_disp_backlight(cfg.brightness);
  PowerManager::inst().resetActivity();

  ui_splash_step("Signal", 99);
  hw_play_startup_sound();

  ui_splash_step("Ready", 100);

  // GPS-поллинг не должен конкурировать с loopTask на core 1.
  xTaskCreatePinnedToCore(
      [](void *) {
        while (true) {
          gpslog::poll();
          vTaskDelay(pdMS_TO_TICKS(2000));
        }
      },
      "gpslog", 5 * 1024, nullptr, 2, nullptr, 0);
}

void loop() {
    ui_load_tick();
    static uint32_t last_db_flush = 0;
    static uint32_t last_pm_tick = 0;
    static uint32_t last_lv       = 0;

    poll_serial_time_sync();
    hw_poll_wifi();

    // 1) Результаты фоновых задач, которым нужно тронуть LVGL.
    //    Выполняется только здесь, в loopTask (LV_USE_OS == LV_OS_NONE).
    ui_queue_poll();

    // 2) instance.loop() разбирает IRQ сенсора/PMU и сам ходит в Wire
    //    (LilyGoLib). Держим мьютекс вокруг, чтобы это не перемешивалось
    //    с чтениями RTC/PMU из datacache и с вибро/аудио.
    //    Отрисовку под мьютекс не берём: UI-таймеры используют HwI2cLock
    //    точечно, иначе кадр ждал бы окончания чужой I2C-транзакции.
    CRASH_MARK("instance.loop");
    hw_i2c_lock();
    instance.loop();
    hw_i2c_unlock();

    CRASH_MARK("notif.poll");
    app_notifications_poll();

    CRASH_MARK("lv_task");
    uint32_t now = millis();
    bool screen_off = PowerManager::inst().isScreenOff();
    if (!screen_off || now - last_lv >= 200) {
        last_lv = now;
        // Доступы к Wire из UI-таймеров (циферблаты/настройки) берут
        // мьютекс точечно через HwI2cLock, поэтому блокировать цикл
        // отрисовки на всё время lv_task_handler() не нужно.
        lv_task_handler();
    }

    CRASH_MARK("power_manager.poll");
    PowerManager::inst().poll();

    CRASH_MARK("app.tick");
    AppManager::inst().tick();

    crash_tick();

    if (now - last_pm_tick > 1000) {
        last_pm_tick = now;
        PowerManager::inst().tick();
        AlarmManager::inst().tick();
    }

    // Запись шагов — раз в минуту и всегда асинхронно (io-worker).
    if (now - last_db_flush > 60000) {
        last_db_flush = now;
        Database::inst().flushSteps();
    }

    BleService::inst().poll();
    delay(screen_off ? 50 : 5);
}

# BMA423 step counter does not work on LilyGo T-Watch S3 Plus (JetWatchOS fast UI)
Generated: 2026-12-06T21:38:57  
Git: `37cbc65`


## 0. Critical update after A/B on hardware (read this first)

A cold power cycle (USB + battery disconnected, 1–2 min) of the **old firmware**
made the hardware counter finally count: `raw=18`, and its dump was:

```text
[BMADUMP] pconf=02 pctrl=04 acc=A9/01 imap=6E/00/00
          fc=01/38/81 raw=18 irq=0000
```

So the *working* configuration is **not** `fc37=B8` and **not** APS on:

* `pconf=0x02` (APS **off**);
* `fc[0x36]=0x01`, `fc[0x37]=0x38` (0x80 must be cleared);
* `imap=0x6E` (all feature IRQs), `remap[0x3E]=0x81`;
* `acc=A9/01` (200 Hz / 4G);
* `latch=1`.

The fast firmware was subsequently changed to exactly this (`fc=01/38`,
`pconf=02`, `imap=6E`, `remap=81`, no soft reset, 400 kHz, GPIO14 ISR, second
`configAccelerometer()`). After a cold power cycle and 40–60 steps it **still
reports `raw=0`**, while the old firmware on the same watch reports `raw=18`.

This means the remaining difference is almost certainly the **I2C transport /
initialization path**: old firmware uses Arduino `Wire` for BMA423 (and the rest
of the bus), fast uses a custom `SensorCommCustom` callback over ESP-IDF
`i2c_master` on I2C1. Config readback is correct, but the ASIC step engine does
not advance. A direct `Wire` probe on I2C0 sharing the same pins hung the bus, so
the next serious step is to move the whole I2C stack to `Wire` or implement a
separate bit-banged/Wire BMA path.

All registers, code, config stream, old-firmware init and logs are in the
appendices below. The rest of this document still describes the original
investigation and is useful as history.


## 0b. Final result: Wire1 migration also did not wake the counter

The entire shared I2C peripheral set (AXP2101, PCF8563, BMA423, DRV2605) was
moved from ESP-IDF `i2c_master` to Arduino **Wire1 (I2C1, 400 kHz)**; touch stayed
on i2c_master I2C0. The BMA init then matched the old dump exactly:

```text
fc=01/38  pconf=0x02  imap=6E/00/00  remap=81/01  acc=A9/01
```

with no soft reset, second `configAccelerometer()`, GPIO14 pose-edge ISR, 1 MHz
during init then 400 kHz, and ALDO4/DC3 rails enabled as in the old firmware.
After a cold power cycle and 40–60 steps: **`raw=0`, irq=0**.

Conclusion: even the same transport (`Wire` semantics) and identical registers
do not make the fast firmware count on this unit, while the old `twatchs3` firmware
on the same watch produced `raw=18` after cold boot. The remaining difference is
below the level reproduced here (timing of the very first accesses, BMA NVM/NVM
calibration, power-rail sequencing, or a chip state that only the old full boot
happens to create). A logic-analyzer capture of both boots on SDA10/SCL11 is the
only reliable way to find it.

The experimental Wire migration was reverted; the project is back on the stable
i2c_master fast build. Software pedometer remains available as an opt-in fallback.

## 1. Problem statement

On **LilyGo T-Watch S3 Plus** (ESP32-S3, 240x240 ST7789, BMA423 accelerometer, AXP2101,
DRV2605, PCF8563) the **hardware BMA423 step counter never produces a step**.

* `getPedometerCounter()` always returns **0** after any amount of walking.
* `readIrqStatus()` is always **0**; the pedometer interrupt (and tilt/activity/etc.)
  never asserts.
* The accelerometer itself works: live `steps_accel()` values change when the watch is
  moved, temperature reads, and the software fallback pedometer counts movement.
* The same hardware/old firmware (the project's previous `twatchs3` app, LVGL/LilyGoLib)
  counted physical steps correctly, per the owner.
* Software fallback (acceleration peaks) works but is inaccurate, so we need to understand
  why the BMA423 feature engine/hardware counter stays at zero.

The **goal**: find the missing detail (I2C layer, init/load sequence, interrupt mapping,
power state, feature-config offset, or a hardware quirk) and make the hardware step counter
and its interrupt work, or prove conclusively what is different from the old firmware.

## 2. Hardware and bus

* MCU: ESP32-S3, Arduino framework (pioarduino), `env:fast`.
* BMA423: I2C address **0x19** (fallback probe 0x18), on shared I2C bus
  **SDA=GPIO10, SCL=GPIO11** (`jet_i2c_bus()` = ESP-IDF `i2c_master_bus_handle_t`).
* BMA423 INT pin: **`SENSOR_INT = GPIO14`** (from `variants/lilygo_twatch_s3/pins_arduino.h`).
* Other devices on the same bus: AXP2101 (0x34), PCF8563 (0x51), DRV2605 (0x5A).
* Display/touch use separate buses (ST7789 SPI; FT6X36 I2C on 39/40).
* Current `steps_begin()` adds its own `i2c_master_dev_handle_t` for the BMA at
  1 MHz and uses a custom SensorLib callback (`bma_io`) instead of Arduino `Wire`.

## 3. Current init sequence (fast UI)

`src/fast/steps_service.cpp`:

1. probe 0x19 / 0x18, add I2C device at 1 MHz;
2. **software reset 0xB6 to 0x7E, delay 200 ms**;
3. `SensorBMA423::begin(bma_io, bma_hal)` with custom callback;
4. read `INTERNAL_STAT` (0x2A) -> always `0x01 ASIC_INITIALIZED`;
5. `setRemapAxes(REMAP_BOTTOM_LAYER_TOP_RIGHT_CORNER)`;
6. `setStepCounterWatermark(1)`;
7. `configAccelerometer()` (4G, 200 Hz, continuous);
8. `configInterrupt()`;
9. `enableFeature(STEP_CNTR | ACTIVITY | TILT | WAKEUP | ANY_MOTION, true)`;
10. `enablePedometerIRQ()`;
11. `enableAccelerometer()`;
12. `enablePedometer(true)` after accelerometer start;
13. `getPedometerCounter()` -> 0.

Before every feature-config access the code sets the feature window `0x5B=0, 0x5C=0`
and uses **one burst** read/write of 64 bytes at 0x5E. Feature config readback is
`fc[0x36]=01, fc[0x37]=B8` (watermark 1, step counter enable 0x10 and step detector 0x08).
The config file bytes for step parameters (`0x04..0x0f`) match the embedded
`bma423_config_file` byte-for-byte.

Observed boot log:

```text
steps: fc before 3B 80
steps: fc after 01 98
steps: internal_stat=0x01 (ASIC_INITIALIZED)
steps: init cfg=1 all=1 acc=1 ped=1 raw=0 fc=01/B8 rev=01
steps: regs pwr=04 acc=A9/01 int=00/00
steps: BMA423 ok, today 0, day 810739
steps: software off
```

At runtime, after real walking and shaking:

```text
steps: today 0 raw 0
steps: today 0 raw 0
... no "steps: irq status=..." and no "steps: hw +N"
```

`!B` dump:

```text
steps: dump fc_ok=1 fc36=01 fc37=B8 remap=80/26
steps: dump imap=02/00/00 io=0x0A init=0x95 pconf=0x02 pctrl=0x04
steps: dump p04..p0f=80 FE C8 00 80 FA 80 23
```

Interpretation: feature engine says initialized, step bits set, INT1 map = 0x02
(STEP_CNTR), INT1 IO = 0x0A (active high, output enabled), accelerometer power 0x04,
config params match. Yet `raw` and IRQ remain zero.

## 4. What was tried, and results

| Attempt | Result |
|---|---|
| Read counter directly every 500 ms | raw = 0 |
| Poll `readIrqStatus()` + `isPedometer()` | IRQ = 0 |
| Read feature config with split 16-byte reads | wrong window/zeros, then correct only after selecting window 0 |
| Write feature config as one 64-byte burst after `0x5B/0x5C=0` | readback fc=01/B8, but raw=0 |
| Enable all features like old firmware | all=1, raw=0 |
| Enable accelerometer before/after feature config | both variants, raw=0 |
| 400 kHz and 1 MHz I2C | raw=0 |
| Soft reset and cold re-upload of 6 KB feature config | ASIC_INITIALIZED, raw=0 |
| No soft reset (warm state) | ASIC_INITIALIZED, raw=0 |
| INT1 pin config (`configInterrupt`) | imap=02 io=0x0A, IRQ=0 |
| Software step detector | works, but accuracy/CPU unacceptable and must be optional |

## 5. Old firmware context (worked on the same watch)

Old app is `env:twatchs3`, using **LilyGoLib** + **SensorLib** and LVGL.
Relevant pieces are included below:

* `src/main.cpp` BMA start/event handler (`bma_start`, `on_sensor_event`, `bma_step_delta`);
* LilyGoLib `LilyGoWatch2022::initSensor()` and `checkSensorStatus()`;
* old pedometer UI `src/apps/app_pedometer.cpp` (only reads `Database`).

Important old-firmware details:

* `Wire.setClock(1000000)` for BMA begin, then back to 400 kHz;
* `sensor.setRemapAxes(REMAP_BOTTOM_LAYER_TOP_RIGHT_CORNER)`;
* `sensor.setStepCounterWatermark(1)`;
* `sensor.configAccelerometer()`;
* `sensor.configInterrupt()`;
* `sensor.enableFeature(STEP_CNTR | ACTIVITY | TILT | WAKEUP | ANY_MOTION | NO_MOTION, true)`;
* `sensor.enablePedometerIRQ()`, tilt/wake/any/activity IRQs;
* `pinMode(SENSOR_INT, INPUT_PULLDOWN); attachInterrupt(SENSOR_INT, ..., RISING);`
* main then calls `configAccelerometer`, `enableAccelerometer`, `enablePedometer`;
* event ISR reads IRQ status, `isPedometer()`, `getPedometerCounter()`.

The current fast firmware does **not** attach a GPIO14 interrupt; it polls INT_STAT
every 500 ms. This may or may not matter for the counter output.

## 6. Key hypotheses for another agent

1. **Custom I2C callback vs Wire**: SensorLib's `SensorCommCustom` may differ from the
   `SensorCommI2C` used by old firmware in subtle ways (timing, repeated start, burst
   read/write, advance-power-save handling, delay callbacks). Old uses Wire; current uses
   `i2c_master_transmit_receive`. Try `begin(i2c_master_bus_handle_t)` or Wire.
2. **No GPIO14 interrupt/ISR**: old attaches an interrupt and services IRQ status; perhaps
   the feature engine / step interrupt only advances when the pin/IRQ is serviced, or the
   INT pin must be pulled down. Current INT IO is output enabled but no MCU ISR.
3. **Feature config page pointer**: 0x5B/0x5C behavior, 64-byte read/write consistency,
   advance power save (`0x7C bit0`) toggling around config access. We disable APS only
   indirectly via SensorLib? Current bma_io does not implement APS disable/enable around
   feature-config access (BMA4 reference does).
4. **Wrong step config offset/semantics**: verify fc[0x36]/fc[0x37] against old firmware
   after its init readback; maybe detector/counter bits differ or the watermark write
   clears another bit.
5. **BMA423 power/mode**: `pctrl=0x04`, `pconf=0x02`; check suspend/advance power save
   and whether the step engine requires a specific power mode or a dummy read.
6. **Chip revision / hardware**: same model but maybe a different BMA423 die revision,
   or the step engine needs a factory calibration/NVM state.
7. **INT map**: `imap=02` in INT_MAP_1; verify whether step interrupt is enabled in
   `INT_EN`/`INT_MAP` (not just mapped) and whether `INT1_IO_CTRL=0x0A` is right.

## 7. Requested output

Please identify the most likely root cause and give a concrete patch/test sequence.
If possible, compare against the included old firmware/SensorLib code and the Bosch
reference code. The useful end state is: `getPedometerCounter()` increases after real
walking, and `readIrqStatus() & 0x02` fires (or a definitive explanation why not).

---

# Appendix A — current fast implementation

## A.1 `src/fast/steps_service.h`

```cpp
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
void steps_set_today(uint32_t n);  // шаги с телефона (BLE steps_set)
void steps_clear_all();            // отладка: стереть сегодня и историю
// История для BLE: до max дней, свежие первыми. Возвращает число записей.
int steps_history(int32_t *day_keys, uint32_t *counts, int max);
```

## A.2 `src/fast/steps_service.cpp` (full)

```cpp
// steps_service.cpp — BMA423 (SensorLib, аппаратный шагомер) + NVS.
#include "steps_service.h"

#include <Arduino.h>
#include <Preferences.h>
#include <SensorBMA423.hpp>
#include <driver/i2c_master.h>
#include <time.h>

#include "gfx/jet.h"

static SensorBMA423 s_bma;
static i2c_master_dev_handle_t s_dev;
static Preferences s_prefs;
static bool s_ready;
static uint32_t s_raw_last;
static uint32_t s_today;
static uint32_t s_written;
static int32_t s_day = -1;
static uint32_t s_last_poll;
static uint32_t s_last_save;
static bool s_hw_seen;
static bool s_sw_enabled = false;
static uint32_t s_event_ms;
static bool s_sw_armed = true;
static bool s_sw_init;
static uint32_t s_sw_last_ms, s_sw_last_step;
static float s_sw_g, s_sw_prev;
static float s_sw_interval = 500;   // EMA интервала шагов, мс
static uint32_t s_sw_refr = 300;    // адаптивный рефрактерный период, мс

#define STEP_GOAL 10000
#define HIST_DAYS 7

struct StepDay {
  int32_t day;   // year * 400 + yday, -1 — пусто
  uint32_t n;
};
static StepDay s_hist[HIST_DAYS];

static int32_t day_key_now() {
  const time_t t = time(nullptr);
  if (t < 1735689600) return -1;  // часы ещё не выставлены
  struct tm tm;
  localtime_r(&t, &tm);
  return (int32_t)(tm.tm_year + 1900) * 400 + tm.tm_yday;
}

static void hist_archive(int32_t day, uint32_t n) {
  if (day < 0) return;
  for (int i = HIST_DAYS - 1; i > 0; i--) s_hist[i] = s_hist[i - 1];
  s_hist[0] = {day, n};
}

static void save_state() {
  s_prefs.putInt("day", s_day);
  s_prefs.putUInt("n", s_today);
  s_prefs.putBytes("hist", s_hist, sizeof(s_hist));
  s_written = s_today;
  s_last_save = millis();
}

static bool bma_io(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len, bool write_reg, bool is_write) {
  if (!s_dev) return false;
  (void)addr;
  // BMA423 не любит длинные burst-чтения (feature config — 64 байта):
  // читаем кусками, а запись feature config делаем одним burst.
  const size_t CH = 16;
  if (write_reg && is_write) {
    // ВАЖНО: feature config (0x5E, 64 байта) пишем одним burst. Разбиение
    // записи ломает конфигурацию step counter.
    uint8_t tmp[66];
    if (len > sizeof(tmp) - 1) return false;
    tmp[0] = reg;
    memcpy(tmp + 1, buf, len);
    return i2c_master_transmit(s_dev, tmp, len + 1, 100) == ESP_OK;
  }
  if (write_reg) return i2c_master_transmit_receive(s_dev, &reg, 1, buf, len, 100) == ESP_OK;
  if (is_write) return i2c_master_transmit(s_dev, buf, len, 50) == ESP_OK;
  return i2c_master_receive(s_dev, buf, len, 50) == ESP_OK;
}

static uint32_t bma_hal(SensorCommCustomHal::Operation op, void *p1, void *p2) {
  (void)p2;
  switch (op) {
    case SensorCommCustomHal::OP_DELAY: delay((uint32_t)(uintptr_t)p1); return 0;
    case SensorCommCustomHal::OP_DELAYMICROSECONDS: delayMicroseconds((uint32_t)(uintptr_t)p1); return 0;
    case SensorCommCustomHal::OP_MILLIS: return millis();
    default: return 0;
  }
}

static bool bma_feat_select0(uint8_t addr) {
  uint8_t z = 0;
  return bma_io(addr, 0x5B, &z, 1, true, true) && bma_io(addr, 0x5C, &z, 1, true, true);
}

static bool bma_feat_setup(uint8_t addr) {
  // Окно feature-config задаётся 0x5B/0x5C; читать 64 байта нужно ОДНИМ
  // burst-транзакцией, иначе BMA423 отдаёт не тот участок (и нули).
  if (!bma_feat_select0(addr)) return false;
  uint8_t fc[64] = {};
  if (!bma_io(addr, 0x5E, fc, sizeof(fc), true, false)) return false;
  JET_LOG("steps: fc before %02X %02X\n", fc[0x36], fc[0x37]);
  // watermark = 1 (младшие 10 бит), enable step counter (0x10) и
  // step detector (0x08) — старшие биты слова 0x36/0x37.
  fc[0x36] = 0x01;
  fc[0x37] = (uint8_t)((fc[0x37] & 0xFC) | 0x18);
  if (!bma_io(addr, 0x5E, fc, sizeof(fc), true, true)) return false;
  if (!bma_feat_select0(addr)) return false;
  uint8_t chk[64] = {};
  if (!bma_io(addr, 0x5E, chk, sizeof(chk), true, false)) return false;
  JET_LOG("steps: fc after %02X %02X\n", chk[0x36], chk[0x37]);
  return (chk[0x37] & 0x18) == 0x18;
}

bool steps_begin() {
  i2c_master_bus_handle_t bus = (i2c_master_bus_handle_t)jet_i2c_bus();
  if (!bus) return false;
  uint8_t addr = 0x19;
  if (i2c_master_probe(bus, addr, 50) != ESP_OK) {
    addr = 0x18;
    if (i2c_master_probe(bus, addr, 50) != ESP_OK) {
      JET_LOG("steps: BMA423 not found\n");
      return false;
    }
  }
  i2c_device_config_t dc = {};
  dc.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  dc.device_address = addr;
  dc.scl_speed_hz = 1000000;
  if (i2c_master_bus_add_device(bus, &dc, &s_dev) != ESP_OK) return false;
  // Принудительная «холодная» перезагрузка конфига: софт-ресет сбрасывает
  // INTERNAL_STAT, а 200 мс хватает на чтение NVM (иначе записи отбрасываются).
  uint8_t rst = 0xB6;
  bma_io(addr, 0x7E, &rst, 1, true, true);
  delay(200);
  if (!s_bma.begin(bma_io, bma_hal)) {
    JET_LOG("steps: BMA423 init failed\n");
    return false;
  }
  uint8_t istat = 0;
  bma_io(addr, 0x2A, &istat, 1, true, false);
  JET_LOG("steps: internal_stat=0x%02X (%s)\n", istat,
          istat == 0x01 ? "ASIC_INITIALIZED" : "NOT initialized");
  // Максимально повторяем последовательность старой прошивки (LilyGoLib),
  // но перед каждым доступом к feature-config ставим окно 0x5B/0x5C в 0.
  s_bma.setRemapAxes(SensorBMA423::REMAP_BOTTOM_LAYER_TOP_RIGHT_CORNER);
  bma_feat_select0(addr);
  s_bma.setStepCounterWatermark(1);
  const bool cfg = s_bma.configAccelerometer();
  s_bma.configInterrupt();
  bma_feat_select0(addr);
  const bool allfeat = s_bma.enableFeature(
      SensorBMA423::FEATURE_STEP_CNTR | SensorBMA423::FEATURE_ACTIVITY |
      SensorBMA423::FEATURE_TILT | SensorBMA423::FEATURE_WAKEUP |
      SensorBMA423::FEATURE_ANY_MOTION, true);
  bma_feat_select0(addr);
  s_bma.enablePedometerIRQ();
  const bool acc = s_bma.enableAccelerometer();
  bma_feat_select0(addr);
  const bool ped_after = s_bma.enablePedometer(true);
  delay(10);
  s_raw_last = s_bma.getPedometerCounter();
  uint8_t fc[64] = {};
  bma_feat_select0(addr);
  bma_io(addr, 0x5E, fc, 64, true, false);
  JET_LOG("steps: init cfg=%d all=%d acc=%d ped=%d raw=%lu fc=%02X/%02X rev=%02X\n",
          cfg, allfeat, acc, ped_after, (unsigned long)s_raw_last, fc[0x36], fc[0x37], fc[0x3A]);
  uint8_t pwr = 0, ac0 = 0, ac1 = 0, ist0 = 0, ist1 = 0;
  bma_io(addr, 0x7D, &pwr, 1, true, false);
  bma_io(addr, 0x40, &ac0, 1, true, false);
  bma_io(addr, 0x41, &ac1, 1, true, false);
  bma_io(addr, 0x1C, &ist0, 1, true, false);
  bma_io(addr, 0x1D, &ist1, 1, true, false);
  JET_LOG("steps: regs pwr=%02X acc=%02X/%02X int=%02X/%02X\n", pwr, ac0, ac1, ist0, ist1);

  s_prefs.begin("steps", false);
  s_day = s_prefs.getInt("day", -1);
  s_today = s_prefs.getUInt("n", 0);
  if (s_prefs.getBytesLength("hist") == sizeof(s_hist)) s_prefs.getBytes("hist", s_hist, sizeof(s_hist));
  else for (auto &d : s_hist) d = {-1, 0};

  const int32_t today_key = day_key_now();
  if (s_day != today_key && today_key >= 0) {
    if (s_day >= 0 && s_today) hist_archive(s_day, s_today);
    s_day = today_key;
    s_today = 0;
    save_state();
  }
  s_ready = true;
  JET_LOG("steps: BMA423 ok, today %lu, day %ld\n", (unsigned long)s_today, (long)s_day);
  return true;
}

void steps_tick() {
  if (!s_ready) return;
  const uint32_t now = millis();
  if (now - s_last_poll < 500) return;
  s_last_poll = now;

  // Шагомер отдаёт событие по достижении watermark; читаем IRQ-статус.
  const uint16_t irq = s_bma.readIrqStatus();
  const bool ped = s_bma.isPedometer();
  if (irq) {
    // Любой feature-ивент: шаг, активность, наклон, пробуждение, движение
    JET_LOG("steps: irq status=0x%04X (step=%d act=%d tilt=%d any=%d)\n", irq,
            (irq & 0x02) ? 1 : 0, (irq & 0x04) ? 1 : 0, (irq & 0x08) ? 1 : 0, (irq & 0x40) ? 1 : 0);
    if (ped) s_event_ms = now;
  }
  const uint32_t raw = s_bma.getPedometerCounter();
  uint32_t delta = raw - s_raw_last;
  if (delta > 5000) delta = 0;  // счётчик сбросился/перезапустился
  s_raw_last = raw;

  const int32_t key = day_key_now();
  if (key >= 0 && key != s_day) {
    if (s_day >= 0) hist_archive(s_day, s_today);
    s_day = key;
    s_today = 0;
    s_written = 0;
    save_state();  // новый день сразу в NVS, даже если шагов ещё нет
  }
  if (delta) {
    s_hw_seen = true;
    s_event_ms = now;
    JET_LOG("steps: hw +%lu (raw %lu, today %lu)\n", (unsigned long)delta, (unsigned long)raw, (unsigned long)(s_today + delta));
  }
  s_today += delta;

  if (s_today - s_written >= 20 || (delta && now - s_last_save > 60000)) {
    save_state();
  }
}

void steps_sw_tick() {
  if (!s_ready || s_hw_seen || !s_sw_enabled) return;
  const uint32_t now = millis();
  if (now - s_sw_last_ms < 20) return;
  s_sw_last_ms = now;
  float ax, ay, az;
  if (!steps_accel(ax, ay, az)) return;
  const float m = sqrtf(ax * ax + ay * ay + az * az);
  if (!s_sw_init) {
    s_sw_init = true;
    s_sw_g = m;
    s_sw_prev = 0;
    s_sw_armed = true;
    s_sw_interval = 500;
    s_sw_refr = 300;
    return;
  }
  const float d = m - s_sw_g;
  // Медленно следим за гравитацией; шаг — передний фронт импульса.
  s_sw_g += d * 0.02f;
  const float TH = 0.070f;
  // Полный цикл: передний фронт вверх, затем возврат вниз (мягкий порог).
  if (!s_sw_armed && d < -0.015f) s_sw_armed = true;
  if (s_sw_armed && d > TH && s_sw_prev <= TH) {
    const uint32_t dt_ms = now - s_sw_last_step;
    if (dt_ms > s_sw_refr) {
      s_sw_last_step = now;
      s_sw_armed = false;
      s_event_ms = now;
      ++s_today;
      // Адаптация каденса: бег даёт короткие интервалы → короткий рефрактер.
      s_sw_interval += (dt_ms - s_sw_interval) * 0.3f;
      float refr = s_sw_interval * 0.55f;
      if (refr < 170) refr = 170;
      if (refr > 700) refr = 700;
      s_sw_refr = (uint32_t)refr;
      JET_LOG("steps: sw +1 (d=%.3f int=%.0fms today=%lu)\n", d, s_sw_interval, (unsigned long)s_today);
      if (s_today - s_written >= 20 || now - s_last_save > 60000) save_state();
    }
  }
  s_sw_prev = d;
}

uint32_t steps_today() {
  return s_today;
}

uint32_t steps_raw() {
  return s_ready ? s_bma.getPedometerCounter() : 0;
}

bool steps_accel(float &ax, float &ay, float &az) {
  if (!s_ready) return false;
  int16_t x, y, z;
  if (!s_bma.getAccelerometer(x, y, z)) return false;
  // BMA423 на плате: +x к 12 часам, +y вправо. Внутренняя система:
  // +x вправо, +y к 12 часам (как remap() в старой прошивке).
  ax = y / 512.0f;
  ay = x / 512.0f;
  az = z / 512.0f;
  return true;
}

float steps_temperature() {
  if (!s_ready) return 0;
  return s_bma.getTemperature(SensorBMA423::TEMP_DEG);
}

void steps_clear_all() {
  if (!s_ready) return;
  s_today = 0;
  s_written = 0;
  s_day = day_key_now();
  for (auto &d : s_hist) d = {-1, 0};
  save_state();
  JET_LOG("steps: cleared\n");
}

void steps_set_today(uint32_t n) {
  if (!s_ready) return;
  if (n > 500000) n = 500000;
  // Телефон присылает абсолютное значение; не даём ему откатить шаги,
  // которые уже добавил аппаратный счётчик часов.
  if (n < s_today) n = s_today;
  const int32_t key = day_key_now();
  if (key >= 0 && key != s_day) {
    if (s_day >= 0) hist_archive(s_day, s_today);
    s_day = key;
  }
  s_today = n;
  save_state();
  JET_LOG("steps: set today %lu by phone\n", (unsigned long)n);
}

int steps_history(int32_t *day_keys, uint32_t *counts, int max) {
  int n = 0;
  // сегодня первым
  if (s_day >= 0 && n < max) {
    day_keys[n] = s_day;
    counts[n] = s_today;
    n++;
  }
  for (int i = 0; i < HIST_DAYS && n < max; i++) {
    if (s_hist[i].day < 0) continue;
    if (s_hist[i].day == s_day) continue;
    day_keys[n] = s_hist[i].day;
    counts[n] = s_hist[i].n;
    n++;
  }
  return n;
}

void steps_sw_enabled(bool on) {
  s_sw_enabled = on;
  s_sw_init = false;
  s_sw_armed = true;
  s_sw_prev = 0;
  s_sw_interval = 500;
  s_sw_refr = 300;
  JET_LOG("steps: software %s\n", on ? "on" : "off");
}

bool steps_sw_is_enabled() {
  return s_sw_enabled;
}

uint32_t steps_event_ms() {
  return s_event_ms;
}

void steps_dump() {
  if (!s_dev) return;
  const uint8_t addr = 0;  // используется для адреса окна ниже
  uint8_t fc[64] = {};
  bma_feat_select0(addr);
  const bool fcr = bma_io(addr, 0x5E, fc, 64, true, false);
  uint8_t imap[3] = {}, io = 0, init = 0, pconf = 0, pctrl = 0;
  const uint8_t r56 = 0x56;
  bma_io(addr, 0x56, imap, 3, true, false);
  bma_io(addr, 0x53, &io, 1, true, false);
  bma_io(addr, 0x59, &init, 1, true, false);
  bma_io(addr, 0x7C, &pconf, 1, true, false);
  bma_io(addr, 0x7D, &pctrl, 1, true, false);
  JET_LOG("steps: dump fc_ok=%d fc36=%02X fc37=%02X remap=%02X/%02X\n",
          fcr, fc[0x36], fc[0x37], fc[0x00], fc[0x01]);
  JET_LOG("steps: dump imap=%02X/%02X/%02X io=0x%02X init=0x%02X pconf=0x%02X pctrl=0x%02X\n",
          imap[0], imap[1], imap[2], io, init, pconf, pctrl);
  // шаги-параметры (смещение 0x04..0x2F) коротко
  JET_LOG("steps: dump p04..p0f=%02X %02X %02X %02X %02X %02X %02X %02X\n",
          fc[0x04], fc[0x06], fc[0x08], fc[0x0A], fc[0x0C], fc[0x0E], fc[0x10], fc[0x12]);
  (void)r56;
}
```

## A.3 `src/fast/main_fast.cpp` — step integration / debug commands

```cpp
  steps_tick();
  steps_sw_tick();
  wave_wake_tick();
```
```cpp
      case 'k':
        JET_LOG("steps: today %lu raw %lu\n", (unsigned long)steps_today(), (unsigned long)steps_raw());
        break;
      case 'z':
        sw_steps_on = !sw_steps_on;
        steps_sw_enabled(sw_steps_on);
        save_ui();
        break;
      case 'B':
        steps_dump();
        break;
```
```cpp
      case 'B':
        steps_dump();
        break;
      case 'b':
        if (ble_ui_state() == BLE_UI_OFF) ble_ui_pair();
        else ble_ui_cancel();
        JET_LOG("bt state %d\n", ble_ui_state());
        break;
      case 'x':
        force_full = !force_full;
        jet_damage_all();
        JET_LOG("force_full %d\n", force_full);
        break;
      case 'q':
        force_full = false;
        jet_damage_all();
        JET_LOG("force_full 0\n");
        break;
      case 'S': {
        jet_hold = true;
        Serial.setTxTimeoutMs(5000);  // снимку нужен полный буфер, не теряем байты
        delay(60);
        Serial.printf("SHOT %d %d\n", JET_W, JET_H);
        Serial.flush();
        const uint8_t *px = (const uint8_t *)jet_fb();
        size_t left = (size_t)JET_W * JET_H * 2;
        while (left) {
          const size_t n = Serial.write(px, left > 4096 ? 4096 : left);
          Serial.flush();
          if (!n) {
            delay(1);
            continue;
          }
          px += n;
          left -= n;
        }
        Serial.flush();
        Serial.println("SHOT END");
        Serial.setTxTimeoutMs(0);
        jet_hold = false;
        jet_damage_all();
        break;
      }
    }
  }
}

void loop() {
  serial_cmd();
  if (bt_req) {
    const int r = bt_req;
    bt_req = 0;
    if (r == 1) ble_ui_pair();
    else if (r == 2) ble_ui_cancel();
    else ble_ui_unpair();
    jet_damage(0, 64, JET_W - 1, JET_H - 1);
  }
  steps_tick();
  steps_sw_tick();
  wave_wake_tick();
  about_tick();
  static uint32_t sys_at = 0;
  if (millis() - sys_at >= 5000) {
    sys_at = millis();
    about_cpu_poll();
    const AboutData &d = about_data();
    JET_LOG("sys: heap=%u min=%u ps=%u pmin=%u cpu0=%.1f cpu1=%.1f\n",
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
            (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
            (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM),
            d.load0, d.load1);
  }
  alarm_tick();
  ble_service_tick();
  {
    const int ws = wifi_app_state();
    const bool keep = detail_app == APP_PC &&
                      (screen == SC_DETAIL || (trans_active && trans_to == SC_DETAIL));
    if (ws != WIFI_APP_OFF && ws != WIFI_APP_STOPPING && !keep) wifi_app_leave();
  }
  wifi_app_tick();
  ble_service_poll();
  jet_loop();
}
```

# Appendix B — SensorLib library (used by both firmwares)
```cpp
/**
 *
 * @license MIT License
 *Z_Altered
 * Copyright (c) 2022 lewis he
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 *
 * @file      SensorBMA423.cpp
 * @author    Lewis He (lewishe@outlook.com)
 * @date      2022-03-31
 * @note      Most source code references come from the https://github.com/boschsensortec/BMA423-Sensor-API
 *            Simplification for Arduino
 */
#include "SensorBMA423.hpp"
#include "REG/BMA423Config.h"

SensorBMA423::SensorBMA423() : comm(nullptr) {}

SensorBMA423::~SensorBMA423()
{
    if (comm) {
        comm->deinit();
    }
}

#if defined(ARDUINO)
bool SensorBMA423::begin(TwoWire &wire, uint8_t addr, int sda, int scl)
{
    if (!beginCommon<SensorCommI2C, HalArduino>(comm, hal, wire, addr, sda, scl)) {
        return false;
    }
    return initImpl();
}

#elif defined(ESP_PLATFORM)

#if defined(USEING_I2C_LEGACY)
bool SensorBMA423::begin(i2c_port_t port_num, uint8_t addr, int sda, int scl)
{
    if (!beginCommon<SensorCommI2C, HalEspIDF>(comm, hal, port_num, addr, sda, scl)) {
        return false;
    }
    return initImpl();
}
#else   /*USEING_I2C_LEGACY*/
bool SensorBMA423::begin(i2c_master_bus_handle_t handle, uint8_t addr)
{
    if (!beginCommon<SensorCommI2C, HalEspIDF>(comm, hal, handle, addr)) {
        return false;
    }
    return initImpl();
}
#endif  //ESP_PLATFORM
#endif  //ARDUINO


bool SensorBMA423::begin(SensorCommCustom::CustomCallback callback,
                         SensorCommCustomHal::CustomHalCallback hal_callback,
                         uint8_t addr)
{
    if (!beginCommCustomCallback<SensorCommCustom, SensorCommCustomHal>(COMM_CUSTOM,
            callback, hal_callback, addr, comm, hal)) {
        return false;
    }
    return initImpl();
}

void SensorBMA423::reset()
{
    comm->writeRegister(RESET_REG, SOFT_RESET_CMD);
    hal->delay(20);
}

bool SensorBMA423::enablePowerSave()
{
    uint8_t val;
    val = comm->readRegister(POWER_CONF_ADDR);
    val |= ADVANCE_POWER_SAVE_MSK;
    comm->writeRegister(POWER_CONF_ADDR, val);
    return true;
}

bool SensorBMA423::disablePowerSave()
{
    uint8_t val;
    val = comm->readRegister(POWER_CONF_ADDR);
    val &= ~(ADVANCE_POWER_SAVE_MSK);
    comm->writeRegister(POWER_CONF_ADDR, val);
    return true;
}

void SensorBMA423::disableInterruptCtrl()
{
    comm->writeRegister(INIT_CTRL_ADDR, (uint8_t)0x00);
}

void SensorBMA423::enableInterruptCtrl()
{
    comm->writeRegister(INIT_CTRL_ADDR, (uint8_t)0x01);
}

bool SensorBMA423::enableAccelerometer()
{
    uint8_t val;
    val = comm->readRegister(POWER_CTRL_ADDR);
    val |= ACCEL_ENABLE_MSK;
    comm->writeRegister(POWER_CTRL_ADDR, val);
    return true;
}

bool SensorBMA423::disableAccelerometer()
{
    uint8_t val;
    val = comm->readRegister( POWER_CTRL_ADDR);
    val &= (~ACCEL_ENABLE_MSK);
    comm->writeRegister(POWER_CTRL_ADDR, val);
    return true;
}

bool SensorBMA423::configAccelerometer(AccelRange range, AccelODR odr,
                                       BandWidth bw,
                                       PerformanceMode perfMode )

{
    uint8_t buffer[2] = {0, 0};
    if ((range < RANGE_2G) || (range > RANGE_16G)) {
        return false;
    }
    if (perfMode == PERF_CONTINUOUS_MODE) {
        if (bw > BW_NORMAL_AVG4) {
            return false;
        }
    } else if (perfMode == PERF_CIC_AVG_MODE) {
        if ((bw < BW_CIC_AVG8) || (bw > BW_RES_AVG128)) {
            return false;
        }
    } else {
        return false;
    }
    if ((odr < ODR_0_78HZ) || (odr > ODR_1600HZ)) {
        return false;
    }

    buffer[0] = odr & 0x0F;
    buffer[0] |= (uint8_t)(bw << 4);
    buffer[0] |= (uint8_t)(perfMode << 7);
    buffer[1] = range & 0x03;

    /* Burst write is not possible in
    suspend mode hence individual write is
    used with hal->delay of 1 ms */
    comm->writeRegister(ACCEL_CONFIG_ADDR, buffer[0]);
    hal->delay(2);
    comm->writeRegister(ACCEL_CONFIG_ADDR + 1, buffer[1]);
    return true;
}


bool SensorBMA423::getAccelRaw(int16_t *rawBuffer)
{
    uint8_t buffer[6] = {0};
    if (comm->readRegister(DATA_8_ADDR, buffer, 6) != -1) {
        /* Accel data x axis */
        rawBuffer[0] = (int16_t)(buffer[1] << 8) | (buffer[0]);
        /* Accel data y axis */
        rawBuffer[1] = (int16_t)(buffer[3] << 8) | (buffer[2]);
        /* Accel data z axis */
        rawBuffer[2] = (int16_t)(buffer[5] << 8) | (buffer[4]);
    } else {
        return false;
    }
    return true;
}

bool SensorBMA423::getAccelerometer(int16_t &x, int16_t &y, int16_t &z)
{
    int16_t raw[3];
    if (getAccelRaw(raw)) {
        x = raw[0] / 16;
        y = raw[1] / 16;
        z = raw[2] / 16;
        return true;
    }
    return false;
}

float SensorBMA423::getTemperature(TemperatureUnit unit)
{
    int32_t raw = comm->readRegister(TEMPERATURE_ADDR);
    // If the raw read from register is 0x80, it means no valid temperature
    if (raw == TEMPERATURE_INVALID_MARKER) {
        return 0;
    }
    /* '0' value read from the register corresponds to 23 degree C */
    raw = (raw * 1000) + (23 * 1000);
    switch (unit) {
    case TEMP_FAHRENHEIT:
        /* Temperature in degree Fahrenheit */
        /* 1800 = 1.8 * 1000 */
        raw = ((raw / 1000) * 1800) + (32 * 1000);
        break;
    case TEMP_KELVIN:
        /* Temperature in degree Kelvin */
        /* 273150 = 273.15 * 1000 */
        raw = raw + 273150;
        break;
    default:
        break;
    }
    float res = (float)raw / (float)1000.0;
    if (((raw - 23) / 1000) == 0x80) {
        return 0;
    }
    return res;
}


uint8_t SensorBMA423::direction()
{
    int16_t x = 0, y = 0, z = 0;
    getAccelerometer(x, y, z);
    uint16_t absX = abs(x);
    uint16_t absY = abs(y);
    uint16_t absZ = abs(z);
    if ((absZ > absX) && (absZ > absY)) {
        if (z > 0) {
            return  DIRECTION_TOP;
        } else {
            return DIRECTION_BOTTOM;
        }
    } else if ((absY > absX) && (absY > absZ)) {
        if (y > 0) {
            return DIRECTION_TOP_RIGHT;
        } else {
            return  DIRECTION_BOTTOM_LEFT;
        }
    } else {
        if (x < 0) {
            return  DIRECTION_BOTTOM_RIGHT;
        } else {
            return DIRECTION_TOP_LEFT;
        }
    }
    return 0;
}

bool SensorBMA423::setRemapAxes(SensorRemap remap)
{
    //Top
    // No.1 REG: 0x3e -> 0x88   REG: 0x3f -> 0x0
    // No.2 REG: 0x3e -> 0xac   REG: 0x3f -> 0x0
    // No.3 REG: 0x3e -> 0x85   REG: 0x3f -> 0x0
    // No.4 REG: 0x3e -> 0xa1   REG: 0x3f -> 0x0

    // Bottom
    // No.5 REG: 0x3e -> 0x81   REG: 0x3f -> 0x1
    // No.6 REG: 0x3e -> 0xa5   REG: 0x3f -> 0x1
    // No.7 REG: 0x3e -> 0x8c   REG: 0x3f -> 0x1
    // No.8 REG: 0x3e -> 0xa8   REG: 0x3f -> 0x1

    uint8_t configReg0[] = {0x88, 0xAC, 0x85, 0xA1, 0x81, 0xA5, 0x8C, 0xA8};
    if (remap >= sizeof(configReg0) / sizeof(configReg0[0])) {
        return false;
    }
    uint8_t buffer[FEATURE_SIZE] = {0};
    uint8_t index = AXES_REMAP_OFFSET;
    if (comm->readRegister(FEATURE_CONFIG_ADDR,  buffer, FEATURE_SIZE) == -1) {
        return false;
    }
    buffer[index] = configReg0[remap];
    buffer[index + 1] = remap >= 4 ? 0x01 : 0x00;
    return comm->writeRegister(FEATURE_CONFIG_ADDR,  buffer, FEATURE_SIZE) != -1;
}

bool SensorBMA423::setStepCounterWatermark(uint16_t watermark)
{
    uint8_t buffer[FEATURE_SIZE] = {0};
    uint8_t index = STEP_CNTR_OFFSET;
    uint16_t wm_lsb = 0;
    uint16_t wm_msb = 0;
    int rslt;
    uint16_t data = 0;

    rslt = comm->readRegister(FEATURE_CONFIG_ADDR, buffer, FEATURE_SIZE);
    if (rslt != -1) {
        wm_lsb = buffer[index];
        wm_msb = buffer[index + 1] << 8;
        data = wm_lsb | wm_msb;
        /* Sets only watermark bits in the complete 16 bits of data */
        data = ((data & ~(0x03FFU)) | (watermark & 0x03FFU));
        /* Splits 16 bits of data to individual 8 bits data */
        buffer[index] = (uint8_t)(data & 0x00FFU);
        buffer[index + 1] = (uint8_t)((data & 0xFF00U) >> 8);
        /* Writes stepcounter watermark settings in the sensor */
        rslt = comm->writeRegister(FEATURE_CONFIG_ADDR, buffer, FEATURE_SIZE);
    }
    return rslt != -1;
}

bool SensorBMA423::disablePedometer()
{
    return enablePedometer(false);
}

bool SensorBMA423::enablePedometer(bool enable)
{
    int rslt;
    uint8_t buffer[FEATURE_SIZE] = {0};
    /* Step detector enable bit pos. is 1 byte ahead of the base address */
    uint8_t index = STEP_CNTR_OFFSET + 1;
    rslt = comm->readRegister(FEATURE_CONFIG_ADDR, buffer, FEATURE_SIZE);
    if (rslt != -1) {
        buffer[index] = ((buffer[index] & ~0x08) | ((enable << 3) & 0x08));
        rslt = comm->writeRegister(FEATURE_CONFIG_ADDR, buffer, FEATURE_SIZE);
    }
    return rslt != -1;
}

uint32_t SensorBMA423::getPedometerCounter()
{
    uint8_t buffer[4] = {0};
    /* Reads the step counter output data from the gpio register */
    int rslt = comm->readRegister(STEP_CNT_OUT_0_ADDR, buffer, 4);
    if (rslt != -1) {
        return ((uint32_t)buffer[0]) | ((uint32_t)buffer[1] << 8) | ((uint32_t)buffer[2] << 16) | ((uint32_t)buffer[3] << 24);
    }
    return 0;
}

void SensorBMA423::resetPedometer()
{
    uint8_t buffer[FEATURE_SIZE] = {0};
    /* Reset bit is 1 byte ahead of base address */
    uint8_t index = STEP_CNTR_OFFSET + 1;
    int rslt = comm->readRegister(FEATURE_CONFIG_ADDR, buffer, FEATURE_SIZE);
    if (rslt != -1) {
        buffer[index] = ((buffer[index] & ~0x04U) | ((1 << 2U) & 0x04U));
        comm->writeRegister(FEATURE_CONFIG_ADDR, buffer, FEATURE_SIZE);
    }
}

bool SensorBMA423::enableFeature(uint8_t feature, uint8_t enable)
{
    uint8_t buffer[FEATURE_SIZE] = {0};
    int rslt;
    uint8_t len;
    /* Update the length for read and write */
    update_len(&len, feature, enable);
    rslt = comm->readRegister(FEATURE_CONFIG_ADDR, buffer, len);
    if (rslt != -1) {
        if (enable) {
            /* Enables the feature */
            rslt = feature_enable(feature, len, buffer);
        } else {
            /* Disables the feature */
            rslt = feature_disable(feature, len, buffer);
        }
    }
    return rslt != -1;
}

uint16_t SensorBMA423::readIrqStatus()
{
    uint8_t data[2] = {0};
    if (comm->readRegister(INT_STAT_0_ADDR, data, 2) != -1) {
        int_status = data[0] | (data[1] << 8);
        return int_status;
    }
    return 0;
}

uint16_t SensorBMA423::getIrqStatus()
{
    return int_status;
}

bool SensorBMA423::configInterrupt(
    /*! Trigger condition of interrupt pin */
    uint8_t edge_ctrl,
    /*! Level of interrupt pin */
    uint8_t level,
    /*! Behaviour of interrupt pin to open drain */
    uint8_t od,
    /*! Output enable for interrupt pin */
    uint8_t output_en,
    /*! Input enable for interrupt pin */
    uint8_t input_en,
    /*! Variable used to select the interrupt pin1 or pin2 for interrupt configuration. */
    uint8_t int_line
)
{
    uint8_t interrupt_address_array[2] = {INT1_IO_CTRL_ADDR, INT2_IO_CTRL_ADDR};
    uint8_t data = 0;
    if (int_line > 1) {
        return false;
    }
    data = ((uint8_t)((edge_ctrl & INT_EDGE_CTRL_MASK) |
                      ((level << 1) & INT_LEVEL_MASK) |
                      ((od << 2) & INT_OPEN_DRAIN_MASK) |
                      ((output_en << 3) & INT_OUTPUT_EN_MASK) |
                      ((input_en << 4) & INT_INPUT_EN_MASK)));

    this->int_line = int_line;

    return  comm->writeRegister(interrupt_address_array[int_line],  &data, 1) != -1;
}

bool SensorBMA423::configFeatureInterrupt(uint16_t  feature_interrupt_mask, bool enable)
{
    return  interruptMap(int_line,  feature_interrupt_mask, enable);
}


bool SensorBMA423::enablePedometerIRQ()
{
    return  (interruptMap(int_line,  INT_STEP_CNTR, true));
}

bool SensorBMA423::enableTiltIRQ()
{
    return  (interruptMap(int_line, INT_TILT, true));
}

bool SensorBMA423::enableWakeupIRQ()
{
    return  (interruptMap(int_line, INT_WAKEUP, true));
}

bool SensorBMA423::enableAnyNoMotionIRQ()
{
    return  (interruptMap(int_line, INT_ANY_NO_MOTION, true));
}

bool SensorBMA423::enableActivityIRQ()
{
    return  (interruptMap(int_line, INT_ACTIVITY, true));
}

bool SensorBMA423::disablePedometerIRQ()
{
    return  (interruptMap(int_line,  INT_STEP_CNTR, false));
}

bool SensorBMA423::disableTiltIRQ()
{
    return  (interruptMap(int_line, INT_TILT, false));
}

bool SensorBMA423::disableWakeupIRQ()
{
    return  (interruptMap(int_line, INT_WAKEUP, false));
}

bool SensorBMA423::disableAnyNoMotionIRQ()
{
    return  (interruptMap(int_line, INT_ANY_NO_MOTION, false));
}

bool SensorBMA423::disableActivityIRQ()
{
    return  (interruptMap(int_line, INT_ACTIVITY, false));
}


bool SensorBMA423::isActivity()
{
    return (int_status & ACTIVITY_INT);
}

bool SensorBMA423::isTilt()
{
    return (int_status & TILT_INT);
}

bool SensorBMA423::isDoubleTap()
{
    return (int_status & WAKEUP_INT);
}

bool SensorBMA423::isAnyNoMotion()
{
    return (int_status & ANY_NO_MOTION_INT);
}

bool SensorBMA423::isPedometer()
{
    return (int_status & STEP_CNTR_INT);
}

bool SensorBMA423::interruptMap(uint8_t int_line, uint16_t int_map, uint8_t enable)
{
    int rslt;
    uint8_t data[3] = {0, 0, 0};
    uint8_t index[2] = {INT_MAP_1_ADDR, INT_MAP_2_ADDR};
    rslt = comm->readRegister(INT_MAP_1_ADDR, data, 3);
    if (enable) {
        /* Feature interrupt mapping */
        data[int_line] |= (uint8_t)(int_map & (0x00FF));
        /* Hardware interrupt mapping */
        if (int_line == INTR2_MAP)
            data[2] |= (uint8_t)((int_map & (0xFF00)) >> 4);
        else
            data[2] |= (uint8_t)((int_map & (0xFF00)) >> 8);

        rslt = comm->writeRegister(index[int_line], &data[int_line], 1);
        rslt = comm->writeRegister(INT_MAP_DATA_ADDR, &data[2], 1);

    } else {
        /* Feature interrupt un-mapping */
        data[int_line] &= (~(uint8_t)(int_map & (0x00FF)));
        /* Hardware interrupt un-mapping */
        if (int_line == INTR2_MAP)
            data[2] &= (~(uint8_t)((int_map & (0xFF00)) >> 4));
        else
            data[2] &= (~(uint8_t)((int_map & (0xFF00)) >> 8));

        rslt = comm->writeRegister(index[int_line], &data[int_line], 1);
        rslt = comm->writeRegister(INT_MAP_DATA_ADDR, &data[2], 1);

    }
    return rslt != -1;
}

/*!
 *  @brief This API sets the interrupt mode in the sensor.
 */
bool SensorBMA423::setInterruptMode(uint8_t mode)
{
    if (mode == NON_LATCH_MODE || mode == LATCH_MODE)
        return comm->writeRegister(INTR_LATCH_ADDR, &mode, 1) != -1;
    return false;
}


bool SensorBMA423::feature_disable(uint8_t feature, uint8_t len, uint8_t *buffer)
{
    uint8_t index = 0;

    /* Disable step counter */
    if ((feature & FEATURE_STEP_CNTR) > 0) {
        /* Step counter enable bit pos. is 1 byte ahead of the
        base address */
        index = STEP_CNTR_OFFSET + 1;
        buffer[index] = buffer[index] & (~STEP_CNTR_EN_MSK);
    }

    /* Disable activity */
    if ((feature & FEATURE_ACTIVITY) > 0) {
        /* Activity enable bit pos. is 1 byte ahead of the
        base address */
        index = STEP_CNTR_OFFSET + 1;
        buffer[index] = buffer[index] & (~ACTIVITY_EN_MSK);
    }
    /* Disable tilt */
    if ((feature & FEATURE_TILT) > 0) {
        /* Tilt enable bit pos. is the base address(0x3A) of tilt */
        index = TILT_OFFSET;
        buffer[index] = buffer[index] & (~TILT_EN_MSK);
    }

    /* Disable wakeup */
    if ((feature & FEATURE_WAKEUP) > 0) {
        /* Tilt enable bit pos. is the base address(0x38) of wakeup */
        index = WAKEUP_OFFSET;
        buffer[index] = buffer[index] & (~WAKEUP_EN_MSK);
    }

    /* Disable anymotion/nomotion */
    if ((feature & FEATURE_ANY_MOTION) > 0 || (feature & FEATURE_NO_MOTION) > 0) {
        /* Any/Nomotion enable bit pos. is 1 bytes ahead of the
        any/nomotion base address(0x00) */
        index = 1;

        if ((feature & FEATURE_ANY_MOTION) > 0) {
            /* Disable anymotion */
            buffer[index] = buffer[index] | ANY_NO_MOTION_SEL_MSK;
        } else {
            /* Disable nomotion */
            buffer[index] = buffer[index] & (~ANY_NO_MOTION_SEL_MSK);
        }
        /* Any/Nomotion axis enable bit pos. is 3 byte ahead of the
        any/nomotion base address(0x00) */
        index = 3;
        buffer[index] = buffer[index] & (~ANY_NO_MOTION_AXIS_EN_MSK);
    }
    /* Write the configured settings in the sensor */
    return comm->writeRegister(FEATURE_CONFIG_ADDR, buffer, len) != -1;
}

int SensorBMA423::feature_enable(uint8_t feature, uint8_t len, uint8_t *buffer)
{
    uint8_t index = 0;

    /* Enable step counter */
    if ((feature & FEATURE_STEP_CNTR) > 0) {
        /* Step counter enable bit pos. is 1 byte ahead of the
        base address */
        index = STEP_CNTR_OFFSET + 1;
        buffer[index] = buffer[index] | STEP_CNTR_EN_MSK;
    }

    /* Enable activity */
    if ((feature & FEATURE_ACTIVITY) > 0) {
        /* Activity enable bit pos. is 1 byte ahead of the
        base address */
        index = STEP_CNTR_OFFSET + 1;
        buffer[index] = buffer[index] | ACTIVITY_EN_MSK;
    }
    /* Enable tilt */
    if ((feature & FEATURE_TILT) > 0) {
        /* Tilt enable bit pos. is the base address(0x3A) of tilt */
        index = TILT_OFFSET;
        buffer[index] = buffer[index] | TILT_EN_MSK;
    }

    /* Enable wakeup */
    if ((feature & FEATURE_WAKEUP) > 0) {
        /* Wakeup enable bit pos. is the base address(0x38) of wakeup */
        index = WAKEUP_OFFSET;
        buffer[index] = buffer[index] | WAKEUP_EN_MSK;
    }

    /* Enable anymotion/nomotion */
    if ((feature & FEATURE_ANY_MOTION) > 0 || (feature & FEATURE_NO_MOTION) > 0) {
        /* Any/Nomotion enable bit pos. is 1 bytes ahead of the
        any/nomotion base address(0x00) */
        index = 1;

        if ((feature & FEATURE_ANY_MOTION) > 0) {
            /* Enable anymotion */
            buffer[index] = buffer[index] & (~ANY_NO_MOTION_SEL_MSK);
        } else {
            /* Enable nomotion */
            buffer[index] = buffer[index] | ANY_NO_MOTION_SEL_MSK;
        }
        /* Ensure XYZ axes participate when enabling any/no-motion */
        index = 3;
        buffer[index] = buffer[index] | ANY_NO_MOTION_AXIS_EN_MSK;
    }

    /* Write the feature enable settings in the sensor */
    return comm->writeRegister(FEATURE_CONFIG_ADDR, buffer, len) != -1;
}

void SensorBMA423::update_len(uint8_t *len, uint8_t feature, uint8_t enable)
{
    uint8_t length = FEATURE_SIZE;

    if ((feature == FEATURE_ANY_MOTION) || (feature == FEATURE_NO_MOTION)) {
        /* Always read/write the axis-enable byte (base+3) when updating any/no-motion */
        length = ANYMOTION_EN_LEN + 2;
    }
    *len = length;
}

bool SensorBMA423::configure()
{
    uint8_t val;
    val = comm->readRegister(INTERNAL_STAT);
    if (val == ASIC_INITIALIZED) {
        log_d("No need configure!");
        readIrqStatus();    //clear irq status
        return true;
    }

    disablePowerSave();
    hal->delay(1);
    disableInterruptCtrl();


    const uint8_t *stream_data = bma423_config_file;
    const uint8_t maxReadWriteLength = 32;

    for (size_t index = 0; index < CONFIG_STREAM_SIZE; index += maxReadWriteLength) {
        uint8_t msb = (uint8_t)((index / 2) >> 4);
        uint8_t lsb = ((index / 2) & 0x0F);
        comm->writeRegister(RESERVED_REG_5B_ADDR,  lsb);
        comm->writeRegister(RESERVED_REG_5C_ADDR,  msb);
        comm->writeRegister(FEATURE_CONFIG_ADDR,  (uint8_t *)(stream_data + index), maxReadWriteLength);
    }

    enableInterruptCtrl();

    hal->delay(150);

    val = comm->readRegister(INTERNAL_STAT);
    if (val == ASIC_INITIALIZED) {
        log_d("BMA configure SUCCESS!");
    } else {
        log_d("BMA configure FAILED!");
    }
    return val == ASIC_INITIALIZED;
}

bool SensorBMA423::initImpl()
{
    uint8_t id = 0x00;
    int retry = 5;
    while (retry--) {
        id = comm->readRegister(CHIP_ID_ADDR);
        if (id != CHIP_ID) {
            reset();
        }
    }
    if (id == CHIP_ID) {
        return configure();
    }
    log_d("ChipID:0x%x should be 0x%x", id, CHIP_ID);
    return false;
}
```

## B.1 `SensorBMA423.hpp`

```cpp
/**
 *----Tilt---

 
 * @license MIT License
 *
 * Copyright (c) 2022 lewis he
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 *
 * @file      SensorBMA423.hpp
 * @author    Lewis He (lewishe@outlook.com)
 * @date      2022-03-31
 * @note      Most source code references come from the https://github.com/boschsensortec/BMA423-Sensor-API
 *            Simplification for Arduino
 */
#pragma once

#include "REG/BMA423Constants.h"
#include "SensorPlatform.hpp"

class SensorBMA423 : public BMA423Constants
{
public:
    enum AccelRange {
        RANGE_2G,
        RANGE_4G,
        RANGE_8G,
        RANGE_16G
    };

    /*! Output data rate in Hz */
    enum AccelODR {
        ODR_0_78HZ = 1,
        ODR_1_56HZ,
        ODR_3_12HZ,
        ODR_6_25HZ,
        ODR_12_5HZ,
        ODR_25HZ,
        ODR_50HZ,
        ODR_100HZ,
        ODR_200HZ,
        ODR_400HZ,
        ODR_800HZ,
        ODR_1600HZ,
    };

    /*! Bandwidth parameter, determines filter configuration */
    enum BandWidth {
        BW_OSR4_AVG1,
        BW_OSR2_AVG2,
        BW_NORMAL_AVG4,
        BW_CIC_AVG8,
        BW_RES_AVG16,
        BW_RES_AVG32,
        BW_RES_AVG64,
        BW_RES_AVG128,
    };

    enum PerformanceMode {
        PERF_CIC_AVG_MODE,
        PERF_CONTINUOUS_MODE,
    };

    enum TemperatureUnit {
        TEMP_DEG,
        TEMP_FAHRENHEIT,
        TEMP_KELVIN,
    };

    // Calculate direction facing the front of the chip
    enum SensorDir {
        DIRECTION_BOTTOM_LEFT,
        DIRECTION_TOP_RIGHT,
        DIRECTION_TOP_LEFT,
        DIRECTION_BOTTOM_RIGHT,
        DIRECTION_BOTTOM,
        DIRECTION_TOP
    };

    // Chip orientation and orientation
    enum SensorRemap {
        // Top right corner
        REMAP_TOP_LAYER_RIGHT_CORNER,
        // Front bottom left corner
        REMAP_TOP_LAYER_BOTTOM_LEFT_CORNER,
        // Top left corner
        REMAP_TOP_LAYER_LEFT_CORNER,
        // Top bottom right corner
        REMAP_TOP_LAYER_BOTTOM_RIGHT_CORNER,
        // Bottom top right corner
        REMAP_BOTTOM_LAYER_TOP_RIGHT_CORNER,
        // Bottom bottom left corner
        REMAP_BOTTOM_LAYER_BOTTOM_LEFT_CORNER,
        // Bottom bottom right corner
        REMAP_BOTTOM_LAYER_BOTTOM_RIGHT_CORNER,
        // Bottom top left corner
        REMAP_BOTTOM_LAYER_TOP_LEFT_CORNER,
    };

    enum Feature {
        /**\name Feature enable macros for the sensor */
        FEATURE_STEP_CNTR   = 0x01,
        /**\name Below macros are mutually exclusive */
        FEATURE_ANY_MOTION  = 0x02,
        FEATURE_NO_MOTION   = 0x04,
        FEATURE_ACTIVITY    = 0x08,
        FEATURE_TILT        = 0x10,
        FEATURE_WAKEUP      = 0x20,
    };

    /**\name Interrupt status macros */
    enum FeatureInterrupt {
        INT_STEP_CNTR     = 0x02,
        INT_ACTIVITY      = 0x04,
        INT_TILT          = 0x08,
        INT_WAKEUP        = 0x20,
        INT_ANY_NO_MOTION = 0x40,
    };

    SensorBMA423();

    ~SensorBMA423();

#if defined(ARDUINO)
    bool begin(TwoWire &wire, uint8_t addr = BMA423_I2C_ADDR_SECONDARY, int sda = -1, int scl = -1);

#elif defined(ESP_PLATFORM)

#if defined(USEING_I2C_LEGACY)
    bool begin(i2c_port_t port_num, uint8_t addr = BMA423_I2C_ADDR_SECONDARY, int sda = -1, int scl = -1);
#else
    bool begin(i2c_master_bus_handle_t handle, uint8_t addr = BMA423_I2C_ADDR_SECONDARY);
#endif  //ESP_PLATFORM
#endif  //ARDUINO

    bool begin(SensorCommCustom::CustomCallback callback,
               SensorCommCustomHal::CustomHalCallback hal_callback,
               uint8_t addr = BMA423_I2C_ADDR_SECONDARY);

    void reset();

    bool enablePowerSave();

    bool disablePowerSave();

    void disableInterruptCtrl();

    void enableInterruptCtrl();

    bool enableAccelerometer();

    bool disableAccelerometer();

    bool configAccelerometer(AccelRange range = RANGE_4G, AccelODR odr = ODR_200HZ,
                             BandWidth bw = BW_NORMAL_AVG4,
                             PerformanceMode perfMode = PERF_CONTINUOUS_MODE);

    bool getAccelRaw(int16_t *rawBuffer);

    bool getAccelerometer(int16_t &x, int16_t &y, int16_t &z);

    float getTemperature(TemperatureUnit unit);

    uint8_t direction();

    bool setRemapAxes(SensorRemap remap);

    bool setStepCounterWatermark(uint16_t watermark);

    bool disablePedometer();

    bool enablePedometer(bool enable = true);

    uint32_t getPedometerCounter();

    void resetPedometer();

    bool enableFeature(uint8_t feature, uint8_t enable);

    uint16_t readIrqStatus();

    uint16_t getIrqStatus();

    bool configInterrupt(
        /*! Trigger condition of interrupt pin */
        uint8_t edge_ctrl = LEVEL_TRIGGER,
        /*! Level of interrupt pin */
        uint8_t level = ACTIVE_HIGH,
        /*! Behaviour of interrupt pin to open drain */
        uint8_t od = PUSH_PULL,
        /*! Output enable for interrupt pin */
        uint8_t output_en = OUTPUT_ENABLE,
        /*! Input enable for interrupt pin */
        uint8_t input_en = INPUT_DISABLE,
        /*! Variable used to select the interrupt pin1 or pin2 for interrupt configuration. */
        uint8_t int_line = INTR1_MAP
    );

    bool configFeatureInterrupt(uint16_t  feature_interrupt_mask, bool enable);

    bool enablePedometerIRQ();

    bool enableTiltIRQ();

    bool enableWakeupIRQ();

    bool enableAnyNoMotionIRQ();

    bool enableActivityIRQ();

    bool disablePedometerIRQ();

    bool disableTiltIRQ();

    bool disableWakeupIRQ();

    bool disableAnyNoMotionIRQ();

    bool disableActivityIRQ();

    bool isActivity();

    bool isTilt();

    bool isDoubleTap();

    bool isAnyNoMotion();

    bool isPedometer();

private:

    bool interruptMap(uint8_t int_line, uint16_t int_map, uint8_t enable);

    /*!
     *  @brief This API sets the interrupt mode in the sensor.
     */
    bool setInterruptMode(uint8_t mode);

    bool feature_disable(uint8_t feature, uint8_t len, uint8_t *buffer);

    int feature_enable(uint8_t feature, uint8_t len, uint8_t *buffer);

    void update_len(uint8_t *len, uint8_t feature, uint8_t enable);

    bool configure();

    bool initImpl();

    uint16_t    int_status;
    uint8_t     int_line;
    std::unique_ptr<SensorCommBase> comm;
    std::unique_ptr<SensorHal> hal;
};
```

## B.2 `REG/BMA423Constants.h`

```cpp
/**
 *
 * @license MIT License
 *
 * Copyright (c) 2025 lewis he
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 *
 * @file      BMA423Constants.h
 * @author    Lewis He (lewishe@outlook.com)
 * @date      2025-01-17
 *
 */
#pragma once

#include <stdint.h>

#define BMA423_I2C_ADDR_PRIMARY             (0x18)
#define BMA423_I2C_ADDR_SECONDARY           (0x19)

class BMA423Constants
{
protected:
    static constexpr uint8_t BAM423_SENSOR_RESOLUTION   = (12);       /**\name BMA423 SENSOR RESOLUTION IN BITS*/
    static constexpr uint8_t RESET_REG                  = (0x7E);     /**\name BMA423 RESET REGISTER*/
    static constexpr uint8_t SOFT_RESET_CMD             = (0xB6);     /**\name Value to trigger soft-reset per datasheet */
    static constexpr uint8_t CHIP_ID_ADDR               = (0x00);     /**\name CHIP ID ADDRESS*/
    static constexpr uint8_t CHIP_ID                    = (0x13);     /**\name Chip ID of BMA423 sensor */
    static constexpr uint8_t POWER_CONF_ADDR            = (0x7C);     /**\name POWER_CTRL REGISTER*/
    static constexpr uint8_t POWER_CTRL_ADDR            = (0x7D);     /**\name POWER_CTRL REGISTER*/
    static constexpr uint8_t ADVANCE_POWER_SAVE_MSK     = (0x01);     /**\name ADVANCE POWER SAVE POSITION AND MASK*/
    static constexpr uint8_t INT_MAP_1_ADDR             = (0X56);     /**\name MAP INTERRUPT 1 and 2 REGISTERS*/
    static constexpr uint8_t INT_MAP_2_ADDR             = (0X57);     /**\name MAP INTERRUPT 1 and 2 REGISTERS*/
    static constexpr uint8_t INT_MAP_DATA_ADDR          = (0x58);     /**\name MAP INTERRUPT 1 and 2 REGISTERS*/
    static constexpr uint8_t INIT_CTRL_ADDR             = (0x59);     /**\name MAP INTERRUPT 1 and 2 REGISTERS*/
    static constexpr uint8_t RESERVED_REG_5B_ADDR       = (0x5B);     /**\name FEATURE CONFIG RELATED */
    static constexpr uint8_t RESERVED_REG_5C_ADDR       = (0x5C);     /**\name FEATURE CONFIG RELATED */
    static constexpr uint8_t FEATURE_CONFIG_ADDR        = (0x5E);     /**\name FEATURE CONFIG RELATED */
    static constexpr uint8_t INTERNAL_ERROR             = (0x5F);     /**\name FEATURE CONFIG RELATED */
    static constexpr uint8_t STEP_CNT_OUT_0_ADDR        = (0x1E);     /**\name GPIO REGISTERS*/
    static constexpr uint8_t HIGH_G_OUT_ADDR            = (0x1F);     /**\name GPIO REGISTERS*/
    static constexpr uint8_t ACTIVITY_OUT_ADDR          = (0x27);     /**\name GPIO REGISTERS*/
    static constexpr uint8_t ORIENTATION_OUT_ADDR       = (0x28);     /**\name GPIO REGISTERS*/
    static constexpr uint8_t INTERNAL_STAT              = (0x2A);     /**\name GPIO REGISTERS*/
    static constexpr uint8_t SENSORTIME_0_ADDR          = (0X18);     /**\name SENSOR TIME REGISTERS*/
    static constexpr uint8_t INT_STAT_0_ADDR            = (0X1C);     /**\name INTERRUPT/FEATURE STATUS REGISTERS*/
    static constexpr uint8_t INT_STAT_1_ADDR            = (0X1D);     /**\name INTERRUPT/FEATURE STATUS REGISTERS*/
    static constexpr uint8_t DATA_0_ADDR                = (0X0A);     /**\name AUX/ACCEL DATA BASE ADDRESS REGISTERS*/
    static constexpr uint8_t DATA_8_ADDR                = (0X12);     /**\name AUX/ACCEL DATA BASE ADDRESS REGISTERS*/
    static constexpr uint8_t ACCEL_CONFIG_ADDR          = (0X40);     /**\name AUX/ACCEL DATA BASE ADDRESS REGISTERS*/
    static constexpr uint8_t TEMPERATURE_ADDR           = (0X22);     /**\name AUX/ACCEL DATA BASE ADDRESS REGISTERS*/
    static constexpr uint8_t TEMPERATURE_INVALID_MARKER = (0x80);     /**\name Datasheet flag for invalid temp sample */
    static constexpr int32_t TEMPERATURE_LSB_MILLIC     = (500);      /**\name 0.5 °C resolution expressed in milli-degrees */
    static constexpr int32_t TEMPERATURE_OFFSET_MILLIC  = (23000);    /**\name Offset of 23 °C expressed in milli-degrees */
    static constexpr uint8_t INT1_IO_CTRL_ADDR          = (0X53);     /**\name INTERRUPT ENABLE REGISTERS*/
    static constexpr uint8_t INT2_IO_CTRL_ADDR          = (0X54);     /**\name INTERRUPT ENABLE REGISTERS*/
    static constexpr uint8_t INTR_LATCH_ADDR            = (0X55);     /**\name LATCH DURATION REGISTERS*/


    /**\name BUS READ AND WRITE LENGTH FOR MAG & ACCEL*/
    static constexpr uint8_t MAG_TRIM_DATA_SIZE         = (16);
    static constexpr uint8_t MAG_XYZ_DATA_LENGTH        = (6);
    static constexpr uint8_t MAG_XYZR_DATA_LENGTH       = (8);
    static constexpr uint8_t ACCEL_DATA_LENGTH          = (6);
    static constexpr uint8_t FIFO_DATA_LENGTH           = (2);
    static constexpr uint8_t TEMP_DATA_SIZE             = (1);



    /**\name Feature offset address */
    static constexpr uint8_t ANY_NO_MOTION_OFFSET     = (0x00);
    static constexpr uint8_t STEP_CNTR_OFFSET         = (0x36);
    static constexpr uint8_t STEP_CNTR_PARAM_OFFSET   = (0x04);
    static constexpr uint8_t WAKEUP_OFFSET            = (0x38);
    static constexpr uint8_t TILT_OFFSET              = (0x3A);
    static constexpr uint8_t CONFIG_ID_OFFSET         = (0x3C);
    static constexpr uint8_t AXES_REMAP_OFFSET        = (0x3E);

    /**\name Sensor feature size */
    static constexpr uint8_t FEATURE_SIZE             = (64);
    static constexpr uint8_t ANYMOTION_EN_LEN         = (2);
    static constexpr uint8_t RD_WR_MIN_LEN            = (2);

    /**************************************************************/
    /**\name    Remap Axes */
    /**************************************************************/
    static constexpr uint8_t X_AXIS_MASK              = (0x03);
    static constexpr uint8_t X_AXIS_SIGN_MASK         = (0x04);
    static constexpr uint8_t Y_AXIS_MASK              = (0x18);
    static constexpr uint8_t Y_AXIS_SIGN_MASK         = (0x20);
    static constexpr uint8_t Z_AXIS_MASK              = (0xC0);
    static constexpr uint8_t Z_AXIS_SIGN_MASK         = (0x01);



    /**\name ACCELEROMETER ENABLE POSITION AND MASK*/
    static constexpr uint8_t ACCEL_ENABLE_MSK           = (0x04);
    static constexpr uint8_t ASIC_INITIALIZED           = (0x01);

    /**************************************************************/
    /**\name    Step Counter & Detector */
    /**************************************************************/
    /**\name Step counter enable macros */
    static constexpr uint8_t STEP_CNTR_EN_POS         = (4);
    static constexpr uint8_t STEP_CNTR_EN_MSK         = (0x10);
    static constexpr uint8_t ACTIVITY_EN_MSK          = (0x20);

    /**\name Step counter watermark macros */
    static constexpr uint16_t STEP_CNTR_WM_MSK         = (0x03FF);

    /**\name Step counter reset macros */
    static constexpr uint8_t STEP_CNTR_RST_POS        = (2);
    static constexpr uint8_t STEP_CNTR_RST_MSK        = (0x04);

    /**\name Step detector enable macros */
    static constexpr uint8_t STEP_DETECTOR_EN_POS     = (3);
    static constexpr uint8_t STEP_DETECTOR_EN_MSK     = (0x08);

    /**\name Tilt enable macros */
    static constexpr uint8_t TILT_EN_MSK              = (0x01);

    /**\name Step count output length*/
    static constexpr uint8_t STEP_CNTR_DATA_SIZE      = (4);

    /**\name Wakeup enable macros */
    static constexpr uint8_t WAKEUP_EN_MSK            = (0x01);

    /**\name Wake up sensitivity macros */
    static constexpr uint8_t WAKEUP_SENS_POS          = (1);
    static constexpr uint8_t WAKEUP_SENS_MSK          = (0x0E);

    /**\name Tap selection macro */
    static constexpr uint8_t TAP_SEL_POS              = (4);
    static constexpr uint8_t TAP_SEL_MSK              = (0x10);

    /**************************************************************/
    /**\name    Any Motion */
    /**************************************************************/
    /**\name Any motion threshold macros */
    static constexpr uint8_t ANY_NO_MOTION_THRES_POS      = (0);
    static constexpr uint16_t ANY_NO_MOTION_THRES_MSK      = (0x07FF);

    /**\name Any motion selection macros */
    static constexpr uint8_t ANY_NO_MOTION_SEL_POS        = (3);
    static constexpr uint8_t ANY_NO_MOTION_SEL_MSK        = (0x08);

    /**\name Any motion enable macros */
    static constexpr uint8_t ANY_NO_MOTION_AXIS_EN_POS    = (5);
    static constexpr uint8_t ANY_NO_MOTION_AXIS_EN_MSK    = (0xE0);

    /**\name Any motion duration macros */
    static constexpr uint16_t ANY_NO_MOTION_DUR_MSK        = (0x1FFF);

    /**\name INTERRUPT MAPS    */
    static constexpr uint8_t INTR1_MAP       = (0);
    static constexpr uint8_t INTR2_MAP       = (1);



    /**\name    CONSTANTS */
    static constexpr uint8_t FIFO_CONFIG_LENGTH             = (2);
    static constexpr uint8_t ACCEL_CONFIG_LENGTH            = (2);
    static constexpr uint8_t FIFO_WM_LENGTH                 = (2);
    static constexpr uint16_t CONFIG_STREAM_SIZE             = (6144);
    static constexpr uint8_t NON_LATCH_MODE                 = (0);
    static constexpr uint8_t LATCH_MODE                     = (1);
    static constexpr uint8_t PUSH_PULL                      = (0);
    static constexpr uint8_t ACTIVE_HIGH                    = (1);
    static constexpr uint8_t ACTIVE_LOW                     = (0);
    static constexpr uint8_t EDGE_TRIGGER                   = (1);
    static constexpr uint8_t LEVEL_TRIGGER                  = (0);
    static constexpr uint8_t OUTPUT_ENABLE                  = (1);
    static constexpr uint8_t OUTPUT_DISABLE                 = (0);
    static constexpr uint8_t INPUT_ENABLE                   = (1);
    static constexpr uint8_t INPUT_DISABLE                  = (0);


    /**\name    OUTPUT TYPE ENABLE POSITION AND MASK*/
    static constexpr uint8_t INT_EDGE_CTRL_MASK            = (0x01);
    static constexpr uint8_t INT_EDGE_CTRL_POS             = (0x00);
    static constexpr uint8_t INT_LEVEL_MASK                = (0x02);
    static constexpr uint8_t INT_LEVEL_POS                 = (0x01);
    static constexpr uint8_t INT_OPEN_DRAIN_MASK           = (0x04);
    static constexpr uint8_t INT_OPEN_DRAIN_POS            = (0x02);
    static constexpr uint8_t INT_OUTPUT_EN_MASK            = (0x08);
    static constexpr uint8_t INT_OUTPUT_EN_POS             = (0x03);
    static constexpr uint8_t INT_INPUT_EN_MASK             = (0x10);
    static constexpr uint8_t INT_INPUT_EN_POS              = (0x04);


    /**\name Interrupt status macros */
    static constexpr uint8_t STEP_CNTR_INT                = (0x02);
    static constexpr uint8_t ACTIVITY_INT                 = (0x04);
    static constexpr uint8_t TILT_INT                     = (0x08);
    static constexpr uint8_t WAKEUP_INT                   = (0x20);
    static constexpr uint8_t ANY_NO_MOTION_INT            = (0x40);
    static constexpr uint8_t ERROR_INT                    = (0x80);

};
```

## B.3 `REG/BMA423Config.h` (6 KB config stream)

```cpp
/**
 *
 * @license MIT License
 *
 * Copyright (c) 2025 lewis he
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 *
 * @file      BMA423Config.h
 * @author    Lewis He (lewishe@outlook.com)
 * @date      2025-01-20
 *
 */
#pragma once
/**\name Feature configuration file */
static const unsigned char bma423_config_file[6144] = {
    0x80, 0x2e, 0xfc, 0x00, 0x80, 0x2e, 0xfe, 0x00, 0xc8, 0x2e, 0x00, 0x2e,
    0x80, 0x2e, 0xfa, 0x00, 0x80, 0x2e, 0x23, 0xb1, 0x80, 0x2e, 0xfd, 0x00,
    0x80, 0x2e, 0xfb, 0x00, 0x80, 0x2e, 0x5a, 0xb1, 0x50, 0x39, 0x21, 0x2e,
    0xb0, 0xf0, 0x10, 0x30, 0x21, 0x2e, 0x16, 0xf0, 0x80, 0x2e, 0xfc, 0x01,
    0x5d, 0x50, 0x45, 0x52, 0x01, 0x42, 0x3b, 0x80, 0x41, 0x30, 0x01, 0x42,
    0x3c, 0x80, 0x00, 0x2e, 0x01, 0x40, 0x01, 0x42, 0x21, 0x2e, 0xff, 0xaf,
    0xb8, 0x2e, 0xb6, 0xd6, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0xfd, 0x2d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x02, 0x01, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0xf8, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x49, 0x00, 0x24, 0x01, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x98, 0x2e,
    0x99, 0x01, 0x20, 0x26, 0x98, 0x2e, 0xf6, 0x00, 0x98, 0x2e, 0xe9, 0x01,
    0x10, 0x30, 0x21, 0x2e, 0x59, 0xf0, 0x98, 0x2e, 0xd8, 0x00, 0x00, 0x2e,
    0x00, 0x2e, 0xd0, 0x2e, 0x98, 0x2e, 0xdd, 0x00, 0x01, 0x2e, 0x56, 0x00,
    0x00, 0xb2, 0x11, 0x2f, 0x00, 0x30, 0x21, 0x2e, 0x56, 0x00, 0x41, 0x50,
    0x98, 0x2e, 0xcc, 0xb0, 0x41, 0x50, 0x98, 0x2e, 0x8f, 0xb4, 0x01, 0x2e,
    0x03, 0xf0, 0x0d, 0xbc, 0x0f, 0xb8, 0x00, 0x90, 0x02, 0x2f, 0x45, 0x50,
    0x21, 0x2e, 0xbc, 0xf0, 0x01, 0x2e, 0x55, 0x00, 0x00, 0xb2, 0x1a, 0x2f,
    0x00, 0x30, 0x21, 0x2e, 0x55, 0x00, 0x43, 0x50, 0x98, 0x2e, 0xcc, 0xb0,
    0x43, 0x50, 0x98, 0x2e, 0xdc, 0xb1, 0x43, 0x50, 0x98, 0x2e, 0x92, 0xb5,
    0x43, 0x50, 0x98, 0x2e, 0x00, 0xb0, 0x01, 0x2e, 0x1c, 0x01, 0x0f, 0xbc,
    0x0f, 0xb8, 0x00, 0x90, 0x45, 0x50, 0x02, 0x2f, 0x21, 0x2e, 0xbc, 0xf0,
    0x02, 0x2d, 0x21, 0x2e, 0xba, 0xf0, 0x98, 0x2e, 0xd8, 0x00, 0xc3, 0x2d,
    0x01, 0x2e, 0x55, 0xf0, 0xc0, 0x2e, 0x21, 0x2e, 0x55, 0xf0, 0x03, 0x2e,
    0x00, 0xf0, 0x45, 0x54, 0x01, 0x2e, 0x59, 0xf0, 0x4a, 0x0e, 0x02, 0x2f,
    0xf1, 0x33, 0x0d, 0x2c, 0x01, 0x08, 0xf2, 0x30, 0x4a, 0x08, 0x79, 0x84,
    0x82, 0xa2, 0x04, 0x2f, 0x02, 0x34, 0x82, 0x0a, 0x47, 0xa2, 0x03, 0x2c,
    0x10, 0x22, 0x45, 0x52, 0x01, 0x0a, 0xc0, 0x2e, 0x21, 0x2e, 0x59, 0xf0,
    0x00, 0x31, 0xc0, 0x2e, 0x21, 0x2e, 0xba, 0xf0, 0xc8, 0x2e, 0xc8, 0x2e,
    0xc8, 0x2e, 0xc8, 0x2e, 0xc8, 0x2e, 0x44, 0x47, 0xaa, 0x00, 0x05, 0x00,
    0x2d, 0x01, 0xd4, 0x7b, 0x3b, 0x01, 0xdb, 0x7a, 0x04, 0x00, 0x3f, 0x7b,
    0xcd, 0x6c, 0xc3, 0x04, 0x85, 0x09, 0xc3, 0x04, 0xec, 0xe6, 0x0c, 0x46,
    0x01, 0x00, 0x27, 0x00, 0x19, 0x00, 0x96, 0x00, 0xa0, 0x00, 0x01, 0x00,
    0x0c, 0x00, 0xf0, 0x3c, 0x00, 0x01, 0x01, 0x00, 0x03, 0x00, 0x01, 0x00,
    0x0e, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x43, 0x28, 0x88, 0x00,
    0x52, 0x00, 0x4f, 0x00, 0x80, 0x00, 0x5b, 0x00, 0x00, 0x40, 0xaf, 0x00,
    0xff, 0x00, 0xff, 0xb7, 0x00, 0x02, 0x00, 0xb0, 0x05, 0x80, 0xb1, 0xf0,
    0xc0, 0x00, 0x00, 0x01, 0x5e, 0xf0, 0x39, 0xf0, 0x89, 0xf0, 0x00, 0x20,
    0xff, 0x7f, 0x7d, 0x00, 0x5e, 0x00, 0x62, 0x00, 0x7c, 0x00, 0xff, 0xfb,
    0x52, 0xf0, 0x56, 0xf0, 0x33, 0x09, 0x33, 0x07, 0x00, 0x08, 0x90, 0x01,
    0x00, 0xf8, 0x67, 0x00, 0x4c, 0x04, 0xa0, 0x00, 0xe8, 0x03, 0x81, 0x00,
    0x82, 0x00, 0x6a, 0x00, 0x6d, 0x00, 0x6c, 0x00, 0xeb, 0x07, 0xae, 0x07,
    0x72, 0x00, 0x6f, 0x00, 0xa1, 0x01, 0x1e, 0x05, 0x47, 0xfd, 0x73, 0x00,
    0x77, 0x00, 0x79, 0x00, 0x76, 0x00, 0xcc, 0x00, 0x30, 0x50, 0x50, 0x40,
    0x00, 0x18, 0x50, 0x40, 0x56, 0x25, 0x47, 0x25, 0x00, 0x18, 0x2e, 0x00,
    0x41, 0x40, 0xa7, 0x02, 0x09, 0x18, 0xc6, 0x00, 0xfb, 0x7f, 0x00, 0x30,
    0x49, 0x52, 0x05, 0x30, 0x05, 0x2c, 0x17, 0x03, 0x1e, 0xbd, 0xd2, 0xba,
    0x92, 0xb8, 0x6a, 0x0b, 0x61, 0x0e, 0xf9, 0x2f, 0x61, 0x1a, 0x01, 0x2f,
    0x5d, 0x0e, 0xf5, 0x2f, 0xd4, 0x7f, 0x02, 0x30, 0x1f, 0x2c, 0xe3, 0x7f,
    0x85, 0x01, 0xd1, 0x03, 0x7c, 0x0e, 0x03, 0x2f, 0x7c, 0x1a, 0x0f, 0x2f,
    0x73, 0x0f, 0x0d, 0x2f, 0xe3, 0x6f, 0xde, 0x04, 0x5f, 0xba, 0x11, 0xbf,
    0xb4, 0x0b, 0xd4, 0x6f, 0x27, 0x07, 0xb3, 0x25, 0xd1, 0xbf, 0xeb, 0x7f,
    0x07, 0x00, 0xb4, 0x25, 0x96, 0x02, 0xdb, 0x7f, 0x2f, 0xbf, 0x9e, 0xbf,
    0x01, 0xb8, 0xd2, 0xba, 0x21, 0xb9, 0x92, 0xb8, 0x06, 0x0a, 0x6f, 0x0b,
    0x40, 0x90, 0xdf, 0x2f, 0x40, 0x91, 0xdd, 0x2f, 0xfb, 0x6f, 0xd0, 0x5f,
    0xb8, 0x2e, 0x57, 0x50, 0x41, 0x30, 0x02, 0x40, 0x51, 0x0a, 0x01, 0x42,
    0x18, 0x82, 0x4b, 0x50, 0x60, 0x42, 0x70, 0x3c, 0x4d, 0x54, 0x42, 0x42,
    0x69, 0x82, 0x82, 0x32, 0x43, 0x40, 0x18, 0x08, 0x02, 0x0a, 0x40, 0x42,
    0x42, 0x80, 0x02, 0x3f, 0x01, 0x40, 0x10, 0x50, 0x4a, 0x08, 0xfb, 0x7f,
    0x11, 0x42, 0x0b, 0x31, 0x0b, 0x42, 0x3e, 0x80, 0x01, 0x32, 0x01, 0x42,
    0x00, 0x2e, 0x01, 0x2e, 0x40, 0xf0, 0x13, 0x90, 0x20, 0x2f, 0x03, 0x30,
    0x51, 0x50, 0x4f, 0x54, 0xf4, 0x34, 0x06, 0x30, 0x55, 0x52, 0x55, 0x32,
    0x1d, 0x1a, 0xe3, 0x22, 0x18, 0x1a, 0x53, 0x58, 0xe3, 0x22, 0x04, 0x30,
    0xd5, 0x40, 0xb5, 0x0d, 0xe1, 0xbe, 0x6f, 0xbb, 0x80, 0x91, 0xa9, 0x0d,
    0x01, 0x89, 0xb5, 0x23, 0x10, 0xa1, 0xf7, 0x2f, 0xda, 0x0e, 0xf4, 0x34,
    0xeb, 0x2f, 0x01, 0x2e, 0x25, 0x00, 0x70, 0x1a, 0x00, 0x30, 0x21, 0x30,
    0x02, 0x2c, 0x08, 0x22, 0x30, 0x30, 0x00, 0xb2, 0x06, 0x2f, 0x21, 0x2e,
    0x59, 0xf0, 0x98, 0x2e, 0xd8, 0x00, 0x00, 0x2e, 0x00, 0x2e, 0xd0, 0x2e,
    0xfb, 0x6f, 0xf0, 0x5f, 0xb8, 0x2e, 0x01, 0x2e, 0xb1, 0xf0, 0x59, 0x52,
    0x01, 0x0a, 0x21, 0x2e, 0xb1, 0xf0, 0x01, 0x2e, 0x1c, 0x01, 0x0f, 0xbc,
    0x0f, 0xb8, 0x00, 0x90, 0x45, 0x50, 0x02, 0x2f, 0xc0, 0x2e, 0x21, 0x2e,
    0xbc, 0xf0, 0xc0, 0x2e, 0x21, 0x2e, 0xba, 0xf0, 0x1a, 0x24, 0x26, 0x00,
    0x80, 0x2e, 0x8f, 0x00, 0x03, 0x2e, 0x01, 0x01, 0x05, 0x2e, 0x01, 0x01,
    0x92, 0xbd, 0x20, 0x50, 0x03, 0x2e, 0x01, 0x01, 0xbf, 0xba, 0x21, 0xbd,
    0x2f, 0xbb, 0x1f, 0xba, 0x40, 0x91, 0xf0, 0x7f, 0x04, 0x2f, 0x80, 0x91,
    0x02, 0x2f, 0x00, 0xb3, 0x90, 0x2e, 0xc7, 0xb0, 0x03, 0x2e, 0x7b, 0x00,
    0x01, 0x80, 0x40, 0x90, 0x14, 0x2f, 0x41, 0x84, 0xf1, 0x6f, 0x25, 0x2e,
    0x7b, 0x00, 0x41, 0x40, 0x23, 0x2e, 0x5a, 0x00, 0x47, 0x52, 0x12, 0x40,
    0x52, 0x42, 0x02, 0x30, 0x00, 0x40, 0x40, 0x42, 0xe0, 0x5f, 0x25, 0x2e,
    0x57, 0x00, 0x25, 0x2e, 0x58, 0x00, 0x25, 0x2e, 0x5d, 0x00, 0xb8, 0x2e,
    0x07, 0x2e, 0x00, 0x01, 0x03, 0x2e, 0x01, 0x01, 0x05, 0x2e, 0x00, 0x01,
    0x24, 0xbd, 0x0f, 0x2e, 0x59, 0x00, 0xb5, 0xbd, 0x93, 0xbc, 0x2f, 0xb9,
    0xb5, 0xb9, 0x93, 0xb8, 0x3a, 0x1a, 0x06, 0x2f, 0x07, 0x30, 0x25, 0x2e,
    0x59, 0x00, 0x2f, 0x2e, 0x57, 0x00, 0x2f, 0x2e, 0x58, 0x00, 0x40, 0xb3,
    0x05, 0x30, 0x07, 0x30, 0x0a, 0x2f, 0xf7, 0x6f, 0xe6, 0x7f, 0x00, 0x2e,
    0xc6, 0x41, 0x0f, 0x2e, 0x5a, 0x00, 0xb7, 0x05, 0x80, 0xa9, 0xee, 0x05,
    0xf7, 0x23, 0xe6, 0x6f, 0x80, 0xb3, 0x06, 0x30, 0x09, 0x2f, 0xe7, 0x7f,
    0x00, 0x2e, 0x06, 0x40, 0x0f, 0x2e, 0x5b, 0x00, 0xb7, 0x05, 0x80, 0xa9,
    0xee, 0x05, 0xb7, 0x23, 0xe7, 0x6f, 0x00, 0xb3, 0x04, 0x30, 0x0b, 0x2f,
    0xf4, 0x6f, 0x02, 0x89, 0xe7, 0x7f, 0x00, 0x2e, 0x04, 0x41, 0x0f, 0x2e,
    0x5c, 0x00, 0x27, 0x05, 0x00, 0xa9, 0xec, 0x05, 0x27, 0x23, 0xe7, 0x6f,
    0x7b, 0x0f, 0x17, 0x30, 0x0b, 0x2f, 0x73, 0x0f, 0x05, 0x30, 0x17, 0x30,
    0x07, 0x2f, 0x63, 0x0f, 0x15, 0x30, 0x17, 0x30, 0x00, 0x2f, 0x07, 0x30,
    0xe3, 0x0e, 0x00, 0x2f, 0x05, 0x30, 0x80, 0x90, 0x05, 0x2e, 0x57, 0x00,
    0x13, 0x30, 0x13, 0x29, 0xf2, 0x6f, 0x47, 0x5c, 0x17, 0x2f, 0xc0, 0x91,
    0x05, 0x30, 0x0b, 0x2f, 0x07, 0x2e, 0x58, 0x00, 0xc1, 0x86, 0x2b, 0x2e,
    0x57, 0x00, 0x59, 0x0e, 0x27, 0x2e, 0x58, 0x00, 0x24, 0x2f, 0x2b, 0x2e,
    0x5d, 0x00, 0x22, 0x2d, 0x61, 0x0e, 0x29, 0x2e, 0x57, 0x00, 0x2b, 0x2e,
    0x58, 0x00, 0x1b, 0x2f, 0x27, 0x2e, 0x5d, 0x00, 0x19, 0x2d, 0x40, 0x91,
    0x05, 0x2f, 0x01, 0x30, 0x23, 0x2e, 0x57, 0x00, 0x23, 0x2e, 0x5d, 0x00,
    0x06, 0x2d, 0x29, 0x2e, 0x57, 0x00, 0x61, 0x0e, 0x01, 0x2f, 0x27, 0x2e,
    0x5d, 0x00, 0x81, 0x40, 0x23, 0x2e, 0x5a, 0x00, 0x30, 0x25, 0x47, 0x52,
    0xd4, 0x40, 0x54, 0x42, 0x00, 0x2e, 0xc3, 0x40, 0x43, 0x42, 0x00, 0x2e,
    0x03, 0x2e, 0x5d, 0x00, 0x40, 0xb2, 0x0d, 0x2f, 0x81, 0x40, 0x23, 0x2e,
    0x5a, 0x00, 0x11, 0x40, 0x91, 0x43, 0x01, 0x34, 0x00, 0x40, 0x80, 0x43,
    0x23, 0x2e, 0x5e, 0xf0, 0x03, 0x2d, 0x00, 0x30, 0x21, 0x2e, 0x7b, 0x00,
    0xe0, 0x5f, 0xb8, 0x2e, 0x50, 0x50, 0xf0, 0x7f, 0x1a, 0x25, 0x13, 0x40,
    0x7b, 0x84, 0xe0, 0x7f, 0x83, 0x42, 0x35, 0x30, 0x11, 0x40, 0x04, 0x40,
    0xc1, 0x7f, 0xd4, 0x7f, 0x86, 0x31, 0x07, 0x2e, 0x59, 0xf0, 0x03, 0x2e,
    0x1f, 0x01, 0x0d, 0x09, 0x02, 0xab, 0x05, 0x30, 0x8e, 0x09, 0x2c, 0x23,
    0xe3, 0xba, 0x42, 0xab, 0x16, 0x30, 0x75, 0x23, 0x59, 0x5c, 0x8e, 0x09,
    0x66, 0xbb, 0x82, 0xab, 0x27, 0x30, 0xbe, 0x23, 0x3e, 0x80, 0x25, 0x1a,
    0x06, 0x2f, 0x2e, 0x1a, 0x04, 0x2f, 0x26, 0x1a, 0x02, 0x2f, 0xf7, 0x3d,
    0x03, 0x2c, 0xdf, 0x08, 0x07, 0x32, 0xdf, 0x0a, 0x14, 0x01, 0x55, 0x01,
    0x04, 0x41, 0x14, 0x42, 0x16, 0x01, 0x42, 0x41, 0x45, 0x30, 0x4d, 0x09,
    0x04, 0x41, 0x12, 0x42, 0x04, 0x42, 0x40, 0xb3, 0x04, 0x2f, 0xf0, 0x6f,
    0x02, 0x30, 0x04, 0x40, 0x94, 0x04, 0x02, 0x42, 0x00, 0x32, 0x08, 0x08,
    0x00, 0xb2, 0x00, 0x30, 0x05, 0x2f, 0xe2, 0x6f, 0x00, 0x2e, 0x84, 0x40,
    0x04, 0x05, 0x84, 0x42, 0x00, 0x2e, 0x5b, 0x54, 0x4a, 0x08, 0x40, 0xb2,
    0xf1, 0x6f, 0x04, 0x2f, 0x42, 0x82, 0x00, 0x2e, 0x42, 0x40, 0x02, 0x04,
    0x40, 0x42, 0xb0, 0x5f, 0x27, 0x2e, 0x59, 0xf0, 0xb8, 0x2e, 0x50, 0x50,
    0xf7, 0x7f, 0x00, 0x2e, 0x0f, 0x2e, 0xb8, 0xf0, 0xf8, 0xbf, 0xff, 0xbb,
    0xc0, 0xb3, 0x2a, 0x2f, 0x0f, 0x2e, 0x01, 0xf0, 0xfe, 0xbf, 0xe6, 0x7f,
    0x7e, 0xbb, 0xd5, 0x7f, 0x37, 0x30, 0x5f, 0x5a, 0xbe, 0x05, 0x67, 0x41,
    0xc4, 0x7f, 0x78, 0xbe, 0x47, 0x41, 0x27, 0x0b, 0xb3, 0x7f, 0xe6, 0x11,
    0x41, 0x56, 0x43, 0x89, 0xd7, 0x42, 0x00, 0x2e, 0x27, 0x41, 0x05, 0x41,
    0xf8, 0xbf, 0x7d, 0x0b, 0x6e, 0x11, 0x03, 0x8f, 0xd5, 0x42, 0x14, 0x30,
    0xe5, 0x41, 0xc7, 0x41, 0xd8, 0xbe, 0x6f, 0x0b, 0x6e, 0x11, 0xc5, 0x42,
    0x29, 0x2e, 0x56, 0x00, 0x45, 0x56, 0x27, 0x2e, 0xb8, 0xf0, 0xe6, 0x6f,
    0xd5, 0x6f, 0xc4, 0x6f, 0xb3, 0x6f, 0xf7, 0x6f, 0xb0, 0x5f, 0xc8, 0x2e,
    0x50, 0x50, 0xe5, 0x7f, 0xd7, 0x7f, 0xf6, 0x7f, 0x36, 0x30, 0x0b, 0x2e,
    0x01, 0xf0, 0xde, 0xbe, 0xde, 0xbb, 0x61, 0x5a, 0xb7, 0x05, 0x67, 0x41,
    0xc4, 0x7f, 0x78, 0xbe, 0x47, 0x41, 0x27, 0x0b, 0xb3, 0x7f, 0xe6, 0x11,
    0x43, 0x56, 0x43, 0x89, 0xd7, 0x42, 0x00, 0x2e, 0x27, 0x41, 0x05, 0x41,
    0xf8, 0xbf, 0x7d, 0x0b, 0x6e, 0x11, 0x03, 0x8f, 0xd5, 0x42, 0x14, 0x30,
    0xe5, 0x41, 0xc7, 0x41, 0xd8, 0xbe, 0x6f, 0x0b, 0x6e, 0x11, 0xc5, 0x42,
    0x29, 0x2e, 0x55, 0x00, 0x03, 0x31, 0x27, 0x2e, 0xb8, 0xf0, 0xf6, 0x6f,
    0xe5, 0x6f, 0xd7, 0x6f, 0xc4, 0x6f, 0xb3, 0x6f, 0xb0, 0x5f, 0xc8, 0x2e,
    0x40, 0x50, 0xf6, 0x7f, 0x1a, 0x18, 0x63, 0x56, 0x33, 0x00, 0x06, 0x30,
    0xfe, 0x03, 0x0e, 0xb8, 0xf2, 0xbf, 0x07, 0x0a, 0x2a, 0x18, 0x63, 0x5a,
    0xb5, 0x01, 0x03, 0x30, 0xfb, 0x03, 0x6e, 0xbb, 0xf2, 0xbf, 0xe1, 0x7f,
    0xf7, 0x0b, 0x56, 0x40, 0x36, 0x25, 0x46, 0x40, 0x06, 0x28, 0xc7, 0x7f,
    0x22, 0x18, 0xd1, 0x7f, 0xb5, 0x00, 0x01, 0x30, 0x39, 0x03, 0x2e, 0xb9,
    0x42, 0xbe, 0x14, 0x0b, 0xf2, 0x6f, 0x10, 0x18, 0xb5, 0x00, 0xb9, 0x03,
    0x2e, 0xb9, 0x62, 0xbf, 0x96, 0x0a, 0xb6, 0x6f, 0x30, 0x18, 0x75, 0x01,
    0xb9, 0x03, 0x5c, 0x28, 0xe2, 0xbf, 0xde, 0xb9, 0xd6, 0x6f, 0xdf, 0x0a,
    0x8a, 0x28, 0xc4, 0x6f, 0x82, 0x43, 0x23, 0x29, 0xe5, 0x6f, 0xc0, 0x2e,
    0x44, 0x43, 0xc0, 0x5f, 0x40, 0x50, 0xd0, 0x7f, 0x4a, 0x17, 0x00, 0x40,
    0x01, 0x18, 0x46, 0x25, 0x07, 0x25, 0x65, 0x56, 0xd9, 0x04, 0x53, 0x18,
    0xeb, 0x18, 0x05, 0x30, 0x49, 0x16, 0x69, 0x06, 0xca, 0x18, 0xa6, 0x00,
    0xc7, 0x02, 0x65, 0x58, 0xcb, 0x7f, 0x98, 0x2e, 0x7f, 0xb6, 0xcb, 0x6f,
    0xd2, 0x6f, 0xc0, 0x2e, 0x80, 0x42, 0xc0, 0x5f, 0x09, 0x2e, 0x1b, 0x01,
    0x05, 0x2e, 0x1b, 0x01, 0xa3, 0xbc, 0x44, 0xbe, 0x90, 0x50, 0x4f, 0xb9,
    0x07, 0x2e, 0x1b, 0x01, 0x4a, 0x25, 0x9f, 0xb8, 0x39, 0x8f, 0xb2, 0xbd,
    0xf2, 0x7f, 0xbf, 0xb9, 0xeb, 0x7f, 0x8a, 0x0a, 0x37, 0x89, 0x0b, 0x30,
    0x93, 0x0a, 0x8b, 0x7f, 0xcb, 0x43, 0x0b, 0x43, 0x80, 0xb2, 0xd3, 0x7f,
    0xc1, 0x7f, 0x90, 0x2e, 0x87, 0xb2, 0x20, 0x25, 0x01, 0x2e, 0x64, 0x00,
    0x01, 0x90, 0x0e, 0x2f, 0x67, 0x52, 0x01, 0x2e, 0x61, 0x00, 0xb4, 0x7f,
    0xa2, 0x7f, 0x98, 0x2e, 0x8d, 0xb2, 0x00, 0x30, 0x21, 0x2e, 0x64, 0x00,
    0xc1, 0x6f, 0xd3, 0x6f, 0xa2, 0x6f, 0xb4, 0x6f, 0x0b, 0x30, 0x01, 0x2e,
    0x1b, 0x01, 0x06, 0xbc, 0x06, 0xbb, 0x57, 0x25, 0x01, 0x2e, 0x1b, 0x01,
    0x94, 0xb1, 0x05, 0xbc, 0xb6, 0x7f, 0x0f, 0xbb, 0x6b, 0x50, 0x80, 0xb3,
    0x0f, 0x2f, 0x0d, 0x2e, 0x1b, 0x01, 0x6f, 0x5e, 0xb7, 0x09, 0x2d, 0x2e,
    0x1b, 0x01, 0x71, 0x5c, 0x69, 0x5e, 0x9b, 0x43, 0x9b, 0x43, 0xdb, 0x43,
    0x9b, 0x43, 0x1b, 0x42, 0xcb, 0x43, 0x0b, 0x42, 0x8b, 0x43, 0x40, 0xb2,
    0x05, 0x2f, 0x69, 0x50, 0x00, 0x2e, 0x16, 0x40, 0x0b, 0x40, 0x76, 0x7f,
    0x8b, 0x7f, 0xcb, 0x0a, 0x01, 0x2e, 0x61, 0x00, 0x67, 0x52, 0x6d, 0x5c,
    0x98, 0x2e, 0xd3, 0xb2, 0x90, 0x6f, 0x00, 0xb2, 0x0b, 0x2f, 0xf0, 0x6f,
    0x00, 0xb2, 0x08, 0x2f, 0x69, 0x58, 0x6b, 0x50, 0x12, 0x41, 0x12, 0x42,
    0x21, 0x30, 0x04, 0x41, 0x04, 0x42, 0x23, 0x2e, 0x5e, 0xf0, 0xc0, 0x6f,
    0x00, 0xb2, 0x26, 0x2f, 0x74, 0x6f, 0x80, 0x6f, 0x71, 0x54, 0x88, 0xbd,
    0xc8, 0xb8, 0x4b, 0x0a, 0x94, 0x42, 0x91, 0x42, 0x90, 0x42, 0x88, 0xba,
    0x69, 0x52, 0xf3, 0x6f, 0x54, 0x42, 0x85, 0x42, 0xc0, 0x90, 0x40, 0x42,
    0x15, 0x2f, 0x6b, 0x52, 0x00, 0x2e, 0x52, 0x40, 0x41, 0x40, 0xa2, 0x04,
    0x41, 0x06, 0x40, 0xaa, 0x04, 0x2f, 0x40, 0x90, 0x0b, 0x2f, 0xb1, 0x6f,
    0x4a, 0x0f, 0x08, 0x2f, 0xb2, 0x6f, 0x80, 0xb2, 0x05, 0x2f, 0x6b, 0x54,
    0x21, 0x30, 0x94, 0x42, 0x80, 0x42, 0x23, 0x2e, 0x5e, 0xf0, 0xd0, 0x6f,
    0x00, 0xb2, 0x13, 0x2f, 0x01, 0x2e, 0x60, 0x00, 0x09, 0x2e, 0x7c, 0x00,
    0x04, 0x1a, 0x0d, 0x2f, 0x73, 0x50, 0x29, 0x2e, 0x60, 0x00, 0x24, 0x42,
    0x44, 0x30, 0x02, 0x40, 0x02, 0x42, 0x09, 0x80, 0x00, 0x2e, 0x04, 0x42,
    0x03, 0x2d, 0x10, 0x30, 0x21, 0x2e, 0x64, 0x00, 0xeb, 0x6f, 0x70, 0x5f,
    0xb8, 0x2e, 0x09, 0x86, 0x49, 0x54, 0xe4, 0x40, 0xc3, 0x80, 0x94, 0x04,
    0xc3, 0x40, 0x13, 0x05, 0x05, 0x40, 0x25, 0x05, 0x8a, 0x17, 0x73, 0x30,
    0x73, 0x09, 0x8c, 0x17, 0xf3, 0x08, 0xe3, 0x00, 0x4c, 0x82, 0x95, 0x00,
    0xb3, 0xb5, 0x23, 0xb5, 0x53, 0x42, 0x52, 0x42, 0x53, 0x42, 0x42, 0x42,
    0x71, 0x82, 0x75, 0x54, 0x52, 0x42, 0x10, 0x50, 0x77, 0x54, 0x52, 0x42,
    0xfb, 0x7f, 0x22, 0x30, 0x79, 0x56, 0x43, 0x42, 0x44, 0x82, 0x0b, 0x30,
    0x52, 0x42, 0x5b, 0x42, 0x7c, 0x84, 0x4b, 0x42, 0x35, 0x82, 0x8c, 0x80,
    0x8b, 0x42, 0x0b, 0x42, 0x39, 0x80, 0x04, 0x30, 0x0b, 0x42, 0x37, 0x80,
    0x15, 0x30, 0x60, 0x25, 0x98, 0x2e, 0xc6, 0xb2, 0x8b, 0x83, 0xfb, 0x6f,
    0x65, 0x42, 0xc0, 0x2e, 0x44, 0x42, 0xf0, 0x5f, 0x05, 0x80, 0x02, 0x30,
    0x51, 0x82, 0x02, 0x42, 0x13, 0x30, 0x41, 0x40, 0x4b, 0x08, 0x7b, 0x54,
    0x3e, 0x80, 0x51, 0x14, 0xc0, 0x2e, 0x01, 0x42, 0x00, 0x2e, 0x40, 0x51,
    0xd1, 0x7f, 0x12, 0x25, 0x02, 0x30, 0x42, 0x43, 0x32, 0x30, 0x82, 0x43,
    0xc6, 0x7f, 0xe5, 0x7f, 0xb4, 0x7f, 0xa3, 0x7f, 0x90, 0x7f, 0x8b, 0x7f,
    0x98, 0x2e, 0x54, 0x01, 0xc0, 0x7e, 0x00, 0xac, 0x01, 0x2f, 0x65, 0x50,
    0xc0, 0x7e, 0x00, 0x2e, 0x90, 0x6f, 0x09, 0x8a, 0xd1, 0x6f, 0x75, 0x7f,
    0x4c, 0x82, 0x63, 0x41, 0x65, 0x7f, 0x11, 0x7f, 0x00, 0x2e, 0x64, 0x41,
    0x44, 0x85, 0x52, 0x7f, 0x45, 0x7f, 0x00, 0x2e, 0xa6, 0x40, 0x80, 0x40,
    0x32, 0x7f, 0x82, 0x8e, 0xc2, 0x6e, 0x45, 0x41, 0xf0, 0x7f, 0x27, 0x7f,
    0x02, 0x7f, 0x98, 0x2e, 0x8a, 0xb1, 0x23, 0x6f, 0xd1, 0x6f, 0xc2, 0x40,
    0xf9, 0x86, 0x23, 0x7f, 0x80, 0xb2, 0xe0, 0x7e, 0x0f, 0x2f, 0x32, 0x6f,
    0x64, 0x6f, 0x82, 0x40, 0xf2, 0x7f, 0x4e, 0x82, 0x42, 0x6f, 0x50, 0x6f,
    0x73, 0x6f, 0x85, 0x40, 0xc3, 0x40, 0x04, 0x41, 0x06, 0x40, 0xe2, 0x6e,
    0x98, 0x2e, 0x8a, 0xb1, 0xe0, 0x7e, 0xf3, 0x31, 0x10, 0x6f, 0x36, 0x80,
    0xe1, 0x6e, 0x02, 0x40, 0x71, 0x7f, 0x51, 0x04, 0x02, 0x30, 0x40, 0xa8,
    0x91, 0x04, 0x4a, 0x22, 0x89, 0x16, 0x93, 0x08, 0x4a, 0x00, 0x95, 0xb4,
    0x09, 0x18, 0x8e, 0x16, 0x13, 0x30, 0x93, 0x08, 0x21, 0x6f, 0x60, 0x7f,
    0x4d, 0x86, 0x02, 0x80, 0xb2, 0x00, 0x41, 0x40, 0x21, 0xb5, 0x50, 0x7f,
    0x43, 0x7f, 0x98, 0x2e, 0xc2, 0xb1, 0x40, 0x6f, 0x62, 0x6f, 0x55, 0x6f,
    0x13, 0x40, 0x84, 0x40, 0x01, 0x40, 0x45, 0x41, 0x42, 0xbe, 0x1d, 0x18,
    0x4c, 0x04, 0x31, 0x0f, 0x04, 0x8a, 0xc0, 0x6f, 0x11, 0x30, 0x02, 0x2f,
    0x00, 0x2e, 0x03, 0x2c, 0x01, 0x42, 0x23, 0x30, 0x03, 0x42, 0x00, 0x2e,
    0xd6, 0x6f, 0x44, 0x41, 0x8a, 0x87, 0x76, 0x8b, 0x00, 0xb3, 0x53, 0x7f,
    0x15, 0x2f, 0x04, 0x6f, 0x7d, 0x5e, 0x8b, 0x8d, 0xe7, 0x01, 0xc0, 0xa5,
    0x84, 0x41, 0x01, 0x2f, 0x00, 0xa1, 0x03, 0x2f, 0xc0, 0xad, 0x08, 0x2f,
    0x00, 0xa5, 0x06, 0x2f, 0xc6, 0x40, 0x81, 0x8d, 0x07, 0x30, 0x3c, 0x05,
    0xd6, 0x42, 0x04, 0x2c, 0xc4, 0x42, 0x02, 0x2c, 0x07, 0x30, 0x07, 0x30,
    0x86, 0x86, 0x94, 0x6f, 0xd7, 0x7e, 0x0e, 0x8d, 0x00, 0x40, 0x74, 0x89,
    0xc7, 0x40, 0x02, 0xb2, 0xf9, 0x29, 0x45, 0x41, 0x86, 0x41, 0xbe, 0x80,
    0x21, 0x41, 0x75, 0x23, 0x82, 0x40, 0xc7, 0x42, 0x45, 0x7f, 0x34, 0x7f,
    0x20, 0x7f, 0x98, 0x2e, 0xc2, 0xb1, 0x31, 0x6f, 0x60, 0x6f, 0x24, 0x6f,
    0x22, 0x40, 0x05, 0x41, 0x43, 0x40, 0x13, 0x01, 0x43, 0x86, 0xac, 0x0f,
    0xd1, 0x6f, 0x30, 0x7f, 0x00, 0x2f, 0x44, 0x42, 0x48, 0x8a, 0x41, 0x88,
    0xe1, 0x40, 0x13, 0x7f, 0x04, 0x7f, 0xf5, 0x7e, 0x98, 0x2e, 0xc2, 0xb1,
    0x11, 0x6f, 0x60, 0x6f, 0x34, 0x6f, 0x42, 0x40, 0x03, 0x40, 0x9a, 0x04,
    0x04, 0x41, 0x43, 0x82, 0xa2, 0x0e, 0x03, 0x6f, 0x00, 0x2f, 0xc2, 0x42,
    0x00, 0x2e, 0x41, 0x40, 0x72, 0x6f, 0x98, 0x2e, 0xc2, 0xb1, 0x25, 0x6f,
    0x72, 0x6f, 0x53, 0x41, 0x93, 0x0e, 0xd1, 0x6f, 0x46, 0x80, 0x1b, 0x30,
    0x03, 0x30, 0x0c, 0x2f, 0x04, 0x40, 0x00, 0x91, 0x42, 0x42, 0x08, 0x2f,
    0xf6, 0x6e, 0x44, 0x6f, 0x86, 0x41, 0xb4, 0x0e, 0x03, 0x2f, 0x02, 0x88,
    0xdb, 0x7e, 0x03, 0x43, 0x0b, 0x42, 0x46, 0x8d, 0x44, 0x41, 0x47, 0x80,
    0x05, 0x6f, 0x94, 0x0f, 0x76, 0x7f, 0x60, 0x7f, 0x02, 0x2f, 0x45, 0x89,
    0x42, 0x43, 0x03, 0x43, 0x49, 0x88, 0xa5, 0x6f, 0x40, 0x91, 0xa4, 0x7f,
    0x15, 0x30, 0xe2, 0x6f, 0xd3, 0x6e, 0x03, 0x2f, 0x04, 0x30, 0x83, 0x42,
    0x80, 0x2e, 0x77, 0xb4, 0x04, 0x40, 0x25, 0x29, 0x04, 0x42, 0x83, 0x42,
    0x45, 0x82, 0x94, 0x6f, 0x04, 0x85, 0xc0, 0xb2, 0x90, 0x2e, 0x63, 0xb4,
    0x15, 0x87, 0x3c, 0x8c, 0xc4, 0x40, 0x46, 0x7f, 0xc2, 0x86, 0x07, 0x40,
    0x86, 0x41, 0xf4, 0xbf, 0x00, 0xb3, 0x0c, 0x2f, 0x90, 0x6f, 0x16, 0x80,
    0x46, 0x25, 0x00, 0x40, 0x57, 0x25, 0x04, 0x18, 0xae, 0x0e, 0x10, 0x30,
    0x06, 0x30, 0x75, 0x25, 0x46, 0x23, 0x60, 0x6f, 0x64, 0x25, 0xc4, 0x40,
    0xfa, 0x86, 0x00, 0xb3, 0x33, 0x7f, 0x09, 0x2f, 0x93, 0x6f, 0xd8, 0x88,
    0x53, 0x6f, 0x04, 0x41, 0xc3, 0x40, 0xdc, 0x0e, 0x13, 0x30, 0x04, 0x30,
    0xdc, 0x22, 0xb3, 0x25, 0x40, 0xb3, 0x02, 0x2f, 0x3b, 0x25, 0xc0, 0x90,
    0x05, 0x2f, 0x91, 0x6f, 0xd0, 0x6f, 0x98, 0x2e, 0xc6, 0xb2, 0x4d, 0x2c,
    0x04, 0x30, 0x8d, 0x88, 0x43, 0x40, 0x82, 0x40, 0x54, 0x7f, 0xda, 0x0f,
    0x04, 0x30, 0x08, 0x2f, 0xc1, 0x80, 0x40, 0x42, 0xc2, 0x0f, 0x02, 0x2f,
    0x00, 0x30, 0xc0, 0x7e, 0x1b, 0x2d, 0xc0, 0x7e, 0x19, 0x2d, 0xe1, 0xbc,
    0x92, 0x6f, 0x4f, 0x04, 0x90, 0x84, 0x40, 0xa8, 0x21, 0x05, 0x83, 0x40,
    0x4c, 0x22, 0x4b, 0x0e, 0xb6, 0x84, 0x21, 0x30, 0x02, 0x2f, 0x11, 0x30,
    0x04, 0x2c, 0xc1, 0x7e, 0xe3, 0x6f, 0xc1, 0x7e, 0xc1, 0x42, 0x00, 0x2e,
    0x00, 0x40, 0x81, 0x40, 0x04, 0xbd, 0x40, 0x6f, 0x98, 0x2e, 0xc2, 0xb1,
    0x50, 0x6f, 0x11, 0x30, 0x02, 0x40, 0x51, 0x08, 0xc3, 0x6e, 0x03, 0x80,
    0x99, 0x15, 0x0b, 0x40, 0xb1, 0x6f, 0xd0, 0x6f, 0xb6, 0x7f, 0x5b, 0x7f,
    0x04, 0x30, 0x4d, 0x54, 0x03, 0x30, 0x11, 0x2c, 0x10, 0x80, 0x55, 0x6f,
    0x06, 0x40, 0x75, 0x01, 0x58, 0xbb, 0x6a, 0x09, 0x05, 0x42, 0xc1, 0x86,
    0x47, 0x40, 0x51, 0x25, 0xbe, 0x01, 0x56, 0x43, 0x00, 0x2e, 0x46, 0x41,
    0xf4, 0x03, 0xb6, 0x6f, 0x47, 0x43, 0x5e, 0x0e, 0xed, 0x2f, 0x31, 0x6f,
    0x60, 0x6f, 0x42, 0x40, 0x15, 0x30, 0x02, 0x82, 0x95, 0x08, 0x04, 0x42,
    0x52, 0x42, 0x02, 0x2c, 0x44, 0x42, 0x04, 0x30, 0x3e, 0x8e, 0x91, 0x6f,
    0x4f, 0x8c, 0x02, 0x40, 0x83, 0x41, 0xb5, 0x8d, 0x93, 0x0e, 0xd0, 0x6f,
    0x01, 0x2f, 0x98, 0x2e, 0xc6, 0xb2, 0x00, 0x2e, 0xc0, 0x41, 0x81, 0x41,
    0xc1, 0x0f, 0xc0, 0x6f, 0x01, 0x2f, 0x04, 0x42, 0x00, 0x2e, 0x70, 0x6f,
    0x3c, 0x82, 0x00, 0x40, 0x41, 0x40, 0x89, 0x16, 0x95, 0x08, 0x4a, 0x00,
    0x04, 0xbc, 0x91, 0xb4, 0x01, 0x0e, 0xe0, 0x6f, 0x07, 0x2f, 0xa1, 0x6f,
    0x00, 0x2e, 0x41, 0x40, 0x40, 0xb2, 0x02, 0x2f, 0xa1, 0x6f, 0x05, 0x42,
    0x44, 0x42, 0x00, 0x2e, 0x8b, 0x6f, 0xc0, 0x5e, 0xb8, 0x2e, 0x03, 0x2e,
    0x1c, 0x01, 0x9c, 0xbc, 0x1d, 0xb9, 0x02, 0x82, 0x25, 0x2e, 0x8e, 0x00,
    0x83, 0x56, 0x13, 0x18, 0x01, 0x2e, 0x66, 0x00, 0x43, 0x40, 0xd8, 0x04,
    0x05, 0x2e, 0x65, 0x00, 0x40, 0x50, 0x27, 0x2e, 0x65, 0x00, 0xfb, 0x7f,
    0xda, 0x05, 0x8b, 0x50, 0x4b, 0x40, 0x02, 0x40, 0x81, 0x82, 0x01, 0x42,
    0x03, 0x80, 0x81, 0x52, 0xb1, 0x00, 0x03, 0x40, 0x3b, 0x82, 0x85, 0x58,
    0x14, 0x01, 0xc0, 0xb2, 0x37, 0x2e, 0x66, 0x00, 0xd1, 0x7f, 0xe2, 0x7f,
    0x04, 0x2f, 0x05, 0x2e, 0x6b, 0x00, 0x81, 0x84, 0x25, 0x2e, 0x6b, 0x00,
    0x62, 0x40, 0x3a, 0x0f, 0x45, 0x40, 0xc1, 0x7f, 0x21, 0x30, 0x12, 0x30,
    0x42, 0x2f, 0x0d, 0x2e, 0x69, 0x00, 0x3e, 0x0e, 0x33, 0x2f, 0x05, 0x2e,
    0x6a, 0x00, 0x01, 0x35, 0x91, 0x0e, 0x01, 0x30, 0x03, 0x2f, 0x09, 0x2e,
    0x6e, 0x00, 0x00, 0xb3, 0x24, 0x2f, 0xc0, 0x35, 0x90, 0x0e, 0x39, 0x2f,
    0x8f, 0x50, 0x02, 0x30, 0x01, 0x40, 0x7f, 0x82, 0x43, 0xa2, 0x02, 0x2f,
    0x00, 0x2e, 0x0c, 0x2c, 0x01, 0x30, 0xc0, 0xb2, 0x11, 0x30, 0x02, 0x2f,
    0x25, 0x2e, 0x6d, 0x00, 0x03, 0x2d, 0x23, 0x2e, 0x6d, 0x00, 0x21, 0x30,
    0x25, 0x2e, 0x6b, 0x00, 0x42, 0xb2, 0x04, 0x2f, 0x41, 0xb2, 0x02, 0x2f,
    0x25, 0x2e, 0x6d, 0x00, 0x31, 0x30, 0x3e, 0x80, 0x04, 0x86, 0x25, 0x2e,
    0x6c, 0x00, 0x02, 0x42, 0xc2, 0x42, 0x18, 0x2d, 0x02, 0x35, 0x01, 0x42,
    0x25, 0x2e, 0x6a, 0x00, 0x13, 0x2d, 0x2c, 0x04, 0x38, 0x1e, 0x21, 0x2e,
    0x69, 0x00, 0x7f, 0x50, 0x11, 0x30, 0x22, 0x30, 0x98, 0x2e, 0x66, 0xb5,
    0x09, 0x2c, 0x01, 0x30, 0x2c, 0x00, 0x38, 0x1c, 0x21, 0x2e, 0x68, 0x00,
    0x7f, 0x50, 0x98, 0x2e, 0x66, 0xb5, 0x01, 0x30, 0xc0, 0x6f, 0xd4, 0xb1,
    0xf5, 0xbd, 0x6b, 0xba, 0x91, 0x5a, 0x02, 0x40, 0x15, 0x18, 0xf5, 0xbe,
    0xeb, 0xbb, 0xe3, 0x0a, 0x3d, 0x0b, 0xd2, 0x6f, 0xe3, 0x00, 0x84, 0x40,
    0x63, 0x05, 0x93, 0x58, 0x2c, 0x18, 0xf5, 0xbe, 0x03, 0x42, 0xeb, 0xbb,
    0xfd, 0x0b, 0xe0, 0x6f, 0x58, 0x01, 0xdf, 0x01, 0x7d, 0x1f, 0x95, 0x42,
    0x18, 0x04, 0x85, 0x40, 0x5d, 0x05, 0x2c, 0x18, 0x75, 0xbe, 0xeb, 0xba,
    0x2c, 0x0b, 0xdc, 0x04, 0x18, 0x1c, 0x80, 0x42, 0x84, 0x80, 0x02, 0x30,
    0x00, 0x40, 0x00, 0xb2, 0x0c, 0x2f, 0x01, 0x2e, 0x6b, 0x00, 0x03, 0x35,
    0x83, 0x0e, 0x07, 0x2f, 0x8d, 0x50, 0x3e, 0x80, 0x25, 0x2e, 0x6d, 0x00,
    0x02, 0x42, 0x03, 0x80, 0x00, 0x2e, 0x02, 0x42, 0x40, 0xb2, 0x04, 0x2f,
    0x8b, 0x50, 0x04, 0x80, 0x25, 0x2e, 0x6a, 0x00, 0x02, 0x42, 0x42, 0xb2,
    0x89, 0x56, 0x9a, 0x22, 0x41, 0xb2, 0x01, 0x2e, 0x1c, 0x01, 0x87, 0x52,
    0x0b, 0xbc, 0x8a, 0x22, 0x0f, 0xb8, 0x00, 0x90, 0x01, 0x32, 0x06, 0x2f,
    0x10, 0x30, 0x90, 0x08, 0x80, 0xb2, 0x08, 0x2f, 0x23, 0x2e, 0x5e, 0xf0,
    0x06, 0x2d, 0x20, 0x30, 0x90, 0x08, 0x80, 0xb2, 0x01, 0x2f, 0x23, 0x2e,
    0x5e, 0xf0, 0xfb, 0x6f, 0xc0, 0x5f, 0xb8, 0x2e, 0x07, 0x86, 0xfc, 0x88,
    0xc6, 0x40, 0x05, 0x41, 0x31, 0x1a, 0x12, 0x2f, 0x80, 0x91, 0x22, 0x2f,
    0x01, 0x35, 0x29, 0x0f, 0x0a, 0x2f, 0x06, 0x80, 0x00, 0x2e, 0x00, 0x40,
    0x00, 0xb2, 0x01, 0x2f, 0x44, 0xa9, 0x03, 0x2f, 0x00, 0x30, 0xc0, 0x42,
    0x00, 0x43, 0xb8, 0x2e, 0xc2, 0x42, 0x01, 0x43, 0xb8, 0x2e, 0x01, 0x35,
    0xa9, 0x0e, 0x0e, 0x2f, 0x03, 0x3b, 0xeb, 0x00, 0xcc, 0xa8, 0x0a, 0x2f,
    0x05, 0x86, 0xc2, 0x80, 0xc3, 0x40, 0x02, 0x42, 0x3c, 0x84, 0xc1, 0x80,
    0x81, 0x42, 0x82, 0x84, 0xc0, 0x2e, 0x80, 0x42, 0x00, 0x2e, 0xb8, 0x2e,
    0x03, 0x2e, 0x1d, 0x01, 0x9f, 0xbc, 0x9f, 0xb8, 0x90, 0x50, 0x40, 0xb2,
    0x90, 0x2e, 0x71, 0xb6, 0x12, 0x40, 0x03, 0x30, 0x11, 0x40, 0x80, 0xa8,
    0x5a, 0x05, 0x9f, 0x58, 0x55, 0x23, 0x00, 0x40, 0x75, 0x7f, 0x40, 0xa8,
    0x16, 0x41, 0xd9, 0x05, 0xcf, 0x23, 0x56, 0x05, 0x40, 0xa9, 0x9d, 0x05,
    0x87, 0x7f, 0x6e, 0x23, 0x17, 0x41, 0xa5, 0x7f, 0x3e, 0x8b, 0x04, 0x41,
    0x52, 0x43, 0x00, 0xa8, 0x98, 0x05, 0xf2, 0x7f, 0x86, 0x22, 0xcf, 0x05,
    0xc0, 0xa9, 0x9f, 0x05, 0xbe, 0x23, 0x04, 0x05, 0x92, 0x7f, 0x00, 0xa9,
    0xdc, 0x05, 0x51, 0x43, 0xb6, 0x7f, 0x27, 0x23, 0xa7, 0x54, 0xe1, 0x7f,
    0x02, 0x18, 0x7d, 0x83, 0x40, 0x43, 0xeb, 0xba, 0x75, 0xbd, 0xaa, 0x0a,
    0x0b, 0x2e, 0x71, 0x00, 0x77, 0x5c, 0x2e, 0x18, 0xf5, 0xbe, 0x6b, 0xbb,
    0x75, 0x0b, 0xaa, 0x00, 0xc4, 0x7f, 0x25, 0x2e, 0x71, 0x00, 0xb2, 0x6f,
    0xa5, 0x6f, 0xaa, 0x00, 0x54, 0x01, 0x84, 0x6f, 0x72, 0x6f, 0x94, 0x05,
    0x80, 0xa9, 0xde, 0x05, 0xb7, 0x23, 0x99, 0x5e, 0x77, 0x0e, 0x41, 0x40,
    0x97, 0x5c, 0xb1, 0x01, 0xd5, 0x7f, 0x00, 0x2e, 0x85, 0x41, 0x0e, 0x2f,
    0x00, 0xa0, 0x0c, 0x2f, 0x14, 0x0f, 0x04, 0x2f, 0xe0, 0x6f, 0x00, 0xac,
    0x10, 0x30, 0x08, 0x2c, 0x18, 0x22, 0xf0, 0x6f, 0x00, 0xac, 0x30, 0x30,
    0x24, 0x30, 0x02, 0x2c, 0x20, 0x22, 0x40, 0x30, 0x0d, 0x2e, 0x71, 0x00,
    0x80, 0xa1, 0x1e, 0x23, 0x79, 0x5e, 0x37, 0x0f, 0xbc, 0x23, 0x00, 0x90,
    0x14, 0x30, 0x10, 0x30, 0x18, 0x2f, 0x9d, 0x50, 0x30, 0x00, 0x9b, 0x56,
    0x43, 0x0e, 0x02, 0x2f, 0x10, 0x30, 0x0a, 0x2c, 0x03, 0x30, 0x99, 0x50,
    0x10, 0x0e, 0x13, 0x30, 0x00, 0x2f, 0x03, 0x30, 0x90, 0x0f, 0x10, 0x30,
    0x00, 0x2f, 0x00, 0x30, 0x00, 0x90, 0x10, 0x30, 0x00, 0x2f, 0x00, 0x30,
    0xc0, 0x90, 0x13, 0x30, 0x00, 0x2f, 0x03, 0x30, 0x40, 0xb2, 0x87, 0x5c,
    0x22, 0x2f, 0x41, 0x90, 0x4a, 0x2f, 0xa5, 0x50, 0x00, 0x2e, 0x01, 0x40,
    0x41, 0x82, 0x01, 0x42, 0x02, 0x80, 0x4a, 0xa8, 0x01, 0x40, 0x06, 0x2f,
    0xd0, 0x6f, 0x85, 0x0e, 0x3e, 0x2f, 0x41, 0x80, 0x21, 0x2e, 0x78, 0x00,
    0x3b, 0x2d, 0x95, 0x50, 0xfb, 0x7f, 0x4a, 0xa8, 0x06, 0x2f, 0x98, 0x2e,
    0x73, 0xb6, 0xc0, 0x90, 0xfb, 0x6f, 0x32, 0x2f, 0x00, 0x2e, 0x30, 0x2d,
    0x98, 0x2e, 0x73, 0xb6, 0x29, 0x2e, 0x7a, 0x00, 0x2b, 0x2c, 0xfb, 0x6f,
    0xa1, 0x52, 0xd2, 0x6f, 0x95, 0x0e, 0x41, 0x40, 0x05, 0x2f, 0x00, 0x90,
    0x17, 0x2f, 0x05, 0x2e, 0x7a, 0x00, 0x80, 0x90, 0x13, 0x2f, 0x7f, 0x82,
    0x40, 0xac, 0x23, 0x2e, 0x77, 0x00, 0x01, 0x30, 0x18, 0x2f, 0xa1, 0x54,
    0x82, 0x84, 0x23, 0x2e, 0x77, 0x00, 0x82, 0x40, 0x80, 0xb2, 0x11, 0x2f,
    0x00, 0x90, 0x23, 0x2e, 0x79, 0x00, 0x0d, 0x2f, 0x29, 0x2e, 0x72, 0x00,
    0x0b, 0x2d, 0x41, 0x80, 0x21, 0x2e, 0x77, 0x00, 0x0f, 0xa4, 0x05, 0x2f,
    0xa3, 0x50, 0x3e, 0x80, 0xf1, 0x30, 0x29, 0x2e, 0x79, 0x00, 0x01, 0x42,
    0x06, 0x30, 0x34, 0x08, 0x00, 0xb2, 0x02, 0x2f, 0x80, 0x30, 0x21, 0x2e,
    0x5e, 0xf0, 0x70, 0x5f, 0xb8, 0x2e, 0x04, 0x84, 0x01, 0x30, 0x81, 0x42,
    0x82, 0x84, 0x01, 0x42, 0xa1, 0x42, 0x81, 0x42, 0x82, 0x84, 0x00, 0x2e,
    0x91, 0x42, 0x81, 0x42, 0xb8, 0x2e, 0x30, 0x50, 0xf3, 0x7f, 0xc0, 0xac,
    0xe4, 0x7f, 0xd5, 0x7f, 0x03, 0x2f, 0x00, 0x30, 0x82, 0x04, 0xf3, 0x6f,
    0xc3, 0x06, 0x40, 0xad, 0x05, 0x2f, 0xe0, 0x6f, 0x05, 0x30, 0x28, 0x04,
    0xd1, 0x6f, 0x69, 0x07, 0xe0, 0x7f, 0x40, 0xa1, 0x01, 0x30, 0x20, 0x2f,
    0x13, 0x25, 0x02, 0x25, 0x04, 0x32, 0x06, 0x30, 0x02, 0x30, 0x03, 0x30,
    0xaf, 0xbb, 0xb1, 0xbd, 0xdf, 0x0a, 0x9f, 0xbb, 0x21, 0xbd, 0x97, 0x0a,
    0x8f, 0xbb, 0x91, 0xbc, 0x01, 0xbc, 0x4f, 0x0a, 0x6b, 0x0e, 0x04, 0x2f,
    0x6b, 0x1a, 0x07, 0x2f, 0xe7, 0x6f, 0x7a, 0x0f, 0x04, 0x2f, 0xe7, 0x6f,
    0x97, 0x04, 0x17, 0x30, 0x07, 0x0a, 0xdd, 0x06, 0x81, 0x8d, 0x34, 0x0e,
    0xe6, 0x2f, 0x00, 0x2e, 0x0d, 0x2d, 0x6b, 0x0e, 0x00, 0x30, 0x05, 0x2f,
    0x6b, 0x1a, 0x07, 0x2f, 0xe0, 0x6f, 0x42, 0x0f, 0x00, 0x30, 0x03, 0x2f,
    0xe0, 0x6f, 0x90, 0x04, 0xdd, 0x06, 0x10, 0x30, 0xf5, 0x6f, 0xc3, 0x7f,
    0xb2, 0x7f, 0x40, 0xad, 0x06, 0x2f, 0x03, 0x30, 0xb2, 0x6f, 0x9a, 0x04,
    0xc4, 0x6f, 0xdc, 0x06, 0xb2, 0x7f, 0xc3, 0x7f, 0x00, 0x2e, 0xd2, 0x6f,
    0xaa, 0x0c, 0x80, 0xac, 0x02, 0x30, 0x01, 0x2f, 0x10, 0x04, 0x51, 0x06,
    0xd0, 0x5f, 0xb8, 0x2e, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00,
    0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00, 0x80, 0x2e, 0x18, 0x00
};
```

# Appendix C — old firmware (working) context
## C.1 `src/main.cpp` — BMA start / delta / event

```cpp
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
```
```cpp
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
```
## C.2 `src/apps/app_pedometer.cpp`

```cpp
#include "apps.h"
#include "ui/ui_common.h"
#include "core/Database.h"
#include "core/BleService.h"

//LV_IMG_DECLARE(img_walkie);

class PedometerApp final : public App {
public:
    const char* name() const override { return "Steps"; }
    uint32_t tickPeriodMs() const override { return 1000; }

    void onEnter(lv_obj_t* parent) override {
        ui_make_screen(parent);
        ui_make_statusbar(parent);

        auto total = ui_make_label(parent, &font_mont_60, lv_color_white(), "0");
        lv_obj_align(total, LV_ALIGN_CENTER, 0, -30);
        _steps = total;

        auto goal = ui_make_label(parent, &font_mont_24,
                                  lv_color_hex(0xAAAAAA), "0 / 10000");
        lv_obj_align(goal, LV_ALIGN_CENTER, 0, 40);
        _goal = goal;

        _bar = lv_bar_create(parent);
        lv_obj_set_size(_bar, LV_PCT(80), 10);
        lv_obj_align(_bar, LV_ALIGN_CENTER, 0, 80);
        lv_bar_set_range(_bar, 0, 10000);

        _refresh();
    }

    void onTick() override { _refresh(); }

private:
    lv_obj_t *_steps, *_goal, *_bar;

    void _refresh() {
        uint32_t s = Database::inst().stepsToday();
        lv_label_set_text_fmt(_steps, "%u", s);
        lv_label_set_text_fmt(_goal, "%u / 10000", s);
        lv_bar_set_value(_bar, s > 10000 ? 10000 : s, LV_ANIM_OFF);
    }
};

std::unique_ptr<App> app_pedometer_make() {
    return std::make_unique<PedometerApp>();
}
```
## C.3 LilyGoLib `initSensor()` / `checkSensorStatus()`

```cpp
bool LilyGoWatch2022::initSensor()
{
    log_d("Init BMA423");
    Wire.setClock(1000000UL);
    bool res = sensor.begin(Wire);
    if (!res) {
        log_e("Failed to find BMA423!");
    } else {
        log_i("Initializing BMA423 succeeded");
        sensor.setRemapAxes(SensorBMA423::REMAP_BOTTOM_LAYER_TOP_RIGHT_CORNER);
        sensor.setStepCounterWatermark(1);
        devices_probe |= HW_BMA423_ONLINE;
    }
    Wire.setClock(400000UL);

    sensor.configAccelerometer();

    sensor.configInterrupt();

    sensor.enableFeature(SensorBMA423::FEATURE_STEP_CNTR |
                         SensorBMA423::FEATURE_ANY_MOTION |
                         SensorBMA423::FEATURE_NO_MOTION |
                         SensorBMA423::FEATURE_ACTIVITY |
                         SensorBMA423::FEATURE_TILT |
                         SensorBMA423::FEATURE_WAKEUP,
                         true);


    sensor.enablePedometerIRQ();
    sensor.enableTiltIRQ();
    sensor.enableWakeupIRQ();
    sensor.enableAnyNoMotionIRQ();
    sensor.enableActivityIRQ();

    pinMode(SENSOR_INT, INPUT_PULLDOWN);
    attachInterrupt(SENSOR_INT, []() {
        setGroupBitsFromISR(_event, HW_IRQ_SENSOR);
    }, RISING);

    return res;
}
```
```cpp
void LilyGoWatch2022::checkSensorStatus()
{
    static SensorEventType_t event;
    uint16_t status = sensor.readIrqStatus();
    if (sensor.isPedometer()) {
        uint32_t stepCounter = sensor.getPedometerCounter();
        log_d("Step count interrupt,step Counter:%u\n", stepCounter);
        event = SENSOR_STEPS_UPDATED;
        sendEvent(SENSOR_EVENT, &event);
    }
    if (sensor.isActivity()) {
        log_d("Activity interrupt");
        event = SENSOR_ACTIVITY_DETECTED;
        sendEvent(SENSOR_EVENT, &event);
    }
    if (sensor.isTilt()) {
        log_d("Tilt interrupt");
        event = SENSOR_TILT_DETECTED;
        sendEvent(SENSOR_EVENT, &event);
    }
    if (sensor.isDoubleTap()) {
        log_d("DoubleTap interrupt");
        event = SENSOR_DOUBLE_TAP_DETECTED;
        sendEvent(SENSOR_EVENT, &event);
    }
    if (sensor.isAnyNoMotion()) {
        log_d("Any motion / no motion interrupt");
        event = SENSOR_ANY_MOTION_DETECTED;
        sendEvent(SENSOR_EVENT, &event);
    }
}


bool LilyGoWatch2022::initRTC()
{
    log_d("Init PCF8563 RTC");
    bool res = rtc.begin(Wire);
    if (!res) {
        log_e("Failed to find PCF8563!");
    } else {
        log_i("Initializing PCF8563 succeeded");
        rtc.setClockOutput(SensorPCF8563::CLK_DISABLE);   //Disable clock output ， Conserve Backup Battery Current Consumption
        rtc.hwClockRead();  //Synchronize RTC clock to system clock
        devices_probe |= HW_RTC_ONLINE;
    }
    return res;
}

bool LilyGoWatch2022::initMicrophone()
{
    log_v("Init Microphone");
    bool res = false;
#if  ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5,0,0)
    res = mic.init(MIC_SCK, MIC_DAT);
#else
    // Set up the pins used for audio input
    mic.setPinsPdmRx(MIC_SCK, MIC_DAT);
    // Initialize the I2S bus in standard mode
    res = mic.begin(I2S_MODE_PDM_RX, 16000, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO, I2S_STD_SLOT_LEFT);
#endif
    if (res) {
        log_v("Microphone init succeeded");
    } else {
        log_e("Warning: Failed to init Microphone");
    }
    return res;
}

bool LilyGoWatch2022::initAmplifier()
{
    log_v("Init PCM Amplifier");
    bool res = false;
#if  ESP_IDF_VERSION > ESP_IDF_VERSION_VAL(5,0,0)
    player.setPins(I2S_BCLK, I2S_WCLK, I2S_DOUT);
    // start I2S at the sample rate with 16-bits per sample
    res = player.begin(I2S_MODE_STD, 160000, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
#else
    res = player.init(I2S_BCLK, I2S_WCLK, I2S_DOUT);
#endif
    if (res) {
        log_v("PCM Amplifier init succeeded");
    } else {
        log_e("Warning: Failed to init PCM Amplifier");
    }
    return res;
}

bool LilyGoWatch2022::getTouched()
{
    EventBits_t bits = xEventGroupGetBits(_event);
    if (bits & HW_IRQ_TOUCHPAD) {
        // xEventGroupClearBits(_event, HW_IRQ_TOUCHPAD);  //No clear
        return true;
    }
    return false;
}

uint8_t LilyGoWatch2022::getBrightness()
{
    return LilyGoDispSPI::_brightness;
}
```

# Appendix D — Bosch reference driver excerpts
```c
uint16_t bma4_write_config_file(struct bma4_dev *dev)
{
    uint16_t rslt;
    /* Config loading disable*/
    uint8_t config_load = 0;
    uint16_t index = 0;
    uint8_t config_stream_status = 0;

    /* Disable advanced power save */
    rslt = bma4_set_advance_power_save(BMA4_DISABLE, dev);
    /* Wait for sensor time synchronization. Refer the data-sheet for
    more information*/
    dev->delay(1);

    if (rslt == BMA4_OK) {
        /* Disable config loading*/
        rslt |= bma4_write_regs(BMA4_INIT_CTRL_ADDR, &config_load, 1, dev);
        /* Write the config stream */
        for (index = 0; index < BMA4_CONFIG_STREAM_SIZE; index += dev->read_write_len)
            rslt |= stream_transfer_write((dev->config_file_ptr + index), index, dev);

        /* Enable config loading and FIFO mode */
        config_load = 0x01;
        rslt |= bma4_write_regs(BMA4_INIT_CTRL_ADDR, &config_load, 1, dev);
        /* Wait till ASIC is initialized. Refer the data-sheet for
        more information*/
        dev->delay(150);
        /* Read the status of config stream operation */
        rslt |= bma4_read_regs(BMA4_INTERNAL_STAT, &config_stream_status, 1, dev);

        if (config_stream_status != BMA4_ASIC_INITIALIZED) {
            rslt |= BMA4_E_CONFIG_STREAM_ERROR;
        } else {
            /* Enable advanced power save */
            rslt |= bma4_set_advance_power_save(BMA4_ENABLE, dev);
            rslt |= get_feature_config_start_addr(dev);
        }
    }
    return rslt;
}
```
```c
uint16_t bma4_write_regs(uint8_t addr, uint8_t *data, uint8_t len, struct bma4_dev *dev)
{
    uint8_t i;
    uint8_t loop_count;
    uint8_t overflow;
    uint8_t index;
    uint16_t rslt = BMA4_OK;
    uint8_t adv_pwr_save = 0;

    /* Check the dev structure as NULL*/
    if (dev == NULL) {
        rslt |= BMA4_E_NULL_PTR;
    } else {
        if (addr == BMA4_FEATURE_CONFIG_ADDR) {
            /* Disable APS if enabled before writing the feature config register */
            rslt = bma4_get_advance_power_save(&adv_pwr_save, dev);
            if (adv_pwr_save == BMA4_ENABLE) {
                rslt |= bma4_set_advance_power_save(BMA4_DISABLE, dev);
                /* Wait for sensor time synchronization. Refer the data-sheet for
                more information*/
                dev->delay(1);
            }

            if (((len % 2) == 0) && (len <= dev->feature_len) && (rslt == BMA4_OK)) {
                if (dev->read_write_len < len) {
                    /* Calculate the no of writes to be performed according
                    to the read/write length */
                    loop_count = len / dev->read_write_len;
                    overflow = len % dev->read_write_len;
                    index = 0;
                    rslt = set_feature_config_start_addr(dev);
                    for (i = 0; i < loop_count; i++) {
                        rslt |= write_regs(BMA4_FEATURE_CONFIG_ADDR, data + index,
                                           dev->read_write_len, dev);
                        rslt |= increment_feature_config_addr(dev);
                        index = index + dev->read_write_len;
                    }
                    if (overflow)
                        rslt |= write_regs(BMA4_FEATURE_CONFIG_ADDR, data + index,
                                           overflow, dev);
                    rslt |= set_feature_config_start_addr(dev);
                } else {
                    rslt = write_regs(BMA4_FEATURE_CONFIG_ADDR, data, len, dev);
                }
            } else {
                rslt = BMA4_E_RD_WR_LENGTH_INVALID;
            }

            if (rslt == BMA4_OK) {
                /* Enable APS once write feature config register is done */
                rslt = bma4_get_advance_power_save(&adv_pwr_save, dev);
                if (adv_pwr_save == BMA4_DISABLE) {
                    rslt |= bma4_set_advance_power_save(BMA4_ENABLE, dev);
                    /* Wait for sensor time synchronization. Refer the data-sheet for
                    more information*/
                    dev->delay(1);
                }
            }

        } else {
            rslt = write_regs(addr, data, len, dev);
        }
    }

    return rslt;
}
```
```c
uint16_t bma4_read_regs(uint8_t addr, uint8_t *data, uint8_t len, struct bma4_dev *dev)
{
    uint8_t i;
    uint8_t loop_count;
    uint8_t overflow;
    uint8_t index;
    uint16_t rslt = BMA4_OK;
    uint8_t adv_pwr_save = 0;

    /* Check the dev structure as NULL*/
    if (dev == NULL) {
        rslt |= BMA4_E_NULL_PTR;
    } else {
        if (addr == BMA4_FEATURE_CONFIG_ADDR) {
            /* Disable APS if enabled before reading the feature config register */
            rslt = bma4_get_advance_power_save(&adv_pwr_save, dev);
            if (adv_pwr_save == BMA4_ENABLE) {
                rslt |= bma4_set_advance_power_save(BMA4_DISABLE, dev);
                /* Wait for sensor time synchronization. Refer the data-sheet for
                more information*/
                dev->delay(1);
            }

            if (((len % 2) == 0) && (len <= dev->feature_len) && (rslt == BMA4_OK)) {
                if (dev->read_write_len < len) {
                    /* Calculate the no of writes to be performed according
                    to the read/write length */
                    loop_count = len / dev->read_write_len;
                    overflow = len % dev->read_write_len;
                    index = 0;
                    rslt = set_feature_config_start_addr(dev);
                    for (i = 0; i < loop_count; i++) {
                        rslt |= read_regs(BMA4_FEATURE_CONFIG_ADDR, data + index,
                                          dev->read_write_len, dev);
                        rslt |= increment_feature_config_addr(dev);
                        index = index + dev->read_write_len;
                    }
                    if (overflow)
                        rslt |= read_regs(BMA4_FEATURE_CONFIG_ADDR, data + index,
                                          overflow, dev);
                    rslt |= set_feature_config_start_addr(dev);
                } else {
                    rslt = read_regs(BMA4_FEATURE_CONFIG_ADDR, data, len, dev);
                }
            } else {
                rslt = BMA4_E_RD_WR_LENGTH_INVALID;
            }
            if (rslt == BMA4_OK) {
                /* Enable APS once read feature config register is done */
                rslt = bma4_get_advance_power_save(&adv_pwr_save, dev);
                if (adv_pwr_save == BMA4_DISABLE) {
                    rslt |= bma4_set_advance_power_save(BMA4_ENABLE, dev);
                    /* Wait for sensor time synchronization. Refer the data-sheet for
                    more information*/
                    dev->delay(1);
                }
            }
        } else {
            rslt = read_regs(addr, data, len, dev);
        }
    }

    return rslt;
}
```
```c
static uint16_t set_feature_config_start_addr(struct bma4_dev *dev);

/*!
 *  @brief This API increments the feature config. data address according to the user
 *  provided read/write length in the dev structure.
 *
 *  @param[in] dev  : Structure instance of bma4_dev.
 *
 *  @return Result of API execution status
 *  @retval 0 -> Success
 *  @retval Any non zero value -> Fail
 */
static uint16_t increment_feature_config_addr(const struct bma4_dev *dev);

/*!
 *  @brief This API reads the 8-bit data from the given register
 *  in the sensor.
 */
static uint16_t read_regs(uint8_t addr, uint8_t *data, uint8_t len, const struct bma4_dev *dev);

/*!
 *  @brief This API writes the 8-bit data to the given register
 *  in the sensor.
 */
static uint16_t write_regs(uint8_t addr, uint8_t *data, uint8_t len, const struct bma4_dev *dev);

/*!
 *  @brief This API sets the feature config. data start address in the sensor.
 */
static uint16_t get_feature_config_start_addr(struct bma4_dev *dev);

/*!
 * @brief This API is used to calculate the power of given
 * base value.
 *
 * @param[in] base : value of base
 * @param[in] resolution : resolution of the sensor
 *
 * @return : return the value of base^resolution
 */

static int32_t power(int16_t base, uint8_t resolution);

/*!
 * @brief This API performs roundoff on given value
 *
 * @param[in] value : Value which is need to be rounded off
 *
 * @return : None
 */
static int8_t roundoff(int32_t value);

/*!
 * @brief This API finds the bit position of 3.9mg according to given range
 * and resolution.
 *
 * @param[in] range : range of the accel.
 * @param[in] res : resolution of the accel.
 *
 * @return : bit position of 3.9mg
 */
static int8_t get_bit_pos_3_9mg(uint8_t range, uint8_t res);

/*!
 * @brief This API finds the the null error of the device pointer structure
 *
 * @param[in] dev : Structure instance of bma4_dev.
 *
 * @return Null error
 */
static uint16_t bma4_null_pointer_check(const struct bma4_dev *dev);

/*!
 * @brief This internal API brings up the secondary interface to access
 *          auxiliary sensor
 *
 * @param[in] dev : Structure instance of bma4_dev.
 *
 * @return Result of API execution status
 *
 * @retval 0 if success, else fail
 */
static uint16_t bma4_set_aux_interface_config(struct bma4_dev *dev);

/*!
 * @brief This internal API reads the data from the auxiliary sensor
 * depending on burst length configured
 *
 * @param[in] dev  : Structure instance of bma4_dev.
 * @param[out] aux_data  : Pointer variable to store data read
 * @param[in] aux_reg_addr  : Variable to pass address from where
 *                            data is to be read
 *
 * @return Result of API execution status
 *
 * @retval 0 if success, else fail
 */
static uint16_t bma4_extract_aux_data(uint8_t aux_reg_addr, uint8_t *aux_data, uint16_t len, struct bma4_dev *dev);

/*!
 * @brief This internal API maps the actual burst read length with user length set.
 *
 * @param[in] dev  : Structure instance of bma4_dev.
 * @param[out] len  : Pointer variable to store mapped length
 *
 * @return Result of API execution status
 *
 * @retval 0 if success, else fail
 */
static uint16_t bma4_map_read_len(uint8_t *len, const struct bma4_dev *dev);

/***************************************************************************/
/**\name        Extern Declarations
****************************************************************************/

/***************************************************************************/
/**\name        Globals
****************************************************************************/


/***************************************************************************/
/**\name        Function definitions
****************************************************************************/
/*!
 *  @brief This API is the entry point.
 *  Call this API before using all other APIs.
 *  This API reads the chip-id of the sensor which is the first step to
 *  verify the sensor and also it configures the read mechanism of SPI and
 *  I2C interface.
 */
uint16_t bma4_init(struct bma4_dev *dev)
{
    uint16_t rslt = 0;
    uint8_t data = 0;
    /* Check the bma4 structure as NULL */
    if ((dev == NULL) || (dev->bus_read == NULL) || (dev->bus_write == NULL)) {
        rslt |= BMA4_E_NULL_PTR;
    } else {
        if (dev->interface == BMA4_SPI_INTERFACE)
            dev->dummy_byte = 1;
        else
            dev->dummy_byte = 0;

        rslt |= bma4_read_regs(BMA4_CHIP_ID_ADDR, &data, 1, dev);

        if (rslt == BMA4_OK) {
            /* Assign Chip Id */
            dev->chip_id = data;
        }
    }

    return rslt;
}
```
```c
static uint16_t increment_feature_config_addr(const struct bma4_dev *dev);

/*!
 *  @brief This API reads the 8-bit data from the given register
 *  in the sensor.
 */
static uint16_t read_regs(uint8_t addr, uint8_t *data, uint8_t len, const struct bma4_dev *dev);

/*!
 *  @brief This API writes the 8-bit data to the given register
 *  in the sensor.
 */
static uint16_t write_regs(uint8_t addr, uint8_t *data, uint8_t len, const struct bma4_dev *dev);

/*!
 *  @brief This API sets the feature config. data start address in the sensor.
 */
static uint16_t get_feature_config_start_addr(struct bma4_dev *dev);

/*!
 * @brief This API is used to calculate the power of given
 * base value.
 *
 * @param[in] base : value of base
 * @param[in] resolution : resolution of the sensor
 *
 * @return : return the value of base^resolution
 */

static int32_t power(int16_t base, uint8_t resolution);

/*!
 * @brief This API performs roundoff on given value
 *
 * @param[in] value : Value which is need to be rounded off
 *
 * @return : None
 */
static int8_t roundoff(int32_t value);

/*!
 * @brief This API finds the bit position of 3.9mg according to given range
 * and resolution.
 *
 * @param[in] range : range of the accel.
 * @param[in] res : resolution of the accel.
 *
 * @return : bit position of 3.9mg
 */
static int8_t get_bit_pos_3_9mg(uint8_t range, uint8_t res);

/*!
 * @brief This API finds the the null error of the device pointer structure
 *
 * @param[in] dev : Structure instance of bma4_dev.
 *
 * @return Null error
 */
static uint16_t bma4_null_pointer_check(const struct bma4_dev *dev);

/*!
 * @brief This internal API brings up the secondary interface to access
 *          auxiliary sensor
 *
 * @param[in] dev : Structure instance of bma4_dev.
 *
 * @return Result of API execution status
 *
 * @retval 0 if success, else fail
 */
static uint16_t bma4_set_aux_interface_config(struct bma4_dev *dev);

/*!
 * @brief This internal API reads the data from the auxiliary sensor
 * depending on burst length configured
 *
 * @param[in] dev  : Structure instance of bma4_dev.
 * @param[out] aux_data  : Pointer variable to store data read
 * @param[in] aux_reg_addr  : Variable to pass address from where
 *                            data is to be read
 *
 * @return Result of API execution status
 *
 * @retval 0 if success, else fail
 */
static uint16_t bma4_extract_aux_data(uint8_t aux_reg_addr, uint8_t *aux_data, uint16_t len, struct bma4_dev *dev);

/*!
 * @brief This internal API maps the actual burst read length with user length set.
 *
 * @param[in] dev  : Structure instance of bma4_dev.
 * @param[out] len  : Pointer variable to store mapped length
 *
 * @return Result of API execution status
 *
 * @retval 0 if success, else fail
 */
static uint16_t bma4_map_read_len(uint8_t *len, const struct bma4_dev *dev);

/***************************************************************************/
/**\name        Extern Declarations
****************************************************************************/

/***************************************************************************/
/**\name        Globals
****************************************************************************/


/***************************************************************************/
/**\name        Function definitions
****************************************************************************/
/*!
 *  @brief This API is the entry point.
 *  Call this API before using all other APIs.
 *  This API reads the chip-id of the sensor which is the first step to
 *  verify the sensor and also it configures the read mechanism of SPI and
 *  I2C interface.
 */
uint16_t bma4_init(struct bma4_dev *dev)
{
    uint16_t rslt = 0;
    uint8_t data = 0;
    /* Check the bma4 structure as NULL */
    if ((dev == NULL) || (dev->bus_read == NULL) || (dev->bus_write == NULL)) {
        rslt |= BMA4_E_NULL_PTR;
    } else {
        if (dev->interface == BMA4_SPI_INTERFACE)
            dev->dummy_byte = 1;
        else
            dev->dummy_byte = 0;

        rslt |= bma4_read_regs(BMA4_CHIP_ID_ADDR, &data, 1, dev);

        if (rslt == BMA4_OK) {
            /* Assign Chip Id */
            dev->chip_id = data;
        }
    }

    return rslt;
}
```
```c
uint16_t bma423_step_counter_set_watermark(uint16_t step_counter_wm, struct bma4_dev *dev)
{
	uint8_t feature_config[BMA423_FEATURE_SIZE] = {0};
	uint8_t index = BMA423_STEP_CNTR_OFFSET;
	uint16_t wm_lsb = 0;
	uint16_t wm_msb = 0;
	uint16_t rslt = BMA4_OK;
	uint16_t data = 0;

	if (dev != NULL) {
		if (dev->chip_id == BMA423_CHIP_ID) {
			rslt = bma4_read_regs(BMA4_FEATURE_CONFIG_ADDR, feature_config,
					BMA423_FEATURE_SIZE, dev);
			if (rslt == BMA4_OK) {
				wm_lsb = feature_config[index];
				wm_msb = feature_config[index + 1] << 8;
				data = wm_lsb | wm_msb;
				/* Sets only watermark bits in the complete
				16 bits of data */
				data = BMA4_SET_BITS_POS_0(data, BMA423_STEP_CNTR_WM, step_counter_wm);
				/* Splits 16 bits of data to individual
				8 bits data */
				feature_config[index] = BMA4_GET_LSB(data);
				feature_config[index + 1] = BMA4_GET_MSB(data);
				/* Writes stepcounter watermark settings
				in the sensor */
				rslt |= bma4_write_regs(BMA4_FEATURE_CONFIG_ADDR, feature_config,
							BMA423_FEATURE_SIZE, dev);
			}
		} else {
			rslt = BMA4_E_INVALID_SENSOR;
		}
	} else {
		rslt = BMA4_E_NULL_PTR;
	}

	return rslt;
}
```
```c
uint16_t bma423_feature_enable(uint8_t feature, uint8_t enable, struct bma4_dev *dev)
{
	uint8_t feature_config[BMA423_FEATURE_SIZE] = {0};
	uint16_t rslt = BMA4_OK;
	uint8_t len;

	if (dev != NULL) {
		if (dev->chip_id == BMA423_CHIP_ID) {
			/* Update the length for read and write */
			update_len(&len, feature, enable);
			rslt = bma4_read_regs(BMA4_FEATURE_CONFIG_ADDR, feature_config, len, dev);
			if (rslt == BMA4_OK) {
				if (enable == TRUE) {
					/* Enables the feature */
					rslt |= feature_enable(feature, len, feature_config, dev);
				} else {
					/* Disables the feature */
					rslt |= feature_disable(feature, len, feature_config, dev);
				}
			}
		} else {
			rslt = BMA4_E_INVALID_SENSOR;
		}
	} else {
		rslt = BMA4_E_NULL_PTR;
	}

	return rslt;
}
```
```c
uint16_t bma423_step_counter_output(uint32_t *step_count, struct bma4_dev *dev)
{
	uint8_t data[BMA423_STEP_CNTR_DATA_SIZE] = {0};
	uint16_t rslt = BMA4_OK;
	uint32_t step_count_0 = 0;
	uint32_t step_count_1 = 0;
	uint32_t step_count_2 = 0;
	uint32_t step_count_3 = 0;

	if (dev != NULL) {
		if (dev->chip_id == BMA423_CHIP_ID) {
			/* Reads the step counter output data from the
			gpio register */
			rslt = bma4_read_regs(BMA4_STEP_CNT_OUT_0_ADDR, data,
					BMA423_STEP_CNTR_DATA_SIZE, dev);

			if (rslt == BMA4_OK) {
				step_count_0 = (uint32_t)data[0];
				step_count_1 = (uint32_t)data[1] << 8;
				step_count_2 = (uint32_t)data[2] << 16;
				step_count_3 = (uint32_t)data[3] << 24;
				*step_count = step_count_0 | step_count_1 | step_count_2 | step_count_3;
			}
		} else {
			rslt = BMA4_E_INVALID_SENSOR;
		}
	} else {
		rslt = BMA4_E_NULL_PTR;
	}

	return rslt;
}
```

# Appendix E — representative logs

```text
steps: internal_stat=0x01 (ASIC_INITIALIZED)
steps: init cfg=1 all=1 acc=1 ped=1 raw=0 fc=01/B8 rev=01
steps: regs pwr=04 acc=A9/01 int=00/00
steps: dump fc_ok=1 fc36=01 fc37=B8 remap=80/26
steps: dump imap=02/00/00 io=0x0A init=0x95 pconf=0x02 pctrl=0x04
steps: dump p04..p0f=80 FE C8 00 80 FA 80 23
steps: today 0 raw 0   (repeated after 60+ steps))
```

# Appendix F — environment

```ini
[platformio]
default_envs = twatchs3       

; ! ===============================Emulator=======================================
; default_envs =  emulator_twatchs3
; src_dir = ${platformio.libdeps_dir}/${platformio.default_envs}/LilyGoLib/examples/factory
; ! ===============================Emulator=======================================

boards_dir = ./boards
build_cache_dir = .pio/build_cache

[env_arduino]
framework = arduino
build_src_filter = +<*> -<gfx/> -<fast/>
platform = https://github.com/pioarduino/platform-espressif32.git
upload_speed =  921600
monitor_speed = 115200
board_build.filesystem = fatfs
board_build.partitions =${platformio.libdeps_dir}/${platformio.default_envs}/LilyGoLib/examples/factory/partitions.csv
extra_scripts =
    pre:scripts/build_version.py
    post:scripts/post_upload_time_sync.py
    post:scripts/env_compiledb.py
build_flags =
    -D CORE_DEBUG_LEVEL=0

    ; -U ARDUINO_USB_CDC_ON_BOOT        ; Disable Serial output
    -D RADIOLIB_EXCLUDE_RF69
    -D RADIOLIB_EXCLUDE_SX1231
    ; -D RADIOLIB_EXCLUDE_CC1101
    ; -D RADIOLIB_EXCLUDE_SI443X
    ; -D RADIOLIB_EXCLUDE_SX128X
    ; -D RADIOLIB_EXCLUDE_NRF24
    -D RADIOLIB_EXCLUDE_RFM2X
    -D RADIOLIB_EXCLUDE_SX127X
    ; -D RADIOLIB_EXCLUDE_STM32WLX
    -D RADIOLIB_EXCLUDE_AFSK
    -D RADIOLIB_EXCLUDE_AX25
    -D RADIOLIB_EXCLUDE_HELLSCHREIBER
    -D RADIOLIB_EXCLUDE_MORSE
    -D RADIOLIB_EXCLUDE_RTTY
    -D RADIOLIB_EXCLUDE_SSTV
    -D RADIOLIB_EXCLUDE_DIRECT_RECEIVE
    -D RADIOLIB_EXCLUDE_APRS
    -D RADIOLIB_EXCLUDE_BELL
    -D CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE=6144
    -Wnarrowing

    -D ARDUINO_LILYGO_LORA_SX1262   ; Used SX1262 LoRa
    ; -D ARDUINO_LILYGO_LORA_CC1101 ; Used CC1101 LoRa
    ; -D ARDUINO_LILYGO_LORA_SX1280 ; Used SX1280 LoRa
    ; -D ARDUINO_LILYGO_LORA_LR1121 ; Used LR1121 LoRa
    ; -D ARDUINO_LILYGO_LORA_SI4432 ; Used SI4432 LoRa

monitor_filters =
	default
	esp32_exception_decoder

lib_deps = 
    xinyuan-lilygo/LilyGoLib @ ^0.2.0
    lvgl/lvgl @ ^9.4.0
    jgromes/RadioLib @ ^7.4.0
    lewisxhe/XPowersLib@^0.3.1
    lewisxhe/SensorLib @ ^0.3.3
    mikalhart/TinyGPSPlus @ ^1.0.3
    https://github.com/lewisxhe/ESP32-BLE-Keyboard-fork.git
    https://github.com/lewisxhe/ESP32-BLE-Mouse-fork.git
    earlephilhower/ESP8266Audio @ 2.0.0
    h2zero/NimBLE-Arduino @ ^2.2.3
    bblanchon/ArduinoJson@^7.0.0
    lewisxhe/SensorLib @ ^0.3.3
    https://github.com/tonhuisman/IRremoteESP8266/archive/refs/heads/feature/C++20-compatibility.zip

[env:twatchs3]
extends = env_arduino
board = lilygo-t-watch-s3
upload_speed = 921600
build_type = debug 
build_flags =
    ${env_arduino.build_flags}
    -std=gnu++23
    -D ARDUINO_T_WATCH_S3
    ; -DLV_COLOR_16_SWAP=1
    ; -DLV_COLOR_DEPTH=16
    -I variants/lilygo_twatch_s3
    -Wno-cpp
    -Wno-deprecated-declarations
lib_deps = 
    ${env_arduino.lib_deps}
    https://github.com/tonhuisman/IRremoteESP8266/archive/refs/heads/feature/C++20-compatibility.zip




; ! ===============================Emulator=======================================
[env_emulator]
platform = native@^1.1.3
extra_scripts = 
  pre:support/sdl2_paths.py ; Tries to find SDL2 include and lib paths on your system - specifically for MacOS w/ Homebrew
  post:support/sdl2_build_extra.py
build_flags =
  ; Don't use lv_conf.h. Tweak params via platfom.ini.
  -D LV_CONF_SKIP
  -D LV_CONF_INCLUDE_SIMPLE
  ; Enable LVGL demo, remove when working on your own project
  -D LV_USE_DEMO_WIDGETS=1
  -D ARDUINO_LILYGO_LORA_SX1262
  ; Add more defines below to overide lvgl:/src/lv_conf_simple.h
  -D LV_USE_PRIVATE_API
  -D SDL_ZOOM=1
  -D LV_SDL_INCLUDE_PATH="\"SDL2/SDL.h\""
  ; LVGL memory options, setup for the demo to run properly
  -D LV_MEM_CUSTOM=1
  -D LV_MEM_SIZE="(600U * 480U * 2)"
  -D LV_USE_FLOAT=1
  -D LV_FONT_MONTSERRAT_48=1
  -D LV_FONT_MONTSERRAT_20=1
  -D LV_FONT_MONTSERRAT_24=1
  -D LV_FONT_MONTSERRAT_22=1
  -D LV_FONT_MONTSERRAT_21=1
  -D LV_FONT_MONTSERRAT_28=1
  -D LV_FONT_MONTSERRAT_32=1
  -D LV_FONT_MONTSERRAT_18=1
  -D LV_FONT_MONTSERRAT_16=1
  -D LV_FONT_MONTSERRAT_14=1
  -D LV_FONT_MONTSERRAT_12=1
  ; -D LV_LOG_LEVEL=LV_LOG_LEVEL_INFO
  -D LV_LOG_PRINTF=1
  ; Add recursive dirs for hal headers search
  !python -c "import os; print(' '.join(['-I {}'.format(i[0].replace('\x5C','/')) for i in os.walk('hal/sdl2')]))"
  -lSDL2
  ; SDL drivers options
  -D LV_LVGL_H_INCLUDE_SIMPLE
  -D LV_DRV_NO_CONF
  -D LV_USE_SDL

lib_deps =
  ; Use direct URL, because package registry is unstable
  lvgl@9.5.0
  xinyuan-lilygo/LilyGoLib @ ^0.2.0
lib_archive = false

; ============================================================================
;  Новый UI (ветка hw-refactor): свои драйверы дисплея/тача и свой движок.
;  LVGL, LilyGoLib и SensorLib в этой сборке не участвуют.
; ============================================================================
[env:fast]
extends = env_arduino
board = lilygo-t-watch-s3
upload_speed = 921600
build_type = debug
board_build.partitions = partitions.csv
build_src_filter = -<*> +<gfx/> +<fast/>
build_flags =
    ${env_arduino.build_flags}
    -std=gnu++23
    -D ARDUINO_T_WATCH_S3
    -DJET_FAST_UI=1
    -I variants/lilygo_twatch_s3
    -Wno-cpp
    -Wno-deprecated-declarations
    -O3
lib_deps =
    h2zero/NimBLE-Arduino @ ^2.2.3
    bblanchon/ArduinoJson@^7.0.0
    lewisxhe/SensorLib @ ^0.3.3
    https://github.com/tonhuisman/IRremoteESP8266/archive/refs/heads/feature/C++20-compatibility.zip
```

## F.1 SensorLib location/version

```text
PlatformIO lib_deps: lewisxhe/SensorLib @ ^0.3.3
Path: .pio/libdeps/fast/SensorLib
```

## F.2 BMA4/BMA423 reference source URLs

```text
https://github.com/arendst/Tasmota/tree/master/lib/lib_deprecated/TTGO_TWatch_Library/src/bma4.c
https://github.com/arendst/Tasmota/tree/master/lib/lib_deprecated/TTGO_TWatch_Library/src/bma423.c
https://github.com/lewisxhe/SensorLib
```

# Appendix G — exact current init excerpt

```cpp
bool steps_begin() {
  i2c_master_bus_handle_t bus = (i2c_master_bus_handle_t)jet_i2c_bus();
  if (!bus) return false;
  uint8_t addr = 0x19;
  if (i2c_master_probe(bus, addr, 50) != ESP_OK) {
    addr = 0x18;
    if (i2c_master_probe(bus, addr, 50) != ESP_OK) {
      JET_LOG("steps: BMA423 not found\n");
      return false;
    }
  }
  i2c_device_config_t dc = {};
  dc.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  dc.device_address = addr;
  dc.scl_speed_hz = 1000000;
  if (i2c_master_bus_add_device(bus, &dc, &s_dev) != ESP_OK) return false;
  // Принудительная «холодная» перезагрузка конфига: софт-ресет сбрасывает
  // INTERNAL_STAT, а 200 мс хватает на чтение NVM (иначе записи отбрасываются).
  uint8_t rst = 0xB6;
  bma_io(addr, 0x7E, &rst, 1, true, true);
  delay(200);
  if (!s_bma.begin(bma_io, bma_hal)) {
    JET_LOG("steps: BMA423 init failed\n");
    return false;
  }
  uint8_t istat = 0;
  bma_io(addr, 0x2A, &istat, 1, true, false);
  JET_LOG("steps: internal_stat=0x%02X (%s)\n", istat,
          istat == 0x01 ? "ASIC_INITIALIZED" : "NOT initialized");
  // Максимально повторяем последовательность старой прошивки (LilyGoLib),
  // но перед каждым доступом к feature-config ставим окно 0x5B/0x5C в 0.
  s_bma.setRemapAxes(SensorBMA423::REMAP_BOTTOM_LAYER_TOP_RIGHT_CORNER);
  bma_feat_select0(addr);
  s_bma.setStepCounterWatermark(1);
  const bool cfg = s_bma.configAccelerometer();
  s_bma.configInterrupt();
  bma_feat_select0(addr);
  const bool allfeat = s_bma.enableFeature(
      SensorBMA423::FEATURE_STEP_CNTR | SensorBMA423::FEATURE_ACTIVITY |
      SensorBMA423::FEATURE_TILT | SensorBMA423::FEATURE_WAKEUP |
      SensorBMA423::FEATURE_ANY_MOTION, true);
  bma_feat_select0(addr);
  s_bma.enablePedometerIRQ();
  const bool acc = s_bma.enableAccelerometer();
  bma_feat_select0(addr);
  const bool ped_after = s_bma.enablePedometer(true);
  delay(10);
  s_raw_last = s_bma.getPedometerCounter();
  uint8_t fc[64] = {};
  bma_feat_select0(addr);
  bma_io(addr, 0x5E, fc, 64, true, false);
  JET_LOG("steps: init cfg=%d all=%d acc=%d ped=%d raw=%lu fc=%02X/%02X rev=%02X\n",
          cfg, allfeat, acc, ped_after, (unsigned long)s_raw_last, fc[0x36], fc[0x37], fc[0x3A]);
  uint8_t pwr = 0, ac0 = 0, ac1 = 0, ist0 = 0, ist1 = 0;
  bma_io(addr, 0x7D, &pwr, 1, true, false);
  bma_io(addr, 0x40, &ac0, 1, true, false);
  bma_io(addr, 0x41, &ac1, 1, true, false);
  bma_io(addr, 0x1C, &ist0, 1, true, false);
  bma_io(addr, 0x1D, &ist1, 1, true, false);
  JET_LOG("steps: regs pwr=%02X acc=%02X/%02X int=%02X/%02X\n", pwr, ac0, ac1, ist0, ist1);

  s_prefs.begin("steps", false);
  s_day = s_prefs.getInt("day", -1);
  s_today = s_prefs.getUInt("n", 0);
  if (s_prefs.getBytesLength("hist") == sizeof(s_hist)) s_prefs.getBytes("hist", s_hist, sizeof(s_hist));
  else for (auto &d : s_hist) d = {-1, 0};

  const int32_t today_key = day_key_now();
  if (s_day != today_key && today_key >= 0) {
    if (s_day >= 0 && s_today) hist_archive(s_day, s_today);
    s_day = today_key;
    s_today = 0;
    save_state();
  }
  s_ready = true;
  JET_LOG("steps: BMA423 ok, today %lu, day %ld\n", (unsigned long)s_today, (long)s_day);
  return true;
}
```

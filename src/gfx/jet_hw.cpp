// jet_hw.cpp — собственные драйверы платы LilyGo T-Watch S3 Plus (ESP32-S3).
//
// Дисплей ST7789 240x240 по SPI2: регистры панели пишем сами, пиксели гоним DMA
// из внутренней RAM.  Тач FT6X36 на отдельной шине I2C: прерывание по INT, задача
// читает отчёты и складывает их в кольцо с метками времени.
// Питание — AXP2101: включаем только нужные рельсы (ALDO3 — экран и тач,
// ALDO2 — подсветка), читаем батарею.  Никаких LilyGoLib/LVGL/SensorLib.
#include "jet_internal.h"

#include <Arduino.h>
#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <driver/ledc.h>
#include <driver/spi_master.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

// ---------------- пины платы ----------------
#define PIN_DISP_SCK 18
#define PIN_DISP_MOSI 13
#define PIN_DISP_CS 12
#define PIN_DISP_DC 38
#define PIN_DISP_BL 45
#define PIN_TP_SDA 39
#define PIN_TP_SCL 40
#define PIN_TP_INT 16
#define PIN_I2C_SDA 10
#define PIN_I2C_SCL 11
#define PIN_BOOT 0

#define DISP_HZ (80 * 1000 * 1000)

// ============================================================================
//  AXP2101 (питание)
// ============================================================================
static i2c_master_bus_handle_t pmu_bus;
static i2c_master_dev_handle_t pmu_dev;

static bool pmu_r(uint8_t reg, uint8_t *buf, int n) {
  if (!pmu_dev) return false;
  for (int i = 0; i < 4; i++) {
    if (i2c_master_transmit_receive(pmu_dev, &reg, 1, buf, n, 100) == ESP_OK) return true;
    // Кадровая задача с полным перерисовыванием GPS-циферблата может
    // вытеснять loop() дольше таймаута I2C. Повторяем, а не теряем запись
    // управления рельсами.
    delay(2);
  }
  return false;
}
static bool pmu_w(uint8_t reg, uint8_t val) {
  if (!pmu_dev) return false;
  const uint8_t b[2] = {reg, val};
  for (int i = 0; i < 4; i++) {
    if (i2c_master_transmit(pmu_dev, b, 2, 100) == ESP_OK) return true;
    delay(2);
  }
  return false;
}
static bool pmu_set(uint8_t reg, uint8_t bits) {
  uint8_t v = 0;
  if (!pmu_r(reg, &v, 1)) return false;
  return pmu_w(reg, v | bits);
}
static bool pmu_clear(uint8_t reg, uint8_t bits) {
  uint8_t v = 0;
  if (!pmu_r(reg, &v, 1)) return false;
  return pmu_w(reg, v & (uint8_t)~bits);
}

bool jpmu_begin() {
  i2c_master_bus_config_t bc = {};
  bc.i2c_port = I2C_NUM_1;
  bc.sda_io_num = (gpio_num_t)PIN_I2C_SDA;
  bc.scl_io_num = (gpio_num_t)PIN_I2C_SCL;
  bc.clk_source = I2C_CLK_SRC_DEFAULT;
  bc.glitch_ignore_cnt = 7;
  bc.flags.enable_internal_pullup = 1;
  if (i2c_new_master_bus(&bc, &pmu_bus) != ESP_OK) return false;
  if (i2c_master_probe(pmu_bus, 0x34, 50) != ESP_OK) {
    JET_LOG("pmu: AXP2101 not found\n");
    return false;
  }
  i2c_device_config_t dc = {};
  dc.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  dc.device_address = 0x34;
  dc.scl_speed_hz = 400000;
  if (i2c_master_bus_add_device(pmu_bus, &dc, &pmu_dev) != ESP_OK) return false;

  // ALDO2 (подсветка) и ALDO3 (экран + тач) — 3.3 В.
  uint8_t v = 0;
  if (pmu_r(0x93, &v, 1)) pmu_w(0x93, (uint8_t)((v & 0xE0) | 28));
  if (pmu_r(0x94, &v, 1)) pmu_w(0x94, (uint8_t)((v & 0xE0) | 28));
  if (pmu_r(0x90, &v, 1)) pmu_w(0x90, (uint8_t)((v | 0x06) & ~0x08));  // ALDO2|ALDO3, ALDO4 off
  // BLDO2 = питание/EN DRV2605 (вибромотор). Нужен только для вибрации,
  // но включаем на старте: это не влияет на сон экрана.
  if (pmu_r(0x97, &v, 1)) pmu_w(0x97, (uint8_t)((v & 0xE0) | 28));
  if (pmu_r(0x90, &v, 1)) pmu_w(0x90, (uint8_t)(v | 0x20));  // BLDO2 on
  // BLDO1 — GNSS на Plus-ревизии. Ставим 3.3 В, но НЕ включаем: модуль
  // должен получать питание только на время приложения «Скорость».
  if (pmu_r(0x96, &v, 1)) pmu_w(0x96, (uint8_t)((v & 0xE0) | 28));
  pmu_clear(0x90, 0x10);  // BLDO1 off
  // DC3 (GNSS старой ревизии) и DC4 (LS550G) тоже не должны висеть включёнными.
  pmu_clear(0x80, 0x0C);
  // Короткое нажатие боковой кнопки питания (PKEY) — как BOOT-кнопка.
  pmu_set(0x41, 0x08);   // IRQ enable: PKEY short press
  pmu_w(0x49, 0x08);     // очистить старый статус
  // АЦП батареи, поиск батареи, топливомер
  pmu_set(0x30, 0x01);
  pmu_set(0x18, 0x08);
  pmu_set(0x68, 0x01);
  delay(30);
  JET_LOG("pmu: AXP2101 ok (ALDO2/ALDO3 on, GNSS/LoRa rails off)\n");
  return true;
}

bool jpmu_rtc(int &year, int &mon, int &day, int &hour, int &min, int &sec) {
  if (!pmu_bus || i2c_master_probe(pmu_bus, 0x51, 30) != ESP_OK) return false;
  static i2c_master_dev_handle_t rtc;
  if (!rtc) {
    i2c_device_config_t dc = {};
    dc.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dc.device_address = 0x51;
    dc.scl_speed_hz = 400000;
    if (i2c_master_bus_add_device(pmu_bus, &dc, &rtc) != ESP_OK) return false;
  }
  uint8_t b[7] = {};
  const uint8_t reg = 0x02;
  if (i2c_master_transmit_receive(rtc, &reg, 1, b, sizeof(b), 30) != ESP_OK) return false;
  if (b[0] & 0x80) return false;  // VL: время недостоверно
  auto bcd = [](uint8_t v) { return (v & 0x0F) + (v >> 4) * 10; };
  sec = bcd(b[0] & 0x7F), min = bcd(b[1] & 0x7F), hour = bcd(b[2] & 0x3F);
  day = bcd(b[3] & 0x3F), mon = bcd(b[5] & 0x1F), year = 2000 + bcd(b[6]);
  if (mon < 1 || mon > 12 || day < 1 || day > 31) return false;
  return true;
}

bool jet_gps_power(bool on) {
  if (!pmu_dev) return false;
  uint8_t v = 0;
  bool ok = true;
  if (on) {
    // DC3 — ранние ревизии без кнопок BOOT/RST. DC4 — только LS550G (0.85 В).
    // BLDO1 — Plus-ревизия с кнопками на корпусе. Включаем все три: лишние
    // рельсы на конкретной ревизии ни к чему не подключены.
    if (pmu_r(0x84, &v, 1)) ok &= pmu_w(0x84, (uint8_t)((v & 0x80) | 0x69)); else ok = false;
    if (pmu_r(0x85, &v, 1)) ok &= pmu_w(0x85, (uint8_t)((v & 0x80) | 0x23)); else ok = false;
    if (pmu_r(0x96, &v, 1)) ok &= pmu_w(0x96, (uint8_t)((v & 0xE0) | 28)); else ok = false;
    if (pmu_r(0x80, &v, 1)) ok &= pmu_w(0x80, (uint8_t)(v | 0x0C)); else ok = false;
    ok &= pmu_set(0x90, 0x10);                                      // BLDO1
    delay(30);
    JET_LOG("gps: power on (DC3/DC4/BLDO1) %s\n", ok ? "OK" : "FAIL");
  } else {
    const bool a = pmu_clear(0x80, 0x0C);  // DC3 + DC4 off
    const bool b = pmu_clear(0x90, 0x10);  // BLDO1 off
    ok = a && b;
    JET_LOG("gps: power off (DC3/DC4/BLDO1) %s\n", ok ? "OK" : "FAIL");
  }
  return ok;
}

JetBattery jpmu_battery() {
  JetBattery b = {};
  b.percent = -1;
  if (!pmu_dev) return b;
  uint8_t s1 = 0, s2 = 0;
  if (!pmu_r(0x00, &s1, 1)) return b;
  pmu_r(0x01, &s2, 1);
  b.ok = true;
  b.present = (s1 & 0x08) != 0;
  b.usb = (s1 & 0x20) != 0;  // VBUS good, независимо от состояния заряда/батареи
  b.charging = ((s2 >> 5) & 3) == 1;
  if (b.present) {
    uint8_t p = 0, vh = 0, vl = 0;
    if (pmu_r(0xA4, &p, 1)) b.percent = (int8_t)(p > 100 ? 100 : p);
    if (pmu_r(0x34, &vh, 1) && pmu_r(0x35, &vl, 1)) b.mv = (uint16_t)(((vh & 0x1F) << 8) | vl);
  }
  return b;
}

uint16_t jet_charge_current_ma() {
  if (!pmu_dev) return 0;
  uint8_t v = 0;
  if (!pmu_r(0x62, &v, 1)) return 0;
  static const uint16_t table[11] = {0, 0, 0, 0, 100, 125, 150, 175, 200, 300, 400};
  v &= 0x1F;
  return v <= 10 ? table[v] : 0;
}

bool jet_set_charge_current_ma(uint16_t ma) {
  if (!pmu_dev || ma > 400) return false;  // жёсткий предел: никогда не выше 400 мА
  uint8_t code;
  switch (ma) {
    case 100: code = 4; break;
    case 200: code = 8; break;
    case 300: code = 9; break;
    case 400: code = 10; break;
    default: return false;
  }
  uint8_t v = 0;
  if (!pmu_r(0x62, &v, 1)) return false;
  if (!pmu_w(0x62, (uint8_t)((v & 0xE0) | code))) return false;
  return jet_charge_current_ma() == ma;
}

// ============================================================================
//  Дисплей ST7789
// ============================================================================
static spi_device_handle_t disp;
static bool disp_on = true;
static bool power_save_mode;
static uint8_t disp_level = 255;
static SemaphoreHandle_t disp_mux;

void jd_lock() {
  if (disp_mux) xSemaphoreTake(disp_mux, portMAX_DELAY);
}
void jd_unlock() {
  if (disp_mux) xSemaphoreGive(disp_mux);
}

static void dc(int v) {
  gpio_set_level((gpio_num_t)PIN_DISP_DC, v);
}

static void cmd(uint8_t c) {
  spi_transaction_t t = {};
  t.length = 8;
  t.flags = SPI_TRANS_USE_TXDATA;
  t.tx_data[0] = c;
  dc(0);
  spi_device_polling_transmit(disp, &t);
  dc(1);
}

static void cmd_data(uint8_t c, const uint8_t *d, int n) {
  cmd(c);
  if (!n) return;
  spi_transaction_t t = {};
  t.length = n * 8;
  if (n <= 4) {
    t.flags = SPI_TRANS_USE_TXDATA;
    memcpy(t.tx_data, d, n);
  } else {
    t.tx_buffer = d;
  }
  spi_device_polling_transmit(disp, &t);
}

static void cmd1(uint8_t c, uint8_t d) {
  cmd_data(c, &d, 1);
}

static void backlight(uint8_t level) {
  static bool ready;
  if (!ready) {
    ledc_timer_config_t tc = {};
    tc.speed_mode = LEDC_LOW_SPEED_MODE;
    tc.duty_resolution = LEDC_TIMER_8_BIT;
    tc.timer_num = LEDC_TIMER_0;
    tc.freq_hz = 5000;
    tc.clk_cfg = LEDC_AUTO_CLK;
    ledc_timer_config(&tc);
    ledc_channel_config_t cc = {};
    cc.gpio_num = PIN_DISP_BL;
    cc.speed_mode = LEDC_LOW_SPEED_MODE;
    cc.channel = LEDC_CHANNEL_0;
    cc.intr_type = LEDC_INTR_DISABLE;
    cc.timer_sel = LEDC_TIMER_0;
    cc.duty = 0;
    cc.hpoint = 0;
    ledc_channel_config(&cc);
    ready = true;
  }
  ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, level);
  ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

#define DISP_Y_OFFSET 80  // видимая область 240x240 в памяти 240x320 ST7789

void jd_window(int x0, int y, int w, int rows) {
  if (w <= 0 || rows <= 0) return;
  y += DISP_Y_OFFSET;
  const int x1 = x0 + w - 1, y1 = y + rows - 1;
  const uint8_t ca[4] = {(uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1};
  const uint8_t ra[4] = {(uint8_t)(y >> 8), (uint8_t)y, (uint8_t)(y1 >> 8), (uint8_t)y1};
  cmd_data(0x2A, ca, 4);
  cmd_data(0x2B, ra, 4);
  cmd(0x2C);  // RAMWR: дальше пиксели подряд, без новых команд окна
}

void jd_pixels(const void *src, int bytes) {
  if (bytes <= 0) return;
  spi_transaction_t t = {};
  t.length = bytes * 8;
  t.tx_buffer = src;
  spi_device_polling_transmit(disp, &t);
}

void jd_send(int x0, int y, int w, int rows, const uint16_t *src) {
  jd_window(x0, y, w, rows);
  jd_pixels(src, w * rows * 2);
}

void jd_begin(uint8_t brightness) {
  if (!disp_mux) disp_mux = xSemaphoreCreateMutex();
  gpio_set_direction((gpio_num_t)PIN_DISP_DC, GPIO_MODE_OUTPUT);
  gpio_set_direction((gpio_num_t)PIN_DISP_CS, GPIO_MODE_OUTPUT);
  gpio_set_level((gpio_num_t)PIN_DISP_CS, 1);
  dc(1);
  backlight(0);

  spi_bus_config_t bus = {};
  bus.mosi_io_num = PIN_DISP_MOSI;
  bus.miso_io_num = -1;
  bus.sclk_io_num = PIN_DISP_SCK;
  bus.quadwp_io_num = -1;
  bus.quadhd_io_num = -1;
  bus.max_transfer_sz = JET_W * 64 * 2 + 64;  // один DMA-кусок — до 64 строк
  bus.flags = SPICOMMON_BUSFLAG_MASTER;
  if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) {
    JET_LOG("disp: SPI bus init failed\n");
    return;
  }
  spi_device_interface_config_t dev = {};
  dev.mode = 0;
  dev.clock_speed_hz = DISP_HZ;
  dev.spics_io_num = PIN_DISP_CS;
  dev.queue_size = 2;
  dev.flags = SPI_DEVICE_NO_DUMMY;
  if (spi_bus_add_device(SPI2_HOST, &dev, &disp) != ESP_OK) {
    JET_LOG("disp: add device failed\n");
    return;
  }

  // ST7789: сброс и регистры — как в проверенном драйвере LilyGoLib
  cmd(0x01);  // software reset
  delay(120);
  cmd(0x11);  // sleep out
  delay(120);
  const uint8_t b2[] = {0x1F, 0x1F, 0x00, 0x33, 0x33};
  cmd_data(0xB2, b2, sizeof(b2));
  cmd1(0x35, 0x00);  // TE on
  cmd1(0x36, 0xC0);  // MADCTL: MX|MY — так панель стоит в корпусе (как в LilyGoLib)
  cmd1(0x3A, 0x55);  // 16 бит/пиксель
  cmd1(0xB7, 0x00);
  cmd1(0xBB, 0x36);
  cmd1(0xC0, 0x2C);
  cmd1(0xC2, 0x01);
  cmd1(0xC3, 0x13);
  cmd1(0xC4, 0x20);
  cmd1(0xC6, 0x13);
  cmd1(0xD6, 0xA1);
  const uint8_t d0[] = {0xA4, 0xA1};
  cmd_data(0xD0, d0, sizeof(d0));
  const uint8_t e0[] = {0xF0, 0x08, 0x0E, 0x09, 0x08, 0x04, 0x2F, 0x33,
                        0x45, 0x36, 0x13, 0x12, 0x2A, 0x2D};
  cmd_data(0xE0, e0, sizeof(e0));
  const uint8_t e1[] = {0xF0, 0x0E, 0x12, 0x0C, 0x0A, 0x15, 0x2E, 0x32,
                        0x44, 0x39, 0x17, 0x18, 0x2B, 0x2F};
  cmd_data(0xE1, e1, sizeof(e1));
  const uint8_t e4[] = {0x1D, 0x00, 0x00};
  cmd_data(0xE4, e4, sizeof(e4));
  cmd(0x21);  // инверсия (панель IPS)
  cmd(0x29);  // display on
  disp_level = brightness;
  backlight(0);  // включим после первого чёрного кадра
  JET_LOG("disp: ST7789 ok, SPI %d MHz\n", DISP_HZ / 1000000);
}

void jd_brightness(uint8_t level) {
  disp_level = level;
  if (disp_on) backlight(level);
}

uint8_t jd_brightness_get() {
  return disp_level;
}

void jd_power(bool on) {
  if (on == disp_on) return;
  jd_lock();
  disp_on = on;
  if (on) {
    // пробуждение: полная частота, либо 160 МГц в энергосбережении.
    // ALDO2 (подсветка) включаем до ШИМ, иначе на панели будет вспышка.
    pmu_set(0x90, 0x02);  // ALDO2 on
    delay(3);
    cmd(0x11);  // sleep out
    delay(120);
    cmd(0x29);  // display on
    backlight(disp_level);
    setCpuFrequencyMhz(power_save_mode ? 160 : 240);
    JET_LOG("disp: on, cpu %d MHz, ALDO2 on\n", (int)getCpuFrequencyMhz());
  } else {
    backlight(0);
    cmd(0x28);  // display off
    delay(5);
    cmd(0x10);  // sleep in: панель почти не потребляет, GRAM не трогаем
    pmu_clear(0x90, 0x02);  // ALDO2 off: убираем подсветку полностью
    // простой: экран погашен — сбрасываем частоту ядра, чтобы снизить потребление.
    // BLE/touch продолжают работать на 80 МГц, ALDO3 (экран+тач) остаётся.
    setCpuFrequencyMhz(80);
    JET_LOG("disp: off, cpu %d MHz, ALDO2 off, panel sleep\n", (int)getCpuFrequencyMhz());
  }
  jd_unlock();
}

void jet_power_save(bool on) {
  power_save_mode = on;
  if (disp_on) setCpuFrequencyMhz(on ? 160 : 240);
  else setCpuFrequencyMhz(80);
  JET_LOG("power: save=%d, cpu=%d MHz\n", on ? 1 : 0, (int)getCpuFrequencyMhz());
}
bool jet_power_save_get() { return power_save_mode; }

void jet_power_report() {
  uint8_t en90 = 0, en80 = 0;
  pmu_r(0x90, &en90, 1);
  pmu_r(0x80, &en80, 1);
  JET_LOG("power: cpu=%d disp=%d save=%d en90=0x%02X en80=0x%02X "
          "(ALDO2=%d ALDO3=%d ALDO4=%d BLDO1=%d BLDO2=%d DC3=%d DC4=%d)\n",
          (int)getCpuFrequencyMhz(), disp_on ? 1 : 0, power_save_mode ? 1 : 0,
          en90, en80, !!(en90 & 0x02), !!(en90 & 0x04), !!(en90 & 0x08),
          !!(en90 & 0x10), !!(en90 & 0x20), !!(en80 & 0x04), !!(en80 & 0x08));
}

// ============================================================================
//  Тач FT6X36
// ============================================================================
#define TP_HIST 8
static i2c_master_bus_handle_t tp_bus;
static i2c_master_dev_handle_t tp_dev;
static TaskHandle_t tp_task;
static DRAM_ATTR volatile uint32_t tp_irq_us;

static JetTouchSample tp_hist[TP_HIST];
static int tp_n, tp_head;
static portMUX_TYPE tp_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool tp_down;

int jt_samples(JetTouchSample *out, int max) {
  portENTER_CRITICAL(&tp_mux);
  const int n = tp_n < max ? tp_n : max;
  for (int i = 0; i < n; i++) out[i] = tp_hist[(tp_head - i + TP_HIST) % TP_HIST];
  portEXIT_CRITICAL(&tp_mux);
  return n;
}

static void tp_clear() {
  portENTER_CRITICAL(&tp_mux);
  tp_n = 0;
  portEXIT_CRITICAL(&tp_mux);
}

static uint8_t tp_reg(uint8_t reg) {
  uint8_t v = 0;
  if (tp_dev) i2c_master_transmit_receive(tp_dev, &reg, 1, &v, 1, 30);
  return v;
}

static void tp_write(uint8_t reg, uint8_t v) {
  const uint8_t b[2] = {reg, v};
  if (tp_dev) i2c_master_transmit(tp_dev, b, 2, 30);
}

static void IRAM_ATTR tp_isr(void *) {
  tp_irq_us = (uint32_t)esp_timer_get_time();
  BaseType_t woken = pdFALSE;
  if (tp_task) vTaskNotifyGiveFromISR(tp_task, &woken);
  if (woken) portYIELD_FROM_ISR();
}

static void tp_task_body(void *) {
  for (;;) {
    if (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(60))) {
      if (tp_down) {
        tp_down = false;
        tp_clear();
      }
      continue;
    }
    const uint32_t t = tp_irq_us;
    uint8_t b[16] = {};
    bool ok = false;
    if (tp_dev) ok = i2c_master_transmit_receive(tp_dev, (const uint8_t[]){0x00}, 1, b, sizeof(b), 30) == ESP_OK;
    if (!ok) continue;
    const int n = b[2] & 0x0F;
    if (!n || n == 0x0F) {
      if (tp_down) {
        tp_down = false;
        tp_clear();
      }
      continue;
    }
    int x = ((b[3] & 0x0F) << 8) | b[4];
    int y = ((b[5] & 0x0F) << 8) | b[6];
    if (x > JET_W - 1) x = JET_W - 1;
    if (y > JET_H - 1) y = JET_H - 1;
    const JetTouchSample s = {(int16_t)x, (int16_t)y, t};
    portENTER_CRITICAL(&tp_mux);
    tp_head = (tp_head + 1) % TP_HIST;
    tp_hist[tp_head] = s;
    if (tp_n < TP_HIST) tp_n++;
    portEXIT_CRITICAL(&tp_mux);
    tp_down = true;
  }
}

bool jt_begin() {
  i2c_master_bus_config_t bc = {};
  bc.i2c_port = I2C_NUM_0;
  bc.sda_io_num = (gpio_num_t)PIN_TP_SDA;
  bc.scl_io_num = (gpio_num_t)PIN_TP_SCL;
  bc.clk_source = I2C_CLK_SRC_DEFAULT;
  bc.glitch_ignore_cnt = 7;
  bc.flags.enable_internal_pullup = 1;
  if (i2c_new_master_bus(&bc, &tp_bus) != ESP_OK) return false;
  if (i2c_master_probe(tp_bus, 0x38, 60) != ESP_OK) {
    JET_LOG("touch: FT6X36 not found\n");
    return false;
  }
  i2c_device_config_t dc = {};
  dc.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  dc.device_address = 0x38;
  dc.scl_speed_hz = 400000;
  if (i2c_master_bus_add_device(tp_bus, &dc, &tp_dev) != ESP_OK) return false;

  tp_write(0x80, 60);   // порог касания
  tp_write(0xA4, 0x01); // INT по отчёту
  JET_LOG("touch: FT6X36 ok (id 0x%02X, vendor 0x%02X)\n", tp_reg(0xA3), tp_reg(0xA8));

  xTaskCreatePinnedToCore(tp_task_body, "jet_touch", 3072, nullptr, 12, &tp_task, 0);
  gpio_config_t io = {};
  io.pin_bit_mask = 1ull << PIN_TP_INT;
  io.mode = GPIO_MODE_INPUT;
  io.pull_up_en = GPIO_PULLUP_ENABLE;
  io.intr_type = GPIO_INTR_NEGEDGE;
  gpio_config(&io);
  gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
  gpio_isr_handler_add((gpio_num_t)PIN_TP_INT, tp_isr, nullptr);
  return true;
}

// ============================================================================
//  BOOT
// ============================================================================
bool jet_boot_pressed() {
  static bool last = true;
  static uint32_t t_last;
  const bool now = gpio_get_level((gpio_num_t)PIN_BOOT) != 0;
  const uint32_t t = millis();
  bool hit = false;
  if (!now && last && t - t_last > 40) {
    hit = true;
    t_last = t;
  }
  last = now;
  return hit;
}

bool jet_power_pressed() {
  static uint32_t last_poll;
  const uint32_t now = millis();
  if (now - last_poll < 30) return false;
  last_poll = now;
  uint8_t v = 0;
  if (!pmu_r(0x49, &v, 1)) return false;
  if (v & 0x08) {
    pmu_w(0x49, 0x08);
    return true;
  }
  return false;
}

bool jet_boot_down() {
  return gpio_get_level((gpio_num_t)PIN_BOOT) == 0;
}

int jet_touch_samples(JetTouchSample *out, int max) {
  return jt_samples(out, max);
}

void *jet_i2c_bus() {
  return pmu_bus;
}

bool jet_rtc_now(int &year, int &mon, int &day, int &hour, int &min, int &sec) {
  return jpmu_rtc(year, mon, day, hour, min, sec);
}

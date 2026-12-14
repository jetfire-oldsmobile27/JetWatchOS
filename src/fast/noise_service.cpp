// noise_service.cpp — PDM-микрофон T-Watch S3 (GPIO44/47) -> noise::Meter.
#include "noise_service.h"
#include <Arduino.h>
#include "gfx/jet.h"
#include <driver/i2s_pdm.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <freertos/idf_additions.h>

static i2s_chan_handle_t s_rx;
static TaskHandle_t s_task;
static SemaphoreHandle_t s_mux;
static volatile bool s_run;
static noise::Meter s_meter;
static noise::Out s_out;
static bool s_has;

static void noise_task(void *) {
  int16_t buf[512];
  while (s_run) {
    size_t bytes = 0;
    const esp_err_t e = i2s_channel_read(s_rx, buf, sizeof(buf), &bytes, pdMS_TO_TICKS(500));
    if (e != ESP_OK || bytes < 2) continue;
    const size_t frames = bytes / sizeof(int16_t);
    s_meter.process_mono(buf, frames);
    xSemaphoreTake(s_mux, portMAX_DELAY);
    s_out = s_meter.out();
    s_has = true;
    xSemaphoreGive(s_mux);
  }
  vTaskDelete(nullptr);
}

bool noise_start() {
  if (s_rx) return true;
  if (!s_mux) s_mux = xSemaphoreCreateMutex();
  if (!s_mux) return false;

  i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  cc.dma_desc_num = 4;
  cc.dma_frame_num = 256;
  if (i2s_new_channel(&cc, nullptr, &s_rx) != ESP_OK) { s_rx = nullptr; return false; }

  i2s_pdm_rx_config_t pc = {
      .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(16000),
      .slot_cfg = I2S_PDM_RX_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
      .gpio_cfg = {.clk = GPIO_NUM_44, .din = GPIO_NUM_47,
                   .invert_flags = {.clk_inv = false}},
  };
  if (i2s_channel_init_pdm_rx_mode(s_rx, &pc) != ESP_OK) {
    i2s_del_channel(s_rx); s_rx = nullptr; return false;
  }
  s_meter.reset();
  s_has = false;
  s_run = true;
  if (i2s_channel_enable(s_rx) != ESP_OK) { noise_stop(); return false; }
  BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(noise_task, "noise_mic", 4096, nullptr, 3, &s_task, 0,
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (ok != pdPASS) {
    ok = xTaskCreatePinnedToCore(noise_task, "noise_mic", 4096, nullptr, 3, &s_task, 0);
  }
  if (ok != pdPASS) {
    noise_stop(); return false;
  }
  JET_LOG("noise: PDM mic started\n");
  return true;
}

void noise_stop() {
  s_run = false;
  if (s_task) { vTaskDelay(pdMS_TO_TICKS(30)); s_task = nullptr; }
  if (s_rx) {
    i2s_channel_disable(s_rx);
    i2s_del_channel(s_rx);
    s_rx = nullptr;
  }
  JET_LOG("noise: PDM mic stopped\n");
}

bool noise_read(noise::Out &out) {
  if (!s_mux || !s_has) return false;
  xSemaphoreTake(s_mux, portMAX_DELAY);
  out = s_out;
  xSemaphoreGive(s_mux);
  return true;
}

void noise_reset() {
  s_meter.reset();
  s_has = false;
}

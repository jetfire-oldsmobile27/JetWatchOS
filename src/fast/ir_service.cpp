// ir_service.cpp — IRremoteESP8266 в фоновой задаче.
#include "ir_service.h"

#include <Arduino.h>
#include <IRac.h>
#include <IRremoteESP8266.h>
#include <IRsend.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>

#include "gfx/jet.h"

#define IR_PIN 2  // T-Watch S3 IR LED

struct IrCmd {
  uint8_t kind;  // 0 — TV, 1 — AC
  uint8_t proto;
  bool power;
  int8_t temp;
  uint8_t mode, fan;
  uint16_t bits;
  uint64_t code;
};

static QueueHandle_t s_q;

static void ir_task(void *) {
  IRsend tx(IR_PIN);
  IRac ac(IR_PIN, false, true);
  tx.begin();
  JET_LOG("ir: task ready, pin %d\n", IR_PIN);
  static const stdAc::opmode_t modes[5] = {stdAc::opmode_t::kCool, stdAc::opmode_t::kHeat, stdAc::opmode_t::kDry, stdAc::opmode_t::kFan, stdAc::opmode_t::kAuto};
  static const stdAc::fanspeed_t fans[4] = {stdAc::fanspeed_t::kLow, stdAc::fanspeed_t::kMedium, stdAc::fanspeed_t::kHigh, stdAc::fanspeed_t::kAuto};
  for (;;) {
    IrCmd c;
    if (xQueueReceive(s_q, &c, portMAX_DELAY) != pdTRUE) continue;
    // Отправляем после короткой паузы: палец уже оторван от экрана и не
    // перекрывает ИК-светодиод под панелью.
    vTaskDelay(pdMS_TO_TICKS(180));
    if (c.kind == 0) {
      const bool ok = tx.send((decode_type_t)c.proto, c.code, c.bits);
      JET_LOG("ir: tv proto=%u bits=%u ok=%d\n", c.proto, c.bits, ok ? 1 : 0);
    } else {
      const int m = c.mode < 5 ? c.mode : 0;
      const int f = c.fan < 4 ? c.fan : 0;
      const bool ok = ac.sendAc((decode_type_t)c.proto, -1, c.power, c.power ? modes[m] : stdAc::opmode_t::kOff, (float)c.temp,
                true, fans[f], stdAc::swingv_t::kOff, stdAc::swingh_t::kOff, false, false, false, false, false, false, false, -1);
      JET_LOG("ir: ac proto=%u ok=%d\n", c.proto, ok ? 1 : 0);
    }
  }
}

void ir_begin() {
  if (s_q) return;
  s_q = xQueueCreate(8, sizeof(IrCmd));
  if (!s_q) { JET_LOG("ir: queue failed\n"); return; }
  BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(ir_task, "ir", 8192, nullptr, 8, nullptr, 0,
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (ok != pdPASS) xTaskCreatePinnedToCore(ir_task, "ir", 8192, nullptr, 8, nullptr, 0);
  JET_LOG("ir: task on GPIO%d\n", IR_PIN);
}

void ir_send_tv(uint8_t proto, uint64_t code, uint16_t bits) {
  if (!s_q) return;
  IrCmd c = {};
  c.kind = 0;
  c.proto = proto;
  c.code = code;
  c.bits = bits;
  xQueueSend(s_q, &c, 0);
}

void ir_test_tv() {
  ir_send_tv((uint8_t)decode_type_t::SAMSUNG, 0xE0E040BF, 32);
}

void ir_send_ac(uint8_t proto, bool power, int temp, int mode, int fan) {
  if (!s_q) return;
  IrCmd c = {};
  c.kind = 1;
  c.proto = proto;
  c.power = power;
  c.temp = (int8_t)temp;
  c.mode = (uint8_t)mode;
  c.fan = (uint8_t)fan;
  xQueueSend(s_q, &c, 0);
}

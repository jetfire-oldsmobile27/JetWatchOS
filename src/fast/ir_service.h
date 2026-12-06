// ir_service.h — отправка ИК в отдельной задаче (не блокирует кадры).
#pragma once
#include <stdint.h>

void ir_begin();
void ir_send_tv(uint8_t proto, uint64_t code, uint16_t bits);
void ir_send_ac(uint8_t proto, bool power, int temp, int mode, int fan);
void ir_test_tv();

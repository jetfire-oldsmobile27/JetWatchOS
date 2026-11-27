#include "UiQueue.h"
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

namespace {

struct UiMessage {
    void (*fn)(void*);
    void* arg;
};

constexpr int      UI_QUEUE_LEN = 16;
constexpr uint32_t UI_DRAIN_MAX = 16;   // не залипаем в loop() дольше одного кадра

QueueHandle_t s_q = nullptr;

} // namespace

void ui_queue_begin()
{
    if (!s_q) {
        s_q = xQueueCreate(UI_QUEUE_LEN, sizeof(UiMessage));
        if (!s_q) {
            Serial.println("[UIQ] queue alloc failed");
        }
    }
}

bool ui_post(void (*fn)(void*), void* arg)
{
    if (!fn) return false;
    if (!s_q) {
        // До инициализации очереди — выполняем сразу (мы и так в loopTask
        // во время setup()).
        fn(arg);
        return true;
    }

    UiMessage m{fn, arg};
    if (xQueueSend(s_q, &m, 0) != pdPASS) {
        Serial.println("[UIQ] full, message dropped");
        return false;
    }
    return true;
}

void ui_queue_poll()
{
    if (!s_q) return;

    UiMessage m;
    int n = 0;
    while (n++ < UI_DRAIN_MAX && xQueueReceive(s_q, &m, 0) == pdPASS) {
        m.fn(m.arg);
    }
}

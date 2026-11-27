#include "WorkerPool.h"
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <new>

namespace worker {
namespace {

struct PendingJob {
    std::function<void()> fn;
};

struct Lane {
    QueueHandle_t  q;
    TaskHandle_t   task[2];
    const char*    name;
    uint32_t       stack;
    UBaseType_t    prio;
    uint8_t        workers;
};

constexpr int IO_QUEUE_LEN = 8;
constexpr int BG_QUEUE_LEN = 8;

Lane s_io{nullptr, {nullptr, nullptr}, "io", 6 * 1024, 2, 1};
Lane s_bg{nullptr, {nullptr, nullptr}, "bg", 10 * 1024, 3, 2};

bool s_started = false;

void lane_task(void* arg)
{
    Lane* lane = static_cast<Lane*>(arg);
    PendingJob* job = nullptr;

    while (true) {
        if (xQueueReceive(lane->q, &job, portMAX_DELAY) != pdPASS) continue;
        if (!job) continue;

        // Задача не должна убивать worker: любое исключение гасим здесь.
        try {
            job->fn();
        } catch (...) {
        }

        delete job;
    }
}

bool lane_start(Lane& lane, int len)
{
    if (lane.q) return true;

    lane.q = xQueueCreate(len, sizeof(PendingJob*));
    if (!lane.q) {
        Serial.printf("[WORK] %s queue alloc failed\n", lane.name);
        return false;
    }

    uint8_t started = 0;
    for (uint8_t i = 0; i < lane.workers; ++i) {
        char name[8];
        if (lane.workers > 1) {
            snprintf(name, sizeof(name), "%s%u", lane.name, (unsigned)i);
        } else {
            snprintf(name, sizeof(name), "%s", lane.name);
        }
        BaseType_t ok = xTaskCreatePinnedToCore(
            lane_task, name, lane.stack, &lane, lane.prio,
            &lane.task[i], /*core*/ 0);
        if (ok != pdPASS) {
            Serial.printf("[WORK] %s task %u create failed\n",
                          lane.name, (unsigned)i);
            lane.task[i] = nullptr;
        } else {
            ++started;
        }
    }

    if (!started) {
        vQueueDelete(lane.q);
        lane.q = nullptr;
        return false;
    }

    if (lane.workers > 1) {
        Serial.printf("[WORK] lane '%s': %u task(s), prio=%u, stack=%u\n",
                      lane.name, (unsigned)started,
                      (unsigned)lane.prio, (unsigned)lane.stack);
    } else {
        Serial.printf("[WORK] lane '%s' started (prio=%u, stack=%u)\n",
                      lane.name, (unsigned)lane.prio, (unsigned)lane.stack);
    }
    return true;
}

bool lane_post(Lane& lane, std::function<void()>&& fn)
{
    if (!lane.q || !lane.task[0]) return false;

    PendingJob* job = new (std::nothrow) PendingJob{std::move(fn)};
    if (!job) return false;

    if (xQueueSend(lane.q, &job, 0) != pdPASS) {
        delete job;
        return false;
    }
    return true;
}

} // namespace

void begin()
{
    if (s_started) return;
    s_started = true;

    lane_start(s_io, IO_QUEUE_LEN);
    lane_start(s_bg, BG_QUEUE_LEN);
}

bool post(std::function<void()> fn)
{
    return lane_post(s_io, std::move(fn));
}

bool post_bg(std::function<void()> fn)
{
    return lane_post(s_bg, std::move(fn));
}

int pending()
{
    return s_io.q ? (int)uxQueueMessagesWaiting(s_io.q) : 0;
}

int pending_bg()
{
    return s_bg.q ? (int)uxQueueMessagesWaiting(s_bg.q) : 0;
}

} // namespace worker

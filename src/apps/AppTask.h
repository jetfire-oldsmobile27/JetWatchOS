#pragma once
#include <atomic>
#include <memory>
#include <type_traits>
#include <utility>
#include <new>

#include "core/UiQueue.h"
#include "core/WorkerPool.h"

// ---------------------------------------------------------------------------
//  apptask_* — фоновые задания приложений.
// ---------------------------------------------------------------------------
//  Раньше на каждое задание создавалась отдельная задача с 16 КБ стека,
//  а результат возвращался через lv_async_call() из чужого потока. При
//  LV_USE_OS = LV_OS_NONE это гонка с lv_task_handler().
//
//  Теперь:
//    * задания выполняются постоянным worker'ом (core 0);
//    * результат доставляется в loopTask через ui_post();
//    * AppToken по-прежнему позволяет отбросить результат, если экран/апп
//      уже уничтожены.
// ---------------------------------------------------------------------------

struct AppToken {
    std::atomic<bool> alive{true};
};

namespace apptask_detail {

template <typename Work, typename Deliver>
struct Job {
    std::shared_ptr<AppToken> tok;
    Work    work;
    Deliver deliver;
    using R = decltype(std::declval<Work>()());
    static_assert(!std::is_void_v<R>, "apptask_run requires a non-void result");
    R result{};

    static void deliver_cb(void* p)
    {
        std::unique_ptr<Job> j(static_cast<Job*>(p));
        if (j->tok && j->tok->alive) {
            j->deliver(std::move(j->result));
        }
    }

    // Выполняется в worker-задаче.
    void execute()
    {
        try {
            result = work();
        } catch (...) {
            // При исключении результат остаётся default-constructed.
        }

        if (!tok || !tok->alive) {
            delete this;
            return;
        }
        if (!ui_post(&Job::deliver_cb, this)) {
            delete this;
        }
    }

    // Fallback, если очередь worker'а переполнена. Мы вызываем этот путь
    // только из loopTask (первый вызов apptask_* всегда оттуда).
    void execute_inline()
    {
        try {
            result = work();
        } catch (...) {
        }
        if (tok && tok->alive) {
            deliver(std::move(result));
        }
        delete this;
    }
};

template <typename Work>
struct DetachedJob {
    Work work;

    void execute()
    {
        try {
            work();
        } catch (...) {
        }
        delete this;
    }
};

} // namespace apptask_detail

template <typename Work, typename Deliver>
void apptask_run(std::shared_ptr<AppToken> tok, Work work, Deliver deliver)
{
    using J = apptask_detail::Job<std::decay_t<Work>, std::decay_t<Deliver>>;

    J* j = new (std::nothrow) J{
        std::move(tok),
        std::forward<Work>(work),
        std::forward<Deliver>(deliver)
    };
    if (!j) return;

    if (!worker::post_bg([j]() { j->execute(); })) {
        j->execute_inline();
    }
}

template <typename Work>
void apptask_run_detached(Work work)
{
    using J = apptask_detail::DetachedJob<std::decay_t<Work>>;

    J* j = new (std::nothrow) J{std::forward<Work>(work)};
    if (!j) return;

    if (!worker::post_bg([j]() { j->execute(); })) {
        // Очередь переполнена — выполняем синхронно, чтобы не потерять
        // операцию (как делал старый fallback).
        try { j->work(); } catch (...) {}
        delete j;
    }
}

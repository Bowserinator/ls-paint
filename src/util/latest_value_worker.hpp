#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace lsp {

// Hands values to a handler on a background thread, one at a time. A value that
// is replaced before the handler gets to it is never handled, so the handler
// only ever sees the newest one.
//
// A value the handler reports as not taken stays visible through pending()
// until a newer value replaces it or a later attempt succeeds.
template <typename T>
class LatestValueWorker {
public:
    using Handler = std::function<bool(const T&)>;

    // `grace` is how long the destructor waits for the handler to finish.
    explicit LatestValueWorker(Handler handler, std::chrono::milliseconds grace = std::chrono::milliseconds(3000))
        : m_state(std::make_shared<State>()), m_handler(std::move(handler)), m_grace(grace) {}

    LatestValueWorker(const LatestValueWorker&) = delete;
    LatestValueWorker& operator=(const LatestValueWorker&) = delete;

    ~LatestValueWorker() {
        {
            const std::lock_guard lock(m_state->mutex);
            m_state->stop = true;
        }
        m_state->wake.notify_all();
        if (!m_thread.joinable()) return;
        // A handler that never returns must not hold up the program's exit:
        // the thread keeps its own share of the state and is left behind.
        if (finish(m_grace))
            m_thread.join();
        else
            m_thread.detach();
    }

    void submit(T value) {
        {
            const std::lock_guard lock(m_state->mutex);
            m_state->latest = std::move(value);
            m_state->unhandled = true;
            m_state->busy = true;
            if (!m_thread.joinable()) m_thread = std::thread([state = m_state, handler = m_handler] { run(*state, handler); });
        }
        m_state->wake.notify_one();
    }

    // The newest value that has not been taken, if any.
    [[nodiscard]] std::optional<T> pending() const {
        const std::lock_guard lock(m_state->mutex);
        return m_state->latest;
    }

    [[nodiscard]] bool has_pending() const {
        const std::lock_guard lock(m_state->mutex);
        return m_state->latest.has_value();
    }

    // Waits until everything submitted has been handled. False when `limit`
    // ran out first.
    bool finish(std::chrono::milliseconds limit) {
        std::unique_lock lock(m_state->mutex);
        return m_state->idle.wait_for(lock, limit, [this] { return !m_state->busy; });
    }

    void finish() { (void)finish(m_grace); }

private:
    struct State {
        std::mutex mutex;
        std::condition_variable wake;
        std::condition_variable idle;
        std::optional<T> latest;
        bool unhandled = false;
        bool busy = false;
        bool stop = false;
    };

    static void run(State& state, const Handler& handler) {
        std::unique_lock lock(state.mutex);
        for (;;) {
            state.wake.wait(lock, [&state] { return state.unhandled || state.stop; });
            if (!state.unhandled) return;
            const T value = *state.latest;
            state.unhandled = false;
            lock.unlock();
            bool taken = false;
            try {
                taken = handler(value);
            } catch (...) {
            }
            lock.lock();
            if (!state.unhandled) {
                if (taken) state.latest.reset();
                state.busy = false;
                state.idle.notify_all();
            }
        }
    }

    std::shared_ptr<State> m_state;
    Handler m_handler;
    std::chrono::milliseconds m_grace;
    std::thread m_thread;
};

}  // namespace lsp

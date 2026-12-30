// A fixed set of worker threads taking tasks from a queue. Unlike one thread per task
// (std::async), a finished worker immediately takes the next task, so the oldest
// result being slow does not leave the other cores idle.
#pragma once
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include "common.hpp"

class Pool {
public:
    explicit Pool(unsigned n) {
        for (unsigned i = 0; i < n; i++) workers.emplace_back([this] { run(); });
    }
    // waits for the task being run by each worker; tasks still queued are dropped
    ~Pool() {
        { std::lock_guard<std::mutex> g(mu); quit = true; todo.clear(); }
        cv.notify_all();
        for (auto &w : workers) w.join();
    }
    Pool(const Pool &) = delete;
    template <class F> auto submit(F f) -> std::future<decltype(f())> {
        auto task = std::make_shared<std::packaged_task<decltype(f())()>>(std::move(f));
        auto result = task->get_future();
        { std::lock_guard<std::mutex> g(mu); todo.push_back([task] { (*task)(); }); }
        cv.notify_one();
        return result;
    }
private:
    void run() {
        for (;;) {
            std::function<void()> job;
            { std::unique_lock<std::mutex> g(mu); cv.wait(g, [&] { return quit || !todo.empty(); });
              if (quit) return;
              job = std::move(todo.front()); todo.pop_front(); }
            job();
        }
    }
    std::mutex mu; std::condition_variable cv;
    std::deque<std::function<void()>> todo; bool quit = false;
    vector<std::thread> workers;
};

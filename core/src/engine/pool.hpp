// Runs `count` independent tasks on up to `workers` threads. The first refusal stops the hand-out of new tasks and is
// rethrown to the caller; tasks already running finish.

#pragma once

#include <algorithm>
#include <atomic>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

#include "common.hpp"

namespace ccf
{

inline int32_t worker_count(int32_t requested, int64_t tasks)
{
    int32_t workers = requested > 0 ? requested : int32_t(std::clamp(std::thread::hardware_concurrency(), 1u, 8u));
    return int32_t(std::max<int64_t>(1, std::min<int64_t>(workers, tasks)));
}

// `task(index, worker)`: `worker` is in [0, workers) and names the calling thread's own scratch.
template <typename Task>
void parallel_for(int64_t count, int32_t workers, Task &&task)
{
    workers = worker_count(workers, count);
    if (workers == 1)
    {
        for (int64_t i = 0; i < count; i++)
            task(i, 0);
        return;
    }
    std::atomic<int64_t> next{0};
    std::atomic<bool> failed{false};
    std::exception_ptr error;
    std::mutex lock;
    auto run = [&](int32_t worker) {
        for (;;)
        {
            const int64_t i = next.fetch_add(1);
            if (i >= count || failed.load(std::memory_order_relaxed))
                return;
            try
            {
                task(i, worker);
            }
            catch (...)
            {
                std::lock_guard<std::mutex> guard(lock);
                if (!error)
                    error = std::current_exception();
                failed = true;
            }
        }
    };
    std::vector<std::thread> threads;
    threads.reserve(size_t(workers - 1));
    for (int32_t w = 1; w < workers; w++)
        threads.emplace_back(run, w);
    run(0);
    for (std::thread &t : threads)
        t.join();
    if (error)
        std::rethrow_exception(error);
}

} // namespace ccf

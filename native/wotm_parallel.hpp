// ABOUTME: A small pool of threads that runs one batch of independent calls at a time with its caller: run(n, f) calls f(0) to f(n - 1)
// ABOUTME: spread over the caller and the pool, and returns once every call has returned. The server copy collects its chase seats on one.
#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace wotm
{
// One owner calls run(), one batch at a time. The calls of a batch must not depend on each other's order. With no threads (threads()
// 0) every call runs on the caller, in index order. The threads start with the pool and end when it is destroyed
class ParallelFor
{
public:
    explicit ParallelFor(unsigned threads)
    {
        for (unsigned i = 0; i < threads; ++i)
            pool_.emplace_back([this] { work(); });
    }
    ~ParallelFor()
    {
        {
            std::lock_guard<std::mutex> lk(m_);
            stop_ = true;
        }
        wake_.notify_all();
        for (std::thread &t : pool_)
            t.join();
    }
    ParallelFor(const ParallelFor &) = delete;
    ParallelFor &operator=(const ParallelFor &) = delete;

    unsigned threads() const { return unsigned(pool_.size()); }

    // The default size for the headless server copy on a machine of `cores`: none on 2 cores or fewer (a 2-vCPU VM shares them with
    // the recording thread, unmeasured), else one fewer than the cores, at most 4; none off the headless copy
    static unsigned defaultThreads(unsigned cores, bool headless) { return headless && cores > 2 ? std::min(4u, cores - 1) : 0u; }

    // Calls f(0) to f(n - 1) and returns when every call has returned. A call that throws: the batch's other calls still run (with a
    // pool), then the first exception is thrown here, on the caller
    void run(unsigned n, const std::function<void(unsigned)> &f)
    {
        if (pool_.empty() || n <= 1)
        {
            for (unsigned i = 0; i < n; ++i)
                f(i);
            return;
        }
        {
            std::lock_guard<std::mutex> lk(m_);
            f_ = &f;
            n_ = n;
            next_.store(0);
            left_ = n;
            ++batch_;
        }
        wake_.notify_all();
        take(f, n);   // the caller works too
        std::unique_lock<std::mutex> lk(m_);
        // every call returned, and no thread still holds this batch's f (the next batch starts the indices over)
        done_.wait(lk, [&] { return left_ == 0 && holding_ == 0; });
        f_ = nullptr;
        if (std::exception_ptr e = std::exchange(error_, nullptr))
            std::rethrow_exception(e);
    }

private:
    // runs the batch's calls not yet taken; counts each one done, and keeps the first exception a call throws
    void take(const std::function<void(unsigned)> &f, unsigned n)
    {
        for (unsigned i; (i = next_.fetch_add(1)) < n;)
        {
            std::exception_ptr e;
            try
            {
                f(i);
            }
            catch (...)
            {
                e = std::current_exception();
            }
            std::lock_guard<std::mutex> lk(m_);
            if (e && !error_)
                error_ = e;
            if (--left_ == 0)
                done_.notify_all();
        }
    }
    void work()
    {
        uint64_t seen = 0;
        for (;;)
        {
            const std::function<void(unsigned)> *f;
            unsigned n;
            {
                std::unique_lock<std::mutex> lk(m_);
                wake_.wait(lk, [&] { return stop_ || (batch_ != seen && f_); });
                if (stop_)
                    return;
                seen = batch_;
                f = f_, n = n_;
                ++holding_;
            }
            take(*f, n);
            std::lock_guard<std::mutex> lk(m_);
            if (--holding_ == 0)
                done_.notify_all();
        }
    }

    std::vector<std::thread> pool_;
    std::mutex m_;
    std::condition_variable wake_, done_;
    const std::function<void(unsigned)> *f_ = nullptr;
    unsigned n_ = 0, left_ = 0, holding_ = 0;   // the batch's calls not yet returned; the pool's threads working on it
    std::atomic<unsigned> next_{0};
    std::exception_ptr error_;   // the batch's first exception, thrown on the caller once the batch is done
    uint64_t batch_ = 0;
    bool stop_ = false;
};
}

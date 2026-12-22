// ABOUTME: A worker thread that runs jobs handed over frame by frame, in order, a bounded number of frames behind; its owner (the thread
// ABOUTME: that hands the jobs over) finishes it once: every job runs, then it is joined. The server copy records its thin streams on one.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace wotm
{
// Jobs of a frame (several per frame: one per seat) run on the worker's thread in the order handed over. push() waits while the oldest
// frame in the worker, the one running included, is `behind` frames back, so the worker holds at most `behind` frames and a waiting
// push() one more (a job is destroyed before the next frame may come in: a frame's snapshot holds a particle RAM buffer from a small
// pool). One thread owns it: the first to push() or finish(), the game's (the PS2 runtime runs every guest thread on it, so the copy's
// one stop path, netFail, is on it too). finish() runs every job handed over, joins the thread and returns; it is called once, by the
// owner, never by a job. A job handed over after it runs on the owner at once, in order. The thread starts with the first job
template <class Job> class OrderedWorker
{
public:
    OrderedWorker(std::function<void(Job &)> work, uint32_t behind) : work_(std::move(work)), behind_(behind ? behind : 1) {}
    // Precondition: the owner is done with it, its thread ended or the one destroying it. The copy's worker is a function static, destroyed
    // at exit by the thread that exits, the game thread (the owner) or the main thread once the game thread has ended
    ~OrderedWorker() { stop(); }
    OrderedWorker(const OrderedWorker &) = delete;
    OrderedWorker &operator=(const OrderedWorker &) = delete;

    void push(uint32_t frame, Job &&j)
    {
        mustOwn("push");
        if (finished_)
        {
            work_(j);
            std::lock_guard<std::mutex> lk(m_);
            ++done_;
            return;
        }
        if (!thread_.joinable())
            thread_ = std::thread([this] { run(); });
        std::unique_lock<std::mutex> lk(m_);
        const auto roomFor = [&] { return (!running_ && queue_.empty()) || oldest() + behind_ > frame; };
        if (!roomFor())
        {
            const auto t0 = std::chrono::steady_clock::now();
            room_.wait(lk, roomFor);
            ++waits_.pushes;
            waits_.ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        }
        queue_.emplace_back(frame, std::move(j));
        work_cv_.notify_one();
    }

    void finish()
    {
        mustOwn("finish");
        if (finished_)
            fail("finish called twice");
        stop();
    }

    // the pushes that waited for the worker (it was `behind` frames back) and their time in all, since the last call
    struct Waits
    {
        uint64_t pushes = 0;
        double ms = 0.0;
    };
    Waits takeWaits()
    {
        std::lock_guard<std::mutex> lk(m_);
        const Waits w = waits_;
        waits_ = {};
        return w;
    }

    uint64_t done()
    {
        std::lock_guard<std::mutex> lk(m_);
        return done_;
    }
    size_t left()
    {
        std::lock_guard<std::mutex> lk(m_);
        return queue_.size();
    }

private:
    // the calling thread owns the worker (the first one to call claims it); any other ends the process: two owners would race on it
    void mustOwn(const char *what)
    {
        std::thread::id none{};
        const std::thread::id me = std::this_thread::get_id();
        if (!owner_.compare_exchange_strong(none, me) && none != me)
            fail(what);
    }
    [[noreturn]] static void fail(const char *what)
    {
        std::fprintf(stderr, "[OrderedWorker] %s from a thread that is not its owner, or out of order\n", what);
        std::abort();
    }
    void stop()
    {
        if (finished_)
            return;
        finished_ = true;
        {
            std::lock_guard<std::mutex> lk(m_);
            stopping_ = true;
        }
        work_cv_.notify_one();
        if (thread_.joinable())
            thread_.join();
    }
    // the oldest frame in the worker (with one running or queued)
    uint32_t oldest() const { return running_ ? runningFrame_ : queue_.front().first; }
    void run()
    {
        for (;;)
        {
            std::pair<uint32_t, Job> j;
            {
                std::unique_lock<std::mutex> lk(m_);
                work_cv_.wait(lk, [&] { return !queue_.empty() || stopping_; });
                if (queue_.empty())   // stopping, and every job handed over has run
                    return;
                j = std::move(queue_.front());
                queue_.pop_front();
                running_ = true, runningFrame_ = j.first;
            }
            work_(j.second);
            j.second = Job{};   // its frame's buffers go before the next frame may come in
            std::lock_guard<std::mutex> lk(m_);
            running_ = false;
            ++done_;
            room_.notify_all();
        }
    }

    std::function<void(Job &)> work_;
    const uint32_t behind_;
    std::mutex m_;
    std::condition_variable work_cv_, room_;
    std::deque<std::pair<uint32_t, Job>> queue_;
    std::thread thread_;
    std::atomic<std::thread::id> owner_{};
    uint32_t runningFrame_ = 0;
    uint64_t done_ = 0;
    Waits waits_;
    bool running_ = false, stopping_ = false;
    bool finished_ = false;   // the owner's (and the destructor's) only
};
}   // namespace wotm

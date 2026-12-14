// ABOUTME: A worker thread that runs jobs handed over frame by frame, in order, a bounded number of frames behind; its owner (the thread
// ABOUTME: that hands the jobs over) finishes it once: every job runs, then it is joined. The server copy records its thin streams on one.
#pragma once

#include <cassert>
#include <condition_variable>
#include <cstdint>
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
    ~OrderedWorker() { stop(); }   // at exit, from whatever thread exits: the owner hands nothing over by then
    OrderedWorker(const OrderedWorker &) = delete;
    OrderedWorker &operator=(const OrderedWorker &) = delete;

    void push(uint32_t frame, Job &&j)
    {
        assert(owned());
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
        room_.wait(lk, [&] { return (!running_ && queue_.empty()) || oldest() + behind_ > frame; });
        queue_.emplace_back(frame, std::move(j));
        work_cv_.notify_one();
    }

    void finish()
    {
        assert(owned() && !finished_);
        stop();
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
    // the calling thread owns the worker (the first one to call makes itself its owner)
    bool owned()
    {
        if (owner_ == std::thread::id{})
            owner_ = std::this_thread::get_id();
        return owner_ == std::this_thread::get_id();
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
    std::thread::id owner_;
    uint32_t runningFrame_ = 0;
    uint64_t done_ = 0;
    bool running_ = false, stopping_ = false;
    bool finished_ = false;   // the owner's (and the destructor's) only
};
}   // namespace wotm

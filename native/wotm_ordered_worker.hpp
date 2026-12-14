// ABOUTME: A worker thread that runs jobs handed over frame by frame, in order, a bounded number of frames behind, and that any thread can
// ABOUTME: finish (every job handed over runs, then it is joined). The server copy records its thin streams on one (wotm_thin.inc).
#pragma once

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
// frame in hand, the one running included, is `behind` frames back, so at most `behind` frames are alive at once (a job is destroyed
// before the next frame may come in: a frame's snapshot holds a particle RAM buffer from a small pool).
// finish() from any thread: every job handed over runs, then the thread is joined, and every caller returns only then; from the worker's
// own thread (a job that ends the match) it only marks it stopping. After finish() a job runs on the thread that hands it over, once the
// worker has ended, so the order holds. The thread starts with the first job
template <class Job> class OrderedWorker
{
public:
    OrderedWorker(std::function<void(Job &)> work, uint32_t behind) : work_(std::move(work)), behind_(behind ? behind : 1) {}
    ~OrderedWorker() { finish(); }
    OrderedWorker(const OrderedWorker &) = delete;
    OrderedWorker &operator=(const OrderedWorker &) = delete;

    void push(uint32_t frame, Job &&j)
    {
        std::unique_lock<std::mutex> lk(m_);
        if (!stopping_ && !started_)
        {
            started_ = true, exited_ = false, ended_ = false;
            thread_ = std::thread([this] { run(); });
        }
        room_.wait(lk, [&] { return stopping_ || oldest() == 0 || oldest() + behind_ > frame; });
        if (stopping_)
        {
            ended_cv_.wait(lk, [&] { return exited_; });   // the jobs before this one first
            lk.unlock();
            work_(j);
            lk.lock();
            ++done_;
            return;
        }
        queue_.emplace_back(frame, std::move(j));
        work_cv_.notify_one();
    }

    void finish()
    {
        std::unique_lock<std::mutex> lk(m_);
        stopping_ = true;
        work_cv_.notify_one();
        room_.notify_all();
        if (ended_ || (thread_.joinable() && std::this_thread::get_id() == thread_.get_id()))
            return;
        if (joining_)   // another caller joins: wait for it
        {
            ended_cv_.wait(lk, [&] { return ended_; });
            return;
        }
        joining_ = true;
        lk.unlock();
        thread_.join();
        lk.lock();
        ended_ = true;
        ended_cv_.notify_all();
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
    // the oldest frame in hand (0: none)
    uint32_t oldest() const { return running_ ? running_ : queue_.empty() ? 0 : queue_.front().first; }
    void run()
    {
        for (;;)
        {
            std::pair<uint32_t, Job> j;
            {
                std::unique_lock<std::mutex> lk(m_);
                work_cv_.wait(lk, [&] { return !queue_.empty() || stopping_; });
                if (queue_.empty())   // stopping, and every job handed over has run
                {
                    exited_ = true;
                    ended_cv_.notify_all();
                    return;
                }
                j = std::move(queue_.front());
                queue_.pop_front();
                running_ = j.first;
            }
            work_(j.second);
            j.second = Job{};   // its frame's buffers go before the next frame may come in
            std::lock_guard<std::mutex> lk(m_);
            running_ = 0;
            ++done_;
            room_.notify_all();
        }
    }

    std::function<void(Job &)> work_;
    const uint32_t behind_;
    std::mutex m_;
    std::condition_variable work_cv_, room_, ended_cv_;
    std::deque<std::pair<uint32_t, Job>> queue_;
    std::thread thread_;
    uint32_t running_ = 0;
    uint64_t done_ = 0;
    // exited_: the thread has run its last job and returned (jobs handed over from then on run on their caller); ended_: and it is
    // joined (finish returns)
    bool started_ = false, stopping_ = false, joining_ = false, exited_ = true, ended_ = true;
};
}   // namespace wotm

#pragma once
// The threads that run a box's work, a parallel_for's helpers, and a plugin's writer.

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "containers.hpp"
#include "threads.hpp"

namespace fw::internal::rt {

// Tasks start in the order posted. A worker with nothing to do sleeps on a condition variable of its own, and the one
// that went to sleep last is woken first: its CPU sleeps the least deeply, and its caches are warm.
class WorkerPool {
public:
    WorkerPool() = default;
    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;
    ~WorkerPool() {
        if (!threads_.empty()) stop();
    }
    // init runs first on each worker (the box priority). stand_ins: a worker that has to wait for something
    // another task holds gets a stand-in (below); not for a pool whose tasks must stay on one thread.
    // name: the threads' name, "<name>-<i>" (set_thread_name; the benchmarks tell the framework's threads apart by it)
    void start(std::size_t n, std::function<void()> init = {}, bool stand_ins = false, std::string name = "fw:worker") {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = false;
        init_ = init;
        stand_ins_allowed_ = stand_ins;
        name_ = name;
        for (std::size_t i = 0; i < std::max<std::size_t>(n, 1); ++i)
            threads_.emplace_back([this, init, tn = name + "-" + std::to_string(threads_.size())] {
                set_thread_name(tn);
                if (init) init();
                note_scheduling();
                loop();
            });
    }
    // A real-time thread takes the pool's lock (threads.hpp); before start
    void inherit_priority() {
        internal::inherit_priority(mu_);
        internal::inherit_priority(raise_mu_);
    }
    void post(Task task) {
        Sleeper* s = nullptr;
        {
            const auto lk = lock_soon(mu_);
            tasks_.push_back(std::move(task));
            s = call_one();
        }
        if (s) s->cv.notify_one();
    }
    bool waiting() {
        std::lock_guard<std::mutex> lk(mu_);
        return !tasks_.empty();
    }
    // While it lives, the workers run with at least the real-time priority `level` (Linux; 0: as they are): a thread of
    // a higher one waits for something that one of them holds, or that a task in the queue does. Not while the pool
    // starts or its threads are joined
    class Raised {
    public:
        Raised(WorkerPool& pool, int level) : pool_(pool), level_(level) { pool_.raise(level_, true); }
        ~Raised() { pool_.raise(level_, false); }
        Raised(const Raised&) = delete;
        Raised& operator=(const Raised&) = delete;

    private:
        WorkerPool& pool_;
        const int level_;
    };
    // A worker of a pool is about to sleep until another task gives something up (a resource). That task
    // may be waiting in this pool, and with every worker asleep like this it would never run: for as long as the
    // returned object lives, another thread takes the worker's place. Null when the caller is not such a worker.
    struct StandIn {
        WorkerPool& pool;
        // Shared with the stand-in's thread, which never holds this object: its destructor takes the pool's lock,
        // and the thread looks at the flag with that lock held
        std::shared_ptr<std::atomic<bool>> over = std::make_shared<std::atomic<bool>>(false);
        explicit StandIn(WorkerPool& p) : pool(p) {}
        ~StandIn() {
            std::lock_guard<std::mutex> lk(pool.mu_);  // with the lock: the stand-in is asleep or has not looked yet
            *over = true;
            pool.call_all();
        }
    };
    static std::shared_ptr<StandIn> stand_in() {
        WorkerPool* p = current();
        if (!p) return nullptr;
        auto s = std::make_shared<StandIn>(*p);
        std::lock_guard<std::mutex> lk(p->mu_);
        if (!p->stand_ins_allowed_ || p->stop_) return nullptr;
        p->reap_stand_ins();
        auto gone = std::make_shared<std::atomic<bool>>(false);
        ++p->stand_ins_started_;  // before its thread exists
        p->stand_in_threads_.emplace_back(
            std::thread([p, over = s->over, gone, init = p->init_, tn = p->name_ + "-si"] {
                set_thread_name(tn);
                if (init) init();
                p->loop([&] { return over->load(); });
                *gone = true;  // joined later (reap_stand_ins): the thread is not gone yet
            }),
            gone);
        return s;
    }
    // The process's threads as count() reads them, without the stand-ins: those are the framework's own, not a
    // block's (the thread budget check). A stand-in may start or end while count() reads, so every one alive
    // at any moment of the reading is left out: those started by its end, less those joined before its start. One is
    // started before its thread exists and joined after its thread ended (join() returns once the kernel marked it
    // exiting, and process_threads() skips such a thread), so a stand-in count() saw is always left out; one it did
    // not see may be left out too, which only counts fewer.
    std::int64_t without_stand_ins(const std::function<std::int64_t()>& count) {
        std::uint64_t joined = 0;
        {
            std::lock_guard<std::mutex> lk(mu_);
            reap_stand_ins();  // those over: joined, so not left out again
            joined = stand_ins_joined_;
        }
        const std::int64_t threads = count();
        std::lock_guard<std::mutex> lk(mu_);
        return threads - static_cast<std::int64_t>(stand_ins_started_ - joined);
    }
    void stop() {  // the tasks posted before it still run
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = true;
            call_all();
        }
        for (auto& t : threads_) t.join();
        {
            std::lock_guard<std::mutex> lk(raise_mu_);
            threads_.clear();
            own_.reset();
            raised_ = 0;
        }
        decltype(stand_in_threads_) leaving;
        {
            std::lock_guard<std::mutex> lk(mu_);  // not held while joining: a stand-in still waiting needs it to leave
            leaving.swap(stand_in_threads_);
        }
        for (auto& t : leaving) t.first.join();
        std::lock_guard<std::mutex> lk(mu_);
        stand_ins_joined_ += leaving.size();  // stopped: no new ones
    }
    void detach() {
        {
            std::lock_guard<std::mutex> lk(raise_mu_);  // a group that did not stop in time may still raise them
            for (auto& t : threads_) t.detach();
            threads_.clear();
        }
        std::lock_guard<std::mutex> lk(mu_);
        for (auto& t : stand_in_threads_) t.first.detach();
        stand_in_threads_.clear();
        stand_ins_joined_ = stand_ins_started_;  // no longer this pool's to count
    }

private:
    // The workers are all scheduled alike: as the first of them finds itself, before anything raised it
    void note_scheduling() {
        std::lock_guard<std::mutex> lk(raise_mu_);
        if (!own_) own_ = scheduling();
    }
    void raise(int level, bool on) {
        std::lock_guard<std::mutex> lk(raise_mu_);
        if (on) levels_.insert(level);
        else levels_.erase(levels_.find(level));
        const int highest = levels_.empty() ? 0 : *levels_.rbegin();
        if (!own_ || highest == raised_) return;  // no worker runs yet: none holds anything
        raised_ = highest;
        for (auto& t : threads_) set_scheduling(t, highest > own_->priority ? realtime(highest) : *own_);
    }
    // Where a worker sleeps. The pool keeps them all for as long as it lives: one is notified after the lock was
    // released, when the worker it woke may have left already
    struct Sleeper {
        std::condition_variable cv;
        bool called = false;
    };
    // mu_ held: the worker to wake, when there is a task none was called for yet; the caller notifies it
    Sleeper* call_one() {
        if (asleep_.empty() || tasks_.size() <= called_) return nullptr;
        Sleeper* s = asleep_.back();
        asleep_.pop_back();
        s->called = true;
        ++called_;
        return s;
    }
    void call_all() {  // mu_ held: every worker looks again
        for (Sleeper* s : asleep_) {
            s->called = true;
            ++called_;
            s->cv.notify_one();
        }
        asleep_.clear();
    }
    // Joins the stand-ins that are over, with mu_ held (a leaving stand-in no longer takes it)
    void reap_stand_ins() {
        for (auto it = stand_in_threads_.begin(); it != stand_in_threads_.end();)
            if (it->second->load()) {
                it->first.join();
                it = stand_in_threads_.erase(it);
                ++stand_ins_joined_;
            } else {
                ++it;
            }
    }
    static WorkerPool*& current() {
        thread_local WorkerPool* p = nullptr;
        return p;
    }
    // over: a stand-in leaves once the worker it stands in for is back (after the task it is running)
    void loop(const std::function<bool()>& over = {}) {
        current() = this;
        std::unique_lock<std::mutex> lk(mu_);
        if (free_.empty()) free_.push_back(sleepers_.emplace_back(std::make_unique<Sleeper>()).get());
        Sleeper* me = free_.back();
        free_.pop_back();
        while (!(over && over())) {
            if (!tasks_.empty()) {
                Task task = tasks_.pop_front();
                lk.unlock();
                task();
                task = {};  // what it holds goes without the lock
                lk = lock_soon(mu_);
            } else if (stop_) {
                break;
            } else {
                asleep_.push_back(me);
                me->cv.wait(lk, [&] { return me->called; });
                me->called = false;
                --called_;
            }
        }
        free_.push_back(me);
        if (Sleeper* s = call_one()) s->cv.notify_one();  // a stand-in that leaves may have been called for a task
    }

    std::mutex mu_;  // guards everything below but threads_
    Fifo<Task> tasks_;
    std::vector<std::unique_ptr<Sleeper>> sleepers_;
    std::vector<Sleeper*> free_, asleep_;  // no worker's; sleeping, the last to do so last
    std::size_t called_ = 0;               // woken and not running yet: each looks for a task
    std::vector<std::thread> threads_;
    std::string name_ = "fw:worker";
    std::vector<std::pair<std::thread, std::shared_ptr<std::atomic<bool>>>> stand_in_threads_;
    std::function<void()> init_;
    bool stand_ins_allowed_ = false;
    std::uint64_t stand_ins_started_ = 0, stand_ins_joined_ = 0;  // stand-in threads so far
    bool stop_ = false;
    std::mutex raise_mu_;  // guards what follows
    std::optional<Scheduling> own_;
    std::multiset<int> levels_;  // of every Raised alive
    int raised_ = 0;             // the highest of them, as the workers have it
};

}  // namespace fw::internal::rt

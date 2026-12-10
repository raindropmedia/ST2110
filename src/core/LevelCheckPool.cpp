#include "core/LevelCheckPool.h"

#include <algorithm>

#ifdef __linux__
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace st2110 {

LevelCheckPool::LevelCheckPool(unsigned threads) {
    workers_.reserve(threads);
    for (unsigned i = 0; i < threads; ++i) {
        workers_.emplace_back([this] { run(); });
    }
}

LevelCheckPool::~LevelCheckPool() {
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    cv_.notify_all();
    for (auto& t : workers_) {
        t.join();
    }
}

bool LevelCheckPool::idle() const {
    std::lock_guard lock(mutex_);
    return !stop_ && busy_ + pending_.size() < workers_.size();
}

bool LevelCheckPool::admitLocked(const std::string& key) {
    constexpr auto kActiveWindow = std::chrono::seconds(1);
    if (stop_ || workers_.empty()) {
        return false;
    }
    if (!key.empty()) {
        const auto now = SteadyClock::now();
        shares_[key].lastOffer = now;
        size_t active = 0;
        for (auto it = shares_.begin(); it != shares_.end();) {
            if (now - it->second.lastOffer > kActiveWindow) {
                if (it->second.running == 0) {
                    it = shares_.erase(it);
                    continue;
                }
            } else {
                ++active;
            }
            ++it;
        }
        const size_t cap = std::max<size_t>(1, (workers_.size() + active - 1) / active);
        if (shares_[key].running >= cap) {
            return false;
        }
    }
    return busy_ + pending_.size() < workers_.size();
}

bool LevelCheckPool::wouldAccept(const std::string& key) {
    std::lock_guard lock(mutex_);
    return admitLocked(key);
}

bool LevelCheckPool::tryRun(const std::string& key, std::function<void()> task) {
    {
        std::lock_guard lock(mutex_);
        if (!admitLocked(key)) {
            return false;
        }
        if (!key.empty()) {
            ++shares_[key].running;
        }
        pending_.push_back({key, std::move(task)});
    }
    cv_.notify_one();
    return true;
}

void LevelCheckPool::run() {
#ifdef __linux__
    // Niedrigere Priorität: Die Prüfung nimmt sich nur übrige Rechenzeit, Empfang und Datenpfad gehen vor.
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), kNice);
#endif
    std::unique_lock lock(mutex_);
    while (true) {
        cv_.wait(lock, [this] { return stop_ || !pending_.empty(); });
        if (pending_.empty()) {
            return; // stop_ und nichts mehr zu tun
        }
        Task task = std::move(pending_.front());
        pending_.pop_front();
        ++busy_;
        lock.unlock();
        try {
            task.work();
        } catch (...) {
            // Eine fehlerhafte Prüfung darf den Thread nicht beenden.
        }
        task.work = nullptr; // Aufgabe (und was sie hält) außerhalb der Sperre freigeben
        lock.lock();
        --busy_;
        if (!task.key.empty()) {
            auto it = shares_.find(task.key);
            if (it != shares_.end() && it->second.running > 0) {
                --it->second.running;
            }
        }
    }
}

} // namespace st2110

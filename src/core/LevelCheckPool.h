#pragma once

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace st2110 {

// Arbeitsthreads der Dauerprüfung und der Messbilder für alle Flows (ADR 0013). Ohne Warteschlange: Eine
// Aufgabe wird nur angenommen, wenn ein Thread frei ist; sonst überspringt die Quelle das Bild und zählt es.
// So staut sich nie Arbeit auf, und die Prüfdichte folgt der verfügbaren Rechenzeit. Damit ein Flow nicht
// alle Threads belegt, darf jeder Schlüssel (Flow) höchstens ⌈Threads / aktive Schlüssel⌉ Aufgaben zugleich
// laufen haben; aktiv ist ein Schlüssel, der in der letzten Sekunde etwas angeboten hat (auch abgelehnt).
class LevelCheckPool {
  public:
    explicit LevelCheckPool(unsigned threads);
    ~LevelCheckPool();
    LevelCheckPool(const LevelCheckPool&) = delete;
    LevelCheckPool& operator=(const LevelCheckPool&) = delete;

    unsigned threads() const { return static_cast<unsigned>(workers_.size()); }
    // true, wenn eine Aufgabe sofort angenommen würde (zum Vermeiden einer unnötigen Kopie des Bildes).
    bool idle() const;
    // Führt task auf einem freien Thread aus; false, wenn alle belegt sind. Ausnahmen der Aufgabe werden
    // verworfen.
    bool tryRun(std::function<void()> task) { return tryRun({}, std::move(task)); }
    // Wie oben, mit gerechter Verteilung nach key (leer: ohne Begrenzung je Schlüssel).
    bool tryRun(const std::string& key, std::function<void()> task);
    // Ob tryRun(key, …) jetzt angenommen würde (vor einer teuren Kopie im Aufrufer); zählt als Angebot.
    bool wouldAccept(const std::string& key);

    static constexpr int kNice = 10; // Priorität der Threads unter Linux (setpriority)

  private:
    using SteadyClock = std::chrono::steady_clock;
    struct Share {
        unsigned running = 0; // angenommen, noch nicht fertig
        SteadyClock::time_point lastOffer;
    };
    struct Task {
        std::string key;
        std::function<void()> work;
    };

    void run();
    bool admitLocked(const std::string& key);

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Task> pending_; // höchstens so viele wie freie Threads
    std::map<std::string, Share> shares_;
    unsigned busy_ = 0;
    bool stop_ = false;
    std::vector<std::thread> workers_;
};

} // namespace st2110

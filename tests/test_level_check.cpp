#include "core/LevelCheck.h"
#include "core/LevelCheckPool.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <doctest/doctest.h>
#include <mutex>
#include <stdexcept>
#include <thread>

using namespace st2110;

namespace {

LevelStats stats(uint64_t gamut, uint64_t luma = 0, uint64_t reserved = 0) {
    LevelStats s;
    s.pixels = 1000;
    s.gamutErrors = gamut;
    s.lumaR103Errors = luma;
    s.reservedCodes = reserved;
    return s;
}

// Bilder im Abstand von 20 ms (50 Bilder/s) von from bis to (ausschließlich); liefert alle Ereignisse.
std::vector<LevelEvent> feed(LevelTracker& t, double from, double to, const LevelStats& s) {
    std::vector<LevelEvent> all;
    for (double now = from; now < to - 1e-9; now += 0.02) {
        REQUIRE(t.start(now));
        auto e = t.add(s, now);
        all.insert(all.end(), e.begin(), e.end());
    }
    return all;
}

} // namespace

TEST_CASE("LevelCheck: Urteil je Bild nach Fläche und Sperrwerten") {
    const LevelLimits limits;
    CHECK_FALSE(judgeLevels(stats(10), limits).violated[0]); // genau 1 %: nicht mehr als die Grenze
    CHECK(judgeLevels(stats(11), limits).violated[0]);
    CHECK(judgeLevels(stats(11), limits).gamutAreaPct == doctest::Approx(1.1));
    CHECK(judgeLevels(stats(0, 11), limits).violated[1]);
    CHECK(judgeLevels(stats(0, 0, 1), limits).violated[2]); // ein Sperrwert genügt
    LevelStats empty;
    CHECK_FALSE(judgeLevels(empty, limits).violated[0]);
}

TEST_CASE("LevelCheck: Gamut-Ereignis erst nach der Mindestdauer, Ende nach ebenso langer Ruhe") {
    LevelTracker t;
    CHECK(t.toJson(0)["verdict"].is_null());
    CHECK(feed(t, 0, 1.0, stats(0)).empty());
    CHECK(t.toJson(1.0)["verdict"] == "passed");
    // 1,5 s Verletzung, ein sauberes Bild, wieder 1,5 s: kein Ereignis (Flattern)
    CHECK(feed(t, 1.0, 2.5, stats(45)).empty());
    CHECK(feed(t, 2.5, 2.52, stats(0)).empty());
    CHECK(feed(t, 2.52, 4.0, stats(45)).empty());
    // Dauerhafte Verletzung: genau ein Ereignis nach 2 s
    auto e = feed(t, 4.0, 6.0, stats(45));
    REQUIRE(e.size() == 1);
    CHECK(e[0].level == "warn");
    CHECK(e[0].text.find("4,5 %") != std::string::npos);
    CHECK(e[0].text.find("Grenze 1,0 %") != std::string::npos);
    CHECK(t.active(LevelCheckKind::Gamut));
    CHECK(t.toJson(6.0)["verdict"] == "failed");
    CHECK(feed(t, 6.0, 7.0, stats(80)).empty());
    // Ruhe: Ende nach 2 s mit der größten Fläche der Verletzung
    e = feed(t, 7.0, 9.1, stats(0));
    REQUIRE(e.size() == 1);
    CHECK(e[0].level == "info");
    CHECK(e[0].text.find("8,0 %") != std::string::npos);
    CHECK_FALSE(t.active(LevelCheckKind::Gamut));
    const auto j = t.toJson(9.1);
    CHECK(j["verdict"] == "passed");
    CHECK(j["gamut"]["violatingFrames"].get<uint64_t>() > 0);
    CHECK(j["gamut"]["lastViolationAgoSec"].get<double>() == doctest::Approx(2.1).epsilon(0.02));
    CHECK(j["total"]["maxGamutAreaPct"].get<double>() == doctest::Approx(8.0));
}

TEST_CASE("LevelCheck: Sperrwerte sofort als Fehler, Y' getrennt vom Gamut") {
    LevelTracker t;
    auto e = feed(t, 0, 0.02, stats(0, 0, 3));
    REQUIRE(e.size() == 1);
    CHECK(e[0].level == "error");
    CHECK(e[0].text.find("3 Bildpunkte") != std::string::npos);
    CHECK(t.active(LevelCheckKind::Reserved));
    CHECK_FALSE(t.active(LevelCheckKind::Gamut));
    e = feed(t, 0.02, 3.0, stats(0, 20, 0)); // Sperrwerte weg, Y' verletzt
    REQUIRE(e.size() == 2);
    CHECK(e[0].text.find("Y'") != std::string::npos); // nach 2 s
    CHECK(e[1].text.find("keine Sperrwerte") != std::string::npos);
    CHECK(t.active(LevelCheckKind::Luma));
}

TEST_CASE("LevelCheck: Rate, Abschalten, übersprungene Bilder, Intervall und Zurücksetzen") {
    LevelLimits limits;
    limits.fps = 10;
    LevelTracker t(limits);
    int started = 0;
    for (int i = 0; i < 50; ++i) { // 1 s mit 50 Bildern/s
        if (t.start(i * 0.02)) {
            ++started;
            t.add(stats(0), i * 0.02);
        } else {
            t.skipped(); // hier nur zum Zählen benutzt
        }
    }
    CHECK(started == 10);
    auto j = t.toJson(1.0);
    CHECK(j["limits"]["fps"] == 10.0);
    CHECK(j["total"]["checkedFrames"] == 10);
    CHECK(j["checkedFps"].get<double>() == doctest::Approx(10.0).epsilon(0.1));
    const auto interval = t.takeInterval();
    CHECK(interval["checkedFrames"] == 10);
    CHECK(interval["skippedFrames"] == 40);
    CHECK(t.takeInterval()["checkedFrames"] == 0);
    t.reset();
    CHECK(t.toJson(1.0)["total"]["checkedFrames"] == 0);
    // Ohne neue Prüfung fällt die Rate nach 2 s auf 0
    CHECK(t.toJson(5.0)["checkedFps"] == 0.0);

    LevelLimits off;
    off.enabled = false;
    LevelTracker none(off);
    CHECK_FALSE(none.start(0));
    CHECK(none.toJson(0)["enabled"] == false);
}

TEST_CASE("LevelCheckPool: nimmt nur an, solange ein Thread frei ist") {
    LevelCheckPool pool(2);
    CHECK(pool.threads() == 2);
    std::mutex m;
    std::condition_variable cv;
    bool release = false;
    std::atomic<int> started{0}, done{0};
    auto blocking = [&] {
        ++started;
        std::unique_lock lock(m);
        cv.wait(lock, [&] { return release; });
        ++done;
    };
    CHECK(pool.idle());
    CHECK(pool.tryRun(blocking));
    CHECK(pool.tryRun(blocking));
    CHECK_FALSE(pool.idle());
    CHECK_FALSE(pool.tryRun(blocking)); // beide belegt: Bild überspringen
    {
        std::lock_guard lock(m);
        release = true;
    }
    cv.notify_all();
    for (int i = 0; i < 500 && !(done == 2 && pool.idle()); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(done == 2);
    CHECK(pool.idle());
    // Eine Ausnahme beendet den Thread nicht
    CHECK(pool.tryRun([] { throw std::runtime_error("Test"); }));
    std::atomic<bool> after{false};
    for (int i = 0; i < 500 && !pool.tryRun([&] { after = true; }); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    for (int i = 0; i < 500 && !after; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(after);

    LevelCheckPool empty(0);
    CHECK_FALSE(empty.idle());
    CHECK_FALSE(empty.tryRun([] {}));
}

TEST_CASE("LevelCheckPool: verteilt die Threads gerecht auf die Flows") {
    LevelCheckPool pool(4);
    std::mutex m;
    std::condition_variable cv;
    bool release = false;
    std::atomic<int> done{0};
    auto blocking = [&] {
        std::unique_lock lock(m);
        cv.wait(lock, [&] { return release; });
        ++done;
    };
    // Ein Flow allein darf alle Threads nutzen
    CHECK(pool.tryRun("v1", blocking));
    CHECK(pool.tryRun("v1", blocking));
    // Bietet ein zweiter Flow an, gilt je Flow höchstens die Hälfte
    CHECK(pool.tryRun("v2", blocking));
    CHECK_FALSE(pool.tryRun("v1", blocking)); // v1 hat seine zwei
    CHECK(pool.tryRun("v2", blocking));
    CHECK_FALSE(pool.tryRun("v2", blocking)); // alle Threads belegt
    {
        std::lock_guard lock(m);
        release = true;
    }
    cv.notify_all();
    for (int i = 0; i < 500 && !(done == 4 && pool.idle()); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(done == 4);
    CHECK(pool.tryRun("v1", [] {}));
}

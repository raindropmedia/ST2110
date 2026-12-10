#include "core/FrameCheck.h"
#include "core/Options.h"
#include "core/TestSignal.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <doctest/doctest.h>
#include <mutex>
#include <stdexcept>
#include <thread>

using namespace st2110;

namespace {

constexpr uint32_t kWidth = 64;
constexpr uint32_t kHeight = 32;

std::shared_ptr<FlowMonitor> videoMonitor(double& t) {
    FlowConfig f;
    std::string error;
    REQUIRE(parseFlowSpec(Media::Video, "239.0.0.1:20000,format=64x32p50,name=Kamera", f, error));
    auto m = std::make_shared<FlowMonitor>(f, FlowMonitor::EventSink{}, [&t] { return t; });
    m->scope().setSupported(true);
    return m;
}

// Testbild im Transportformat, auf Wunsch mit den Pegelfehlern der Demo (≈ 4,5 % Gamut).
std::vector<uint8_t> testFrame(bool faults) {
    PixelPatternGenerator g(PixelFormat{}, kWidth, kHeight, false);
    std::vector<uint8_t> frame(g.frameBytes());
    g.render(frame.data(), 0.0);
    if (faults) {
        drawLevelFaultsRfc4175(frame.data(), kWidth, kHeight);
    }
    return frame;
}

void waitIdle(LevelCheckPool& pool, const std::shared_ptr<FrameCheckGate>& gate) {
    for (int i = 0; i < 1000 && !(pool.idle() && gate->running() == 0); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(gate->running() == 0);
}

} // namespace

TEST_CASE("FrameCheckGate: begrenzt gehaltene Rahmen, schließt und wartet") {
    FrameCheckGate gate(2);
    CHECK(gate.enter(true));
    CHECK(gate.enter(true));
    CHECK_FALSE(gate.enter(true)); // zwei Rahmen gehalten
    CHECK(gate.enter(false));      // Kopie im Aufrufer hält keinen
    CHECK(gate.held() == 2);
    gate.released();
    CHECK(gate.enter(true));
    gate.close();
    CHECK_FALSE(gate.enter(false));
    std::thread worker([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        for (int i = 0; i < 4; ++i) {
            gate.leave();
        }
    });
    gate.drain();
    CHECK(gate.running() == 0);
    worker.join();
}

TEST_CASE("FrameCheck: Dauerprüfung kopiert, gibt den Rahmen genau einmal zurück und zählt") {
    double t = 1.0;
    auto monitor = videoMonitor(t);
    LevelCheckPool pool(2);
    auto gate = std::make_shared<FrameCheckGate>(4);
    const std::vector<uint8_t> original = testFrame(true);
    const ColorInfo color = monitor->config().video->format.color;
    std::atomic<int> released{0};
    const auto source = [&] {
        FrameCheckSource s;
        s.copy = [&](std::vector<uint8_t>& buffer, ScopeFrame& frame) {
            return copyRfc4175Frame(original.data(), original.size(), kWidth, kHeight, buffer, frame);
        };
        s.release = [&] { ++released; };
        return s;
    };

    // Ohne Messbilder der Quelle: nichts zu tun, Rahmen bleibt beim Aufrufer
    monitor->scope().setSupported(false);
    CHECK(submitFrameCheck(pool, gate, monitor, t, color, source()) == FrameCheckResult::NotNeeded);
    monitor->scope().setSupported(true);

    CHECK(submitFrameCheck(pool, gate, monitor, t, color, source()) == FrameCheckResult::Submitted);
    waitIdle(pool, gate);
    CHECK(released == 1);
    CHECK(gate->held() == 0);
    auto check = monitor->snapshot()["levelCheck"];
    CHECK(check["total"]["checkedFrames"] == 1);
    CHECK(check["last"]["gamutAreaPct"].get<double>() > 1.0);
    CHECK(check["last"]["pixels"] == kWidth * kHeight);

    // Wirft die Kopie, wird der Rahmen trotzdem zurückgegeben und das Bild als ausgelassen gezählt
    t += 0.02;
    FrameCheckSource failing = source();
    failing.copy = [](std::vector<uint8_t>&, ScopeFrame&) -> bool { throw std::runtime_error("Test"); };
    CHECK(submitFrameCheck(pool, gate, monitor, t, color, failing) == FrameCheckResult::Submitted);
    waitIdle(pool, gate);
    CHECK(released == 2);
    CHECK(gate->held() == 0);
    // Die Ausnahme beendet die Aufgabe vor dem Zählen; die Aufgabe hinterlässt nichts Halbes.
    CHECK(monitor->snapshot()["levelCheck"]["total"]["checkedFrames"] == 1);
}

TEST_CASE("FrameCheck: belegter Pool zählt ausgelassen, Messbild kommt beim nächsten Bild") {
    double t = 1.0;
    auto monitor = videoMonitor(t);
    LevelCheckPool pool(1);
    auto gate = std::make_shared<FrameCheckGate>();
    const std::vector<uint8_t> original = testFrame(false);
    const ColorInfo color = monitor->config().video->format.color;
    FrameCheckSource source;
    source.copy = [&](std::vector<uint8_t>& buffer, ScopeFrame& frame) {
        return copyRfc4175Frame(original.data(), original.size(), kWidth, kHeight, buffer, frame);
    };
    int released = 0;
    source.release = [&] { ++released; };

    std::mutex m;
    std::condition_variable cv;
    bool go = false;
    REQUIRE(pool.tryRun([&] {
        std::unique_lock lock(m);
        cv.wait(lock, [&] { return go; });
    }));
    monitor->scope().request(t, ScopeSettings{});
    CHECK(submitFrameCheck(pool, gate, monitor, t, color, source) == FrameCheckResult::Skipped);
    CHECK(released == 0); // der Aufrufer gibt den Rahmen selbst zurück
    CHECK(monitor->snapshot()["levelCheck"]["total"]["skippedFrames"] == 1);
    CHECK(monitor->scope().due(t)); // Reservierung zurückgenommen
    {
        std::lock_guard lock(m);
        go = true;
    }
    cv.notify_all();
    for (int i = 0; i < 1000 && !pool.idle(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    // Messbild und Dauerprüfung aus einer Auswertung
    t += 0.02;
    CHECK(submitFrameCheck(pool, gate, monitor, t, color, source) == FrameCheckResult::Submitted);
    CHECK_FALSE(monitor->scope().due(t)); // reserviert, solange das Bild im Pool ist
    waitIdle(pool, gate);
    CHECK(released == 1);
    CHECK(monitor->scope().latest().sequence == 1);
    CHECK(monitor->scope().latest().frameWidth == kWidth);
    CHECK(monitor->snapshot()["levelCheck"]["total"]["checkedFrames"] == 1);
    CHECK(monitor->snapshot()["levelCheck"]["verdict"] == "passed");

    // Geschlossenes Gate: keine neuen Aufgaben
    gate->close();
    t += 0.02;
    CHECK(submitFrameCheck(pool, gate, monitor, t, color, source) == FrameCheckResult::Skipped);
}

TEST_CASE("FrameCheck: Kopie im Aufrufer für NDI, ohne Rückgabe über die Aufgabe") {
    double t = 1.0;
    auto monitor = videoMonitor(t);
    LevelCheckPool pool(1);
    auto gate = std::make_shared<FrameCheckGate>(1);
    std::vector<uint8_t> uyvy(static_cast<size_t>(kWidth) * 2 * kHeight, 0x80);
    for (size_t i = 1; i < uyvy.size(); i += 2) {
        uyvy[i] = 0xFA; // Y' 250: über 105 % (8 Bit: 246) auf der ganzen Fläche
    }
    const std::thread::id caller = std::this_thread::get_id();
    std::thread::id copiedOn;
    FrameCheckSource source;
    source.copyInCaller = true;
    source.copy = [&](std::vector<uint8_t>& buffer, ScopeFrame& frame) {
        copiedOn = std::this_thread::get_id();
        return copyNdiFrame("UYVY", uyvy.data(), kWidth * 2, kWidth, kHeight, buffer, frame);
    };
    source.release = [] { FAIL("release darf bei Kopie im Aufrufer nicht laufen"); };
    const ColorInfo color = ndiColorInfo(kWidth, kHeight, false);
    CHECK(submitFrameCheck(pool, gate, monitor, t, color, source) == FrameCheckResult::Submitted);
    CHECK(copiedOn == caller);
    waitIdle(pool, gate);
    auto check = monitor->snapshot()["levelCheck"];
    CHECK(check["total"]["checkedFrames"] == 1);
    CHECK(check["last"]["lumaAreaPct"].get<double>() == doctest::Approx(100));
}

TEST_CASE("FrameCheck: Kopien von RFC 4175 und NDI") {
    std::vector<uint8_t> buffer;
    ScopeFrame frame;
    const std::vector<uint8_t> rfc(static_cast<size_t>(kWidth / 2) * 5 * kHeight + 7, 1);
    REQUIRE(copyRfc4175Frame(rfc.data(), rfc.size(), kWidth, kHeight, buffer, frame));
    CHECK(frame.height == kHeight);
    CHECK(buffer.size() == static_cast<size_t>(kWidth / 2) * 5 * kHeight);
    // Halbbild: nur so viele Zeilen, wie der Rahmen enthält
    REQUIRE(copyRfc4175Frame(rfc.data(), rfc.size() / 2, kWidth, kHeight, buffer, frame));
    CHECK(frame.height == kHeight / 2);
    CHECK_FALSE(copyRfc4175Frame(rfc.data(), 10, kWidth, kHeight, buffer, frame));
    CHECK_FALSE(copyRfc4175Frame(nullptr, rfc.size(), kWidth, kHeight, buffer, frame));

    // NDI mit Füllbytes je Zeile: die Kopie ist lückenlos
    const size_t stride = kWidth * 4 + 16;
    std::vector<uint8_t> bgra(stride * kHeight, 0);
    for (uint32_t row = 0; row < kHeight; ++row) {
        bgra[row * stride] = static_cast<uint8_t>(row);
    }
    REQUIRE(copyNdiFrame("BGRX", bgra.data(), stride, kWidth, kHeight, buffer, frame));
    CHECK(frame.layout == ScopeLayout::Bgra8);
    CHECK(buffer.size() == static_cast<size_t>(kWidth) * 4 * kHeight);
    CHECK(buffer[static_cast<size_t>(kWidth) * 4 * 5] == 5);
    CHECK_FALSE(copyNdiFrame("P216", bgra.data(), stride, kWidth, kHeight, buffer, frame));
    CHECK_FALSE(copyNdiFrame("BGRA", bgra.data(), kWidth, kWidth, kHeight, buffer, frame)); // Zeile zu kurz
}

#include "demo/DemoNdiStream.h"

#include "core/FrameCheck.h"
#include "core/Preview.h"
#include "core/TestSignal.h"
#include "core/VideoScope.h"

#include <chrono>
#include <cstring>
#include <random>

namespace st2110 {

namespace {
constexpr uint32_t kRate = 50;
constexpr int kPatternVariant = 3; // Farbbalken verschoben, damit sich NDI von den ST-2110-Flows abhebt
constexpr int64_t kPeriod100ns = 10'000'000 / kRate;
constexpr uint32_t kSampleRate = 48000;
constexpr uint16_t kChannels = 2;
} // namespace

DemoNdiStream::DemoNdiStream(std::shared_ptr<FlowMonitor> monitor, const std::atomic<bool>* glitch,
                             LevelCheckPool& pool, const std::atomic<bool>* levelFault)
    : monitor_(std::move(monitor)), glitch_(glitch), levelFault_(levelFault), pool_(&pool) {
    monitor_->setPreviewSupported(true);
    monitor_->scope().setSupported(true);
    monitor_->audioPreview().configure(kSampleRate, kChannels);
    thread_ = std::thread([this] { run(); });
    checkThread_ = std::thread([this] { runChecks(); });
}

DemoNdiStream::~DemoNdiStream() {
    stop_ = true;
    if (thread_.joinable()) {
        thread_.join();
    }
    if (checkThread_.joinable()) {
        checkThread_.join();
    }
}

void DemoNdiStream::runChecks() {
    // Messbilder und Dauerprüfung wie im NDI-Empfänger: je Bild submitFrameCheck mit Kopie im Aufrufer
    // (hier: Testbild als UYVY 8 Bit zeichnen), nur wenn der Pool die Aufgabe annimmt.
    constexpr uint32_t kWidth = 1920;
    constexpr uint32_t kHeight = 1080;
    PlanarPatternGenerator generator(kWidth, kHeight, false, 8, kPatternVariant);
    std::vector<uint16_t> y(generator.lumaSamples()), cb(generator.chromaSamples()),
        cr(generator.chromaSamples());
    const ColorInfo color = ndiColorInfo(kWidth, kHeight, false);
    const double period = 1.0 / kRate;
    double next = 0;
    while (!stop_) {
        const double now = monitor_->clockNow();
        if (now < next) {
            std::this_thread::sleep_for(std::chrono::duration<double>(std::max(next - now, 0.0005)));
            continue;
        }
        next = std::max(next + period, now - period); // nach Pausen nicht nachholen
        const bool fault = levelFault_ != nullptr && levelFault_->load();
        FrameCheckSource source;
        source.copyInCaller = true;
        source.copy = [&](std::vector<uint8_t>& buffer, ScopeFrame& frame) {
            generator.render(y.data(), cb.data(), cr.data(), now);
            buffer.resize(static_cast<size_t>(kWidth) * 2 * kHeight);
            planarToUyvy8(y.data(), cb.data(), cr.data(), kWidth, kHeight, 8, buffer.data(), kWidth * 2);
            if (fault) {
                drawLevelFaultsUyvy8(buffer.data(), kWidth, kHeight);
            }
            frame = ScopeFrame{};
            frame.layout = ScopeLayout::Uyvy8;
            frame.width = kWidth;
            frame.height = kHeight;
            frame.data = buffer.data();
            return true;
        };
        submitFrameCheck(*pool_, nullptr, monitor_, now, color, std::move(source));
    }
}

void DemoNdiStream::run() {
    using Clock = std::chrono::steady_clock;
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> jitter(0.0, 1.5e-3);
    const auto start = Clock::now();
    const auto wallStart = std::chrono::system_clock::now();
    auto wallNs = [&](double t) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(wallStart.time_since_epoch()).count() +
               static_cast<int64_t>(t * 1e9);
    };
    uint64_t frame = 0;
    uint64_t dropped = 0;
    uint64_t audioSamples = 0;
    double nextSecond = 1.0;
    double hold = 0;
    NdiPerformance perf;
    perf.connections = 1;
    std::vector<float> tone;
    uint64_t rx = 0;
    uint64_t tx = 0;
    while (!stop_) {
        const double target = static_cast<double>(frame) / kRate + hold;
        const double now = std::chrono::duration<double>(Clock::now() - start).count();
        if (now < target) {
            std::this_thread::sleep_for(std::chrono::microseconds(500));
            continue;
        }
        // Störung: jedes 40. Bild kommt 70 ms zu spät, jedes 100. wird verworfen
        const bool glitch = glitch_ != nullptr && glitch_->load();
        if (glitch && frame % 40 == 39) {
            hold += 0.07;
        }
        const double t = now;
        const int64_t wall = wallNs(t);
        NdiVideoReport r;
        r.width = 1920;
        r.height = 1080;
        std::memcpy(r.fourcc, "UYVY", 5);
        r.rateNumerator = kRate;
        r.rateDenominator = 1;
        r.timecode = static_cast<int64_t>(frame) * kPeriod100ns;
        // Sender 3 ms vor dem Empfang plus Jitter (Netz und Warteschlangen), Uhren gleich
        r.timestamp = (wall - static_cast<int64_t>((3e-3 + jitter(rng)) * 1e9)) / 100;
        r.bytes = 1920u * 1080u * 2u;
        ++perf.videoFrames;
        if (glitch && frame % 100 == 99) {
            ++dropped;
        } else {
            monitor_->onNdiVideo(r, wall);
        }
        // Ton: ein Block je Bild, Zeitcode wie das Bild (gleicher Takt)
        NdiAudioReport a;
        a.sampleRate = kSampleRate;
        a.channels = kChannels;
        a.samples = kSampleRate / kRate;
        a.timecode = r.timecode;
        a.timestamp = r.timestamp;
        monitor_->onNdiAudio(a, wall);
        ++perf.audioFrames;
        if (monitor_->audioPreview().wanted(monitor_->clockNow())) {
            generateTestTone(tone, audioSamples, a.samples, kChannels, kSampleRate);
            monitor_->audioPreview().pushFloat(tone.data(), a.samples);
        }
        audioSamples += a.samples;

        // Vorschau
        auto& preview = monitor_->videoPreview();
        if (preview.due(monitor_->clockNow())) {
            const PreviewSettings settings = preview.settings();
            const uint32_t width = std::min<uint32_t>(settings.maxWidth, 1920) & ~1u;
            PreviewImage image;
            renderTestPattern(image, width, std::max<uint32_t>(2, width * 1080 / 1920), t, kPatternVariant,
                              glitch);
            if (levelFault_ != nullptr && levelFault_->load()) {
                drawLevelFaultsRgb8(image.rgb.data(), image.width, image.height);
            }
            if (encodeJpeg(image, settings.quality)) {
                image.rgb = {};
                preview.put(std::move(image), monitor_->clockNow());
            }
        }

        if (t >= nextSecond) {
            nextSecond += 1.0;
            perf.videoDropped = dropped;
            perf.videoQueued = glitch ? 2 : 0;
            monitor_->onNdiPerformance(perf);
            rx += 19'000'000; // rund 150 Mbit/s
            tx += 200'000;
            monitor_->onNdiInterfaceBytes(rx, tx);
        }
        ++frame;
    }
}

} // namespace st2110

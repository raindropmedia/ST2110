#pragma once

#include "core/Histogram.h"
#include "core/TimeSeries.h"

#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace st2110 {

// NDI kennt auf der Empfangsseite nur dekodierte Bilder und Ton (NDI SDK), keine Pakete. Die Auswertung
// stützt sich deshalb auf das, was das SDK liefert: Format, Ankunft der Bilder, Zeitcode und
// Sendezeitstempel, Zähler für verworfene Bilder, Warteschlangen und Verbindungen.
struct NdiVideoReport {
    uint32_t width = 0;
    uint32_t height = 0;
    char fourcc[5] = {0, 0, 0, 0, 0}; // "UYVY", "BGRA", "P216" …
    uint32_t rateNumerator = 0;
    uint32_t rateDenominator = 1;
    bool interlaced = false;
    int64_t timecode = 0;  // 100-ns-Einheiten (vom Sender vergeben oder synthetisiert)
    int64_t timestamp = 0; // Sendezeit nach der Uhr des Senders, 100-ns-Einheiten seit 1970; 0 = unbekannt
    uint64_t bytes = 0;    // Größe der dekodierten Bilddaten
};

struct NdiAudioReport {
    uint32_t sampleRate = 0;
    uint32_t channels = 0;
    uint32_t samples = 0; // je Kanal
    int64_t timecode = 0;
    int64_t timestamp = 0;
};

// Zähler und Warteschlangen des SDK-Empfängers (NDIlib_recv_get_performance, _get_queue,
// _get_no_connections).
struct NdiPerformance {
    uint64_t videoFrames = 0; // insgesamt empfangen
    uint64_t videoDropped = 0;
    uint64_t audioFrames = 0;
    uint64_t audioDropped = 0;
    int videoQueued = 0;
    int audioQueued = 0;
    int connections = 0;
};

class NdiAnalyzer {
  public:
    enum class Level { Ok, Warn, Fail };
    struct Note {
        Level level = Level::Ok;
        std::string text;
    };

    // Zeitfenster, in dem ein Fehler das Urteil beeinflusst
    static constexpr double kRecentSec = 10.0;
    // Bild ohne Nachfolger länger als so viele Bildperioden (mindestens 1 s) gilt als Stillstand
    static constexpr double kStallSec = 2.0;

    explicit NdiAnalyzer(std::string sourceName = {});

    // wallNs: lokale Uhr (UTC) in Nanosekunden seit 1970, für den Vergleich mit dem Sendezeitstempel
    std::optional<Note> addVideo(const NdiVideoReport& report, double nowSec, int64_t wallNs);
    std::optional<Note> addAudio(const NdiAudioReport& report, double nowSec, int64_t wallNs);
    std::optional<Note> addPerformance(const NdiPerformance& performance, double nowSec);
    // Zähler der Netzwerkschnittstelle des Rechners (Byte seit Start), etwa einmal je Sekunde
    void addInterfaceBytes(uint64_t rxBytes, uint64_t txBytes, double nowSec);
    void reset();

    Level verdict(double nowSec) const;
    bool hasFrames() const { return videoFrames_ > 0; }
    uint64_t frames() const { return videoFrames_; }
    const std::string& sourceName() const { return sourceName_; }

    nlohmann::json toJson(double nowSec, double windowSec, size_t maxPoints) const;

  private:
    struct Event {
        double at = -1e9;
    };
    bool recent(double at, double nowSec) const { return nowSec - at < kRecentSec; }
    void closeSecond(double nowSec);

    std::string sourceName_;

    // Format
    bool haveFormat_ = false;
    NdiVideoReport format_;
    uint64_t formatChanges_ = 0;
    double periodUs_ = 0;

    // Bilder
    uint64_t videoFrames_ = 0;
    uint64_t videoBytes_ = 0;
    double lastVideoAt_ = 0;
    bool haveLastVideo_ = false;
    Histogram intervalHist_;
    double intervalMinUs_ = 0;
    double intervalMaxUs_ = 0;
    double lastIntervalUs_ = 0;
    uint64_t intervalCount_ = 0;
    uint64_t lateFrames_ = 0;  // Abstand > 1,5 Bildperioden
    uint64_t burstFrames_ = 0; // Abstand < 0,5 Bildperioden
    double lastLateAt_ = -1e9;

    // Zeitcode
    bool haveTimecode_ = false;
    int64_t lastTimecode_ = 0;
    uint64_t timecodeJumps_ = 0;
    double lastTimecodeJumpAt_ = -1e9;

    // Sendezeitstempel gegen lokale Uhr
    uint64_t offsetCount_ = 0;
    double offsetMinUs_ = 0;
    double offsetMaxUs_ = 0;
    double lastOffsetUs_ = 0;
    double offsetSumUs_ = 0;
    Histogram jitterHist_; // Versatz über dem bisherigen Minimum (µs)

    // Ton
    uint64_t audioBlocks_ = 0;
    uint64_t audioSamples_ = 0;
    uint32_t audioRate_ = 0;
    uint32_t audioChannels_ = 0;
    bool haveAudioTc_ = false;
    int64_t nextAudioTc_ = 0;
    uint64_t audioGaps_ = 0;
    double lastAudioGapAt_ = -1e9;
    bool haveLastVideoTc_ = false;
    int64_t lastVideoTc_ = 0;
    uint64_t avCount_ = 0;
    double avLastMs_ = 0;
    double avMinMs_ = 0;
    double avMaxMs_ = 0;
    double avSumMs_ = 0;

    // SDK
    NdiPerformance perf_;
    bool havePerf_ = false;
    uint64_t prevVideoDropped_ = 0;
    uint64_t prevAudioDropped_ = 0;
    double lastDropAt_ = -1e9;
    int maxVideoQueue_ = 0;
    bool noConnection_ = false;

    // Sekundenraster
    double secondStart_ = -1;
    uint64_t secondFrames_ = 0;
    double lastFps_ = 0;
    uint64_t secondBytes_ = 0;
    double lastMbit_ = 0;
    double offsetSecondSum_ = 0;
    uint64_t offsetSecondCount_ = 0;
    bool haveInterface_ = false;
    uint64_t lastRx_ = 0;
    uint64_t lastTx_ = 0;
    double lastInterfaceAt_ = 0;
    double rxMbit_ = 0;
    double txMbit_ = 0;
    TimeSeries fpsSeries_{6000};
    TimeSeries intervalSeries_{6000}; // größter Abstand je Sekunde (µs)
    double secondMaxIntervalUs_ = 0;
    TimeSeries offsetSeries_{6000}; // mittlerer Versatz je Sekunde (µs)
    TimeSeries rxSeries_{6000};
    TimeSeries txSeries_{6000};
    TimeSeries queueSeries_{6000};

    std::string lastCause_;
};

} // namespace st2110

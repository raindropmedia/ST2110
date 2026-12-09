#pragma once

#include "core/AncAnalyzer.h"
#include "core/AudioPacketAnalyzer.h"
#include "core/HbrmtAnalyzer.h"
#include "core/JxsAnalyzer.h"
#include "core/LevelCheck.h"
#include "core/NdiAnalyzer.h"
#include "core/Options.h"
#include "core/Preview.h"
#include "core/PtpMonitor.h"
#include "core/ScopeMonitor.h"
#include "core/TimeSeries.h"
#include "core/TimingStats.h"
#include "core/VideoPacketAnalyzer.h"

#include <array>
#include <functional>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace st2110 {

enum class FrameStatus { Complete, Reconstructed, Corrupted, Dropped };

// Ein Bild aus MTL (notify_frame_ready) mit den Werten des Timing-Parsers je Pfad.
struct VideoFrameReport {
    FrameStatus status = FrameStatus::Complete;
    uint32_t rtpTimestamp = 0;
    uint32_t packetsTotal = 0;
    std::array<uint32_t, kPathCount> packetsPerPath{};
    std::array<std::optional<FrameTiming>, kPathCount> timing;
};

// Zähler je Pfad und Strom (aus den Sitzungsstatistiken von MTL, kumulativ).
struct PathCounters {
    uint64_t packets = 0;
    uint64_t bytes = 0;
    uint64_t lost = 0;
    uint64_t reordered = 0;
    uint64_t duplicates = 0;
    uint64_t errors = 0;
};

struct StreamCounters {
    std::array<PathCounters, kPathCount> paths{};
    uint64_t received = 0;    // nach Redundanz angenommen
    uint64_t lost = 0;        // Summe der Verluste je Pfad (vor Redundanz)
    uint64_t unrecovered = 0; // nach Redundanz verloren
    uint64_t redundant = 0;   // Duplikate durch ST 2022-7
    uint64_t wrongPayloadType = 0;
    uint64_t wrongSsrc = 0;
    uint64_t framesIncomplete = 0;
};

// Wertet einen Flow aus und liefert Zustände für die Web-Oberfläche und die JSON-Berichte.
// Threadsicher: alle öffentlichen Funktionen sperren einen Mutex des Flows (die Paketfunktionen laufen
// im Datenpfad von MTL und halten ihn nur kurz).
//
// Bildwerte: Kommen Bilder aus MTL (onVideoFrame), zählen deren Timing-Werte; die eigene
// Paketanalyse liefert dann nur Histogramme und Profile. Ohne MTL-Bilder (Demo) zählen die
// Werte der eigenen Analyse.
class FlowMonitor {
  public:
    using Clock = std::function<double()>; // Sekunden, monoton
    // Ereignis an den Hub: Flow-ID, Stufe ("info" | "warn" | "error"), Text.
    using EventSink = std::function<void(const std::string&, const std::string&, const std::string&)>;

    explicit FlowMonitor(FlowConfig config, EventSink sink = {}, Clock clock = {}, LevelLimits levels = {});

    const FlowConfig& config() const { return config_; }
    const std::string& id() const { return config_.id; }

    void onVideoPacket(Path path, uint32_t rtpTimestamp, uint64_t arrivalNs, int packetIndex,
                       bool hwTimestamp);
    void onVideoFrame(const VideoFrameReport& report);
    void setVideoPassCriteria(const PassCriteria& criteria);
    void setVideoPacketsPerFrame(int packets);

    void onAudioPacket(Path path, uint32_t rtpTimestamp, uint64_t arrivalNs, bool hwTimestamp);
    void onAudioPeriod(Path path, const AudioTiming& timing);

    // ST 2110-40: ein Bild mit seinen ANC-Paketen (MTL st40_rx, Frame-Ebene).
    void onAncFrame(const AncFrameReport& report);
    // ST 2022-6: ein RTP-Paket ab dem RTP-Header (MTL st20_rx im RTP-Passthrough).
    void onHbrmtPacket(const uint8_t* rtp, size_t size);
    // ST 2110-22 (JPEG XS): ein RTP-Paket ab dem RTP-Header mit Ankunftszeit (MTL st22_rx, Patch 0004).
    void onJxsPacket(const uint8_t* rtp, size_t size, uint64_t arrivalNs, bool hwTimestamp);

    // NDI (SDK-Empfänger): ein Bild, ein Tonblock, Zähler des Empfängers und Byte-Zähler der
    // Netzwerkschnittstelle. wallNs: lokale Uhr (UTC, ns seit 1970) für den Vergleich mit dem
    // Sendezeitstempel.
    void onNdiVideo(const NdiVideoReport& report, int64_t wallNs);
    void onNdiAudio(const NdiAudioReport& report, int64_t wallNs);
    void onNdiPerformance(const NdiPerformance& performance);
    void onNdiInterfaceBytes(uint64_t rxBytes, uint64_t txBytes);

    void setCounters(const StreamCounters& counters);
    void addEvent(const std::string& level, const std::string& text);
    void reset();

    // Kurzform für die Flow-Liste: Adressen, Format, Urteil und Datenrate je Pfad.
    nlohmann::json summary();
    // Vollständiger Zustand des Flows (Verläufe der letzten windowSec Sekunden).
    nlohmann::json snapshot(double windowSec = 60.0);
    // Werte seit dem letzten Aufruf (für JSON Lines) bzw. über die ganze Messung.
    nlohmann::json takeIntervalRecord();
    nlohmann::json summaryRecord();

    // true, wenn Ziel (und, falls angegeben, Quelle) zu einem Pfad des Flows passen.
    bool matches(const std::string& ip, uint16_t port) const;
    // Empfangene Bilder bzw. Ton-Zeiträume (Rückgabewert des Programms).
    uint64_t received() const;

    // Vorschau (eigene Sperren, unabhängig von den Messwerten). Zeitbasis: clockNow().
    VideoPreview& videoPreview() { return videoPreview_; }
    // Ob die Quelle für diesen Flow ein Vorschaubild liefern kann (JPEG XS: braucht den Decoder von
    // SVT-JPEG-XS); die Oberfläche zeigt sonst einen Hinweis.
    void setPreviewSupported(bool value) { previewSupported_ = value; }
    bool previewSupported() const { return previewSupported_; }
    AudioPreview& audioPreview() { return audioPreview_; }
    // Waveform, Vektorskop und Pegelprüfung (ADR 0013), ebenfalls mit eigener Sperre.
    ScopeMonitor& scope() { return scope_; }
    double clockNow() const { return clock_(); }

    // Dauerprüfung der Pegel nach EBU R 103 (ADR 0013, Schritt 5), nur Video und NDI mit Messbildern
    // (scope().supported()). Die Quelle fragt je Bild levelCheckStart(); bei true gibt sie das Bild an
    // MonitorHub::levelPool() und meldet das Ergebnis mit addLevelCheck, nimmt der Pool es nicht an,
    // mit levelCheckSkipped.
    bool levelCheckStart(double now);
    void addLevelCheck(const LevelStats& stats, double now);
    void levelCheckSkipped();

  private:
    struct VideoPath {
        TimingStats interval;
        TimingStats total;
        TimingStats second; // laufende Sekunde für Ereignisse
        double secondStart = -1;
        std::optional<Compliance> lastSecondVerdict;
        std::optional<FrameTiming> lastFrame;
        bool timeMismatch = false; // Zeitbasen von Sender und Empfänger weichen ab (Meldung nur beim Wechsel)
        TimeSeries cinstMax, vrxMin, vrxMax, fptUs, latencyUs, rtpOffset, iptMaxNs;
    };
    struct AudioPath {
        AudioStats interval;
        AudioStats total;
        std::optional<Compliance> lastVerdict;
        std::optional<AudioTiming> lastPeriod;
        TimeSeries dpvrMaxUs, dpvrMinUs, tsdfUs, iptMaxNs;
    };
    struct CounterState {
        StreamCounters current;  // seit dem letzten Zurücksetzen (raw minus baseline)
        StreamCounters raw;      // Zählerstand von MTL
        StreamCounters baseline; // Zählerstand von MTL beim letzten Zurücksetzen
        StreamCounters lastInterval;
        StreamCounters rateBase;
        double rateTime = 0;
        std::array<double, kPathCount> pps{};
        std::array<double, kPathCount> bps{};
        bool ratesValid = false;
        bool any = false;
    };

    // Kopie aller Werte für snapshot(): wird unter der Sperre gefüllt, JSON entsteht danach ohne Sperre,
    // damit der Datenpfad von MTL nicht auf die Web-Oberfläche wartet.
    struct SnapshotData {
        double t = 0;
        std::array<VideoPath, kPathCount> video;
        std::array<AudioPath, kPathCount> audio;
        std::optional<PassCriteria> videoPass;
        std::optional<VideoTimingParams> videoParams;
        bool hasVideoAnalyzer = false;
        bool hasAudioAnalyzer = false;
        std::array<VideoPacketAnalyzer::Histograms, kPathCount> videoHist;
        std::array<PacketProfile, kPathCount> profileLast;
        std::array<PacketProfile, kPathCount> profileWorst;
        std::array<AudioPacketAnalyzer::Histograms, kPathCount> audioHist;
        AudioPassCriteria audioPass;
        bool mtlVideoFrames = false;
        bool mtlAudioPeriods = false;
        FrameCounters frames;
        uint64_t videoPackets = 0;
        uint64_t videoSwPackets = 0;
        uint64_t audioPackets = 0;
        uint64_t audioSwPackets = 0;
        PathSkew skew;
        TimeSeries skewSeries;
        CounterState counters;
        std::optional<AncAnalyzer> anc;
        std::optional<HbrmtAnalyzer> hbrmt;
        std::optional<JxsAnalyzer> jxs;
        std::optional<NdiAnalyzer> ndi;
        double ancNow = 0;
        nlohmann::json levelCheck;
    };

    double now() const { return clock_(); }
    void addEventLocked(const std::string& level, const std::string& text);
    void recordVideoFrame(Path path, const FrameTiming& timing);
    void recordAudioPeriod(Path path, const AudioTiming& timing);
    nlohmann::json videoSnapshot(const SnapshotData& d, double windowSec) const;
    nlohmann::json audioSnapshot(const SnapshotData& d, double windowSec) const;
    nlohmann::json ancSnapshot(const SnapshotData& d, double windowSec) const;
    nlohmann::json hbrmtSnapshot(const SnapshotData& d, double windowSec) const;
    nlohmann::json jxsSnapshot(const SnapshotData& d, double windowSec) const;
    nlohmann::json ndiSnapshot(const SnapshotData& d, double windowSec) const;
    nlohmann::json countersJson(const StreamCounters& counters) const;
    bool levelCheckApplies() const { return (config_.video || config_.ndi) && scope_.supported(); }
    nlohmann::json countersDelta(const StreamCounters& now, const StreamCounters& before) const;
    nlohmann::json profileToJson(const PacketProfile& profile) const;
    nlohmann::json ratesJson(const CounterState& counters) const;
    std::optional<Compliance> verdictLocked(Path path) const;

    FlowConfig config_;
    EventSink sink_;
    Clock clock_;
    double startSec_;
    mutable std::mutex mutex_;

    std::unique_ptr<VideoPacketAnalyzer> videoAnalyzer_;
    std::optional<PassCriteria> mtlVideoPass_;
    bool mtlVideoFrames_ = false;
    std::array<VideoPath, kPathCount> video_;
    FrameCounters framesInterval_;
    FrameCounters framesTotal_;
    PathSkew videoSkew_;
    uint64_t videoPackets_ = 0;
    uint64_t videoSwPackets_ = 0;

    std::unique_ptr<AudioPacketAnalyzer> audioAnalyzer_;
    bool mtlAudioPeriods_ = false;
    std::array<AudioPath, kPathCount> audio_;
    uint64_t audioPackets_ = 0;
    uint64_t audioSwPackets_ = 0;

    std::unique_ptr<HbrmtAnalyzer> hbrmtAnalyzer_;
    std::unique_ptr<JxsAnalyzer> jxsAnalyzer_;
    std::unique_ptr<NdiAnalyzer> ndiAnalyzer_;
    std::unique_ptr<AncAnalyzer> ancAnalyzer_;
    std::optional<AncAnalyzer::Level> ancLastLevel_;

    CounterState counters_;
    LevelTracker levels_;

    VideoPreview videoPreview_;
    std::atomic<bool> previewSupported_{false};
    AudioPreview audioPreview_;
    ScopeMonitor scope_;
};

nlohmann::json flowAddressToJson(const FlowAddress& address);

} // namespace st2110

#pragma once

#include "core/VideoScope.h"

#include <array>
#include <cstdint>
#include <deque>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace st2110 {

// Dauerprüfung der Pegel nach EBU R 103 (ADR 0013, Schritt 5): Urteil je Bild aus den Rohwerten der
// Pegelprüfung (LevelStats) und Verlauf je Flow mit Ereignissen.
struct LevelLimits {
    bool enabled = true;
    double fps = 0; // höchste Prüfrate je Flow in Bildern/s; 0 = jedes Bild (soweit Threads frei sind)
    unsigned threads = 2;        // Arbeitsthreads für alle Flows zusammen
    double areaPct = 1.0;        // Gamut und Y': verletzt, wenn die Fehlerfläche diesen Anteil übersteigt
    double minDurationSec = 2.0; // so lange Verletzung bzw. Ruhe, bis ein Ereignis beginnt bzw. endet
};

enum class LevelCheckKind { Gamut, Luma, Reserved };
constexpr size_t kLevelCheckKinds = 3;

// Urteil über ein Bild: Gamut und Y' über die Fläche (R 103: mehr als areaPct der aktiven Bildfläche),
// Sperrwerte ab einem Bildpunkt.
struct LevelFrameVerdict {
    double gamutAreaPct = 0;
    double lumaAreaPct = 0;
    uint64_t reservedCodes = 0;
    std::array<bool, kLevelCheckKinds> violated{};
};
LevelFrameVerdict judgeLevels(const LevelStats& stats, const LevelLimits& limits);

struct LevelEvent {
    std::string level; // "info" | "warn" | "error"
    std::string text;
};

// Verlauf der Prüfungen eines Flows. Gamut und Y' gelten als verletzt, wenn alle geprüften Bilder über
// minDurationSec verletzt sind; Sperrwerte sofort. Ein Zustand endet nach minDurationSec ohne Verletzung.
// Nicht threadsicher (FlowMonitor sperrt).
class LevelTracker {
  public:
    explicit LevelTracker(LevelLimits limits = {});

    const LevelLimits& limits() const { return limits_; }
    // Prüfung beginnen: true, wenn die Rate (limits.fps) sie zulässt; merkt sich den Zeitpunkt.
    bool start(double now);
    // Ergebnis eines geprüften Bildes; liefert die Ereignisse, die dadurch beginnen oder enden.
    std::vector<LevelEvent> add(const LevelStats& stats, double now);
    // Bild nicht geprüft (alle Arbeitsthreads belegt).
    void skipped();
    // Summen zurücksetzen; laufende Zustände bleiben.
    void reset();

    bool active(LevelCheckKind kind) const { return states_[static_cast<size_t>(kind)].active; }
    // Zustand für Snapshot und Gesamtbericht.
    // "passed", "failed" (eine Prüfung aktiv) oder null (noch kein Bild geprüft)
    nlohmann::json verdict() const;
    nlohmann::json toJson(double now) const;
    // Werte seit dem letzten Aufruf (JSON Lines).
    nlohmann::json takeInterval();

  private:
    struct State {
        bool active = false;
        double since = -1;         // erste Verletzung (inaktiv) bzw. erstes Bild ohne Verletzung (aktiv)
        double lastViolation = -1; // Zeitpunkt der letzten Verletzung
        double episodeMax = 0;     // größte Fläche (bzw. Sperrwerte) im laufenden Zustand
    };
    struct Counters {
        uint64_t checked = 0;
        uint64_t skipped = 0;
        std::array<uint64_t, kLevelCheckKinds> frames{}; // Bilder mit Verletzung
        double maxGamutAreaPct = 0;
        double maxLumaAreaPct = 0;
        uint64_t maxReservedCodes = 0;
    };

    void count(Counters& c, const LevelFrameVerdict& v) const;
    nlohmann::json countersJson(const Counters& c) const;

    LevelLimits limits_;
    double lastStart_ = -1e300;
    std::array<State, kLevelCheckKinds> states_{};
    Counters total_;
    Counters interval_;
    std::deque<double> recent_; // Zeitpunkte der Prüfungen der letzten 2 s (Rate)
    bool hasLast_ = false;
    LevelStats lastStats_;
    LevelFrameVerdict last_;
    double lastTime_ = 0;
    double firstTime_ = 0;
};

} // namespace st2110

#pragma once

#include "core/Colorimetry.h"
#include "core/VideoScope.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

namespace st2110 {

// "luma", "ycbcrParade", "rgbParade", "rgbOverlay", "vector"
const char* scopeViewName(ScopeView view);
std::optional<ScopeView> parseScopeView(const std::string& text);

// Gewünschte Messbilder: mehrere Darstellungen aus derselben Auswertung (z. B. Waveform und Vektorskop
// nebeneinander). Die zuletzt angeforderten Einstellungen gelten.
struct ScopeSettings {
    std::vector<ScopeView> views{ScopeView::Luma, ScopeView::Vector};
    int line = -1;          // Zeile des Speichers (-1 = alle)
    int gain = 1;           // Vektorskop ×1 oder ×5
    double fps = 5;         // Auswertungen je Sekunde
    uint32_t columns = 960; // Spalten der Waveform
    uint32_t rows = 512;    // Zeilen der Waveform-Darstellung
};

// Ergebnis einer Auswertung: Intensitätsbilder je Darstellung, Pegelprüfung, benutzte Farbangaben.
struct ScopeSnapshot {
    struct View {
        ScopeView view = ScopeView::Luma;
        ScopeImage image;
    };
    std::vector<View> views;
    LevelStats levels;
    ColorInfo color;
    Colorimetry matrix = Colorimetry::Bt709;
    bool matrixFallback = false;
    uint32_t frameWidth = 0;
    uint32_t frameHeight = 0;
    int line = -1;
    int gain = 1;
    uint64_t sequence = 0; // 0 = noch keine Auswertung
    double timeSec = 0;
};

// Beschreibung für die Oberfläche (ohne Bilddaten): Größen, Lage der Bilder im Antwortkörper, Farbangaben,
// Pegelprüfung (Zähler und Anteile in ppm).
nlohmann::json scopeInfoJson(const ScopeSnapshot& snapshot);

// Waveform und Vektorskop eines Flows (ADR 0013). Threadsicher, eigener Mutex. Wie die Vorschau nur auf
// Anforderung: Die Quelle fragt due() und gibt dann ein Bild an process().
class ScopeMonitor {
  public:
    static constexpr double kKeepAliveSec = 3.0;
    static constexpr double kMaxFps = 10.0;
    static constexpr double kClaimTimeoutSec = 1.0;

    void request(double nowSec, const ScopeSettings& settings);
    ScopeSettings settings() const;
    bool due(double nowSec) const;
    // Wie due(), reserviert die Auswertung aber für ein Bild, das noch im Pool wartet: Bis process() oder
    // cancelClaim() (höchstens kClaimTimeoutSec) ist keine weitere fällig.
    bool claim(double nowSec);
    void cancelClaim();
    // Wertet das Bild mit den aktuellen Einstellungen aus (außerhalb der Sperre) und legt das Ergebnis ab;
    // levels erhält die Pegelzähler derselben Auswertung (für die Dauerprüfung). false bei ungültigem Bild.
    bool process(const ScopeFrame& frame, const ColorInfo& color, double nowSec,
                 LevelStats* levels = nullptr);
    ScopeSnapshot latest() const;
    // Long Polling wie VideoPreview::waitNewer.
    ScopeSnapshot waitNewer(uint64_t afterSequence, double timeoutSec) const;

    // Ob die Quelle für diesen Flow Bilder auswerten kann (sonst zeigt die Oberfläche einen Hinweis).
    void setSupported(bool value) { supported_ = value; }
    bool supported() const { return supported_; }

  private:
    bool dueLocked(double nowSec) const;

    mutable std::mutex mutex_;
    mutable std::condition_variable newResult_;
    double requestedAt_ = -1e9;
    double lastPut_ = -1e9;
    bool claimed_ = false;
    double claimedAt_ = -1e9;
    uint64_t sequence_ = 0;
    ScopeSettings settings_;
    ScopeSnapshot snapshot_;
    std::atomic<bool> supported_{false};
};

} // namespace st2110

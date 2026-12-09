#pragma once

#include "core/FlowMonitor.h"
#include "core/LevelCheckPool.h"
#include "core/VideoScope.h"

#include <functional>
#include <memory>

namespace st2110 {

// Gibt die Pegelprüfung eines Bildes an den Pool (ADR 0013, Schritt 5). work erzeugt das Bild im Thread
// des Pools und füllt die Zähler; die Aufgabe hält Monitor und Daten selbst (shared_ptr), damit sie die
// Quelle überleben darf. Ist kein Thread frei, zählt das Bild als ausgelassen.
inline void submitLevelCheck(LevelCheckPool& pool, const std::shared_ptr<FlowMonitor>& monitor, double now,
                             std::function<bool(LevelStats&)> work) {
    if (!monitor->levelCheckStart(now)) {
        return;
    }
    const bool accepted = pool.tryRun(monitor->id(), [monitor, now, work = std::move(work)] {
        LevelStats stats;
        if (work(stats)) {
            monitor->addLevelCheck(stats, now);
        }
    });
    if (!accepted) {
        monitor->levelCheckSkipped();
    }
}

// Nur die Pegelzähler eines Bildes (ohne Waveform und Vektorskop).
inline bool countLevels(const ScopeFrame& frame, const ColorInfo& color, LevelStats& stats) {
    ScopeRequest request;
    request.components = 0;
    ScopeResult result;
    if (!analyzeScope(frame, color, request, result)) {
        return false;
    }
    stats = result.levels;
    return true;
}

} // namespace st2110

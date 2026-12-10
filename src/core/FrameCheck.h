#pragma once

#include "core/Colorimetry.h"
#include "core/FlowMonitor.h"
#include "core/LevelCheckPool.h"
#include "core/VideoScope.h"

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace st2110 {

// Prüfaufgaben eines Empfängers (ADR 0013, Schritt 6). Begrenzt die Rahmen, die gleichzeitig noch nicht an
// die Quelle zurückgegeben sind (MTL hat nur wenige Puffer je Sitzung), und zählt die laufenden Aufgaben.
// Vor dem Freigeben des Empfängers close() und drain(): Danach gibt keine Aufgabe mehr einen Rahmen zurück.
class FrameCheckGate {
  public:
    explicit FrameCheckGate(unsigned maxHeld = 0) : maxHeld_(maxHeld) {} // 0: ohne Begrenzung

    // Neue Aufgabe; hold: sie hält einen Rahmen der Quelle bis release(). false nach close() oder wenn
    // schon maxHeld Rahmen gehalten werden.
    bool enter(bool hold);
    void released(); // Rahmen zurückgegeben
    void leave();    // Aufgabe beendet
    void close();
    void drain(); // wartet, bis keine Aufgabe mehr läuft

    unsigned running() const;
    unsigned held() const;

  private:
    mutable std::mutex mutex_;
    std::condition_variable idle_;
    const unsigned maxHeld_;
    unsigned running_ = 0;
    unsigned held_ = 0;
    bool closed_ = false;
};

// Ein empfangenes Bild für die Prüfung.
struct FrameCheckSource {
    // Kopiert das Bild nach buffer und beschreibt die Kopie in frame (frame.data zeigt in buffer); false
    // bei ungültigem Bild.
    std::function<bool(std::vector<uint8_t>& buffer, ScopeFrame& frame)> copy;
    // Gibt das Original an die Quelle zurück (MTL-Rahmen). Läuft im Pool direkt nach copy, auch wenn copy
    // scheitert oder eine Ausnahme wirft.
    std::function<void()> release;
    // true: copy läuft sofort im Thread des Aufrufers und nur, wenn der Pool die Aufgabe voraussichtlich
    // annimmt (NDI: das SDK sagt nicht, ob ein Bild auf einem anderen Thread freigegeben werden darf);
    // release bleibt dann ungenutzt, der Aufrufer gibt das Bild selbst zurück.
    bool copyInCaller = false;
};

enum class FrameCheckResult {
    NotNeeded, // weder Dauerprüfung noch Messbild fällig: Bild zurückgeben
    Skipped,   // fällig, aber kein Thread frei (gezählt): Bild zurückgeben
    Submitted, // im Pool; ohne copyInCaller gibt die Aufgabe das Bild über release zurück
};

// Entscheidet für ein Bild, ob die Dauerprüfung (FlowMonitor::levelCheckStart) oder ein Messbild
// (ScopeMonitor::claim) fällig ist, und gibt es dann an den Pool. Ein fälliges Messbild liefert zugleich die
// Pegelzähler der Dauerprüfung. Blockiert nicht (für Rückrufe im Datenpfad); gate darf leer sein.
FrameCheckResult submitFrameCheck(LevelCheckPool& pool, const std::shared_ptr<FrameCheckGate>& gate,
                                  const std::shared_ptr<FlowMonitor>& monitor, double now,
                                  const ColorInfo& color, FrameCheckSource source);

// Nur die Pegelzähler eines Bildes (ohne Waveform und Vektorskop).
bool countLevels(const ScopeFrame& frame, const ColorInfo& color, LevelStats& stats);

// RFC 4175 (YCbCr 4:2:2 10 Bit) mit lückenlosen Zeilen: kopiert so viele ganze Zeilen, wie bytes enthält
// (höchstens height; bei Zeilensprung ein Halbbild).
bool copyRfc4175Frame(const void* data, size_t bytes, uint32_t width, uint32_t height,
                      std::vector<uint8_t>& buffer, ScopeFrame& frame);

// NDI-Bild nach FourCC („UYVY“, „UYVA“: nur der UYVY-Teil, „BGRA“, „BGRX“); false bei anderen Formaten.
bool copyNdiFrame(const char* fourcc, const void* data, size_t stride, uint32_t width, uint32_t height,
                  std::vector<uint8_t>& buffer, ScopeFrame& frame);

} // namespace st2110

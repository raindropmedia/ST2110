#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace st2110 {

// Testbilder des Testsenders. Bars75 ist das bisherige Bild (Farbbalken 75 %, Grautreppe, laufendes Quadrat,
// Sekunden-Blitz; erzeugen die Generatoren in TestSignal.h selbst), alle anderen entstehen Zeile für Zeile
// aus patternRow() bzw. (Bildzähler) aus zusätzlichen Rechtecken.
enum class TestPattern {
    Bars75,
    Bars100,
    Black,
    White,
    Gray,
    Ramp,
    Checker,
    Pathological,
    Counter,
    ZonePlate,
    Noise
};

struct TestPatternInfo {
    TestPattern id;
    const char* key;   // Schlüssel in --tx-video …,pattern=<key> und in der API
    const char* name;  // Anzeige in der Oberfläche
    const char* usage; // Anwendungsfall (Hinweis beim Überfahren des Eintrags)
};

// Alle Muster in der Reihenfolge der Auswahl.
const std::vector<TestPatternInfo>& testPatterns();
const TestPatternInfo& testPatternInfo(TestPattern pattern);
const char* testPatternKey(TestPattern pattern);
std::optional<TestPattern> parseTestPattern(const std::string& key);
// Schlüssel aller Muster, getrennt durch " | " (für Fehlermeldungen und Hilfe)
std::string testPatternKeys();

// Ein Bildpunkt in RGB mit 16 Bit je Komponente (voller Bereich). Nur so entsteht bei 10 und 12 Bit eine
// Rampe mit allen Stufen; bei 8 Bit RGB-Eingang gäbe es nur 256.
struct Rgb16 {
    uint16_t r = 0;
    uint16_t g = 0;
    uint16_t b = 0;
};

// Schreibt die Zeile y (0 … height−1) des Musters nach row (width Bildpunkte). Gleiche Eingabe, gleiche Zeile
// (Rauschen ist deterministisch). Bars75 und Counter liefern hier nur den Untergrund (Bars75: schwarz, weil
// die Generatoren dieses Muster selbst zeichnen).
void patternRow(TestPattern pattern, uint32_t width, uint32_t height, uint32_t y, Rgb16* row);

// Farben der Rechtecke, die je Bild über den Untergrund gezeichnet werden.
enum class OverlayColor { Black, White, Box };

struct OverlayRect {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t w = 0;
    uint32_t h = 0;
    OverlayColor color = OverlayColor::White;
};

// Rechtecke des Bildzählers für Bild index: 32 Bit binär in einer Zeile oben (höchstwertiges Bit links, weiß
// = 1), darunter der Wert als achtstellige Zahl in Siebensegmentziffern und unten ein laufendes Quadrat
// (timeSec). Alle Kanten liegen auf dem Raster gridX × gridY (Pixelgruppe bzw. Blockzeile des Formats), damit
// die Generatoren ganze Pixelgruppen überschreiben können. Rechtecke außerhalb des Bildes entfallen, die
// übrigen sind auf das Bild beschnitten. Der Wert wird modulo 10^8 angezeigt, binär sind es die unteren 32
// Bit.
void counterOverlay(std::vector<OverlayRect>& out, uint32_t width, uint32_t height, uint64_t index,
                    double timeSec, uint32_t gridX, uint32_t gridY);

// Liest den Zählerstand aus den binären Feldern zurück (zum Prüfen): bitIsSet(x, y) fragt einen Bildpunkt ab
// (true = hell). Liefert die unteren 32 Bit des Zählers.
uint32_t counterBitsFromProbe(uint32_t width, uint32_t height, uint32_t gridX, uint32_t gridY,
                              const std::function<bool(uint32_t x, uint32_t y)>& bitIsSet);

} // namespace st2110

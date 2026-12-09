#pragma once

#include "core/Colorimetry.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace st2110 {

// Waveform, Vektorskop und Pegelprüfung aus den Originalwerten eines Bildes (ADR 0013). Ausgewertet werden
// alle Bildpunkte ohne Auslassen; die Umrechnung zwischen Y'CbCr und R'G'B' folgt den Farbangaben (Matrix aus
// colorimetry, Skalierung aus RANGE).
//
// Darstellungsbereich: Alle Komponenten werden auf eine gemeinsame Skala gebracht, die 10-Bit-Codes im
// begrenzten Bereich entspricht (Y'/R'/G'/B': 0 % = 64, 100 % = 940; Cb/Cr: 0 = 512, ±0,5 = 64/960). Signale
// im vollen Bereich und andere Bittiefen erscheinen dadurch auf demselben Raster; die Pegelprüfung rechnet
// dagegen mit den Codes in der Tiefe des Flows.

// Aufbau des Bildspeichers.
enum class ScopeLayout {
    Rfc4175Ycbcr422_10, // ST 2110-20 4:2:2 10 Bit: je 2 Bildpunkte 5 Byte Cb Y0 Cr Y1, Big Endian
    PlanarYcbcr422,     // drei Ebenen mit 16-Bit-Wörtern (Wert in den unteren Bits), Cb/Cr halbe Breite
    PlanarYcbcr444,     // drei Ebenen, volle Breite
    PlanarRgb,          // drei Ebenen R, G, B (Reihenfolge wie convertPlanarToRgb)
    Uyvy8,              // NDI: Cb Y0 Cr Y1, 8 Bit
    Bgra8,              // NDI: B G R A, 8 Bit
};

struct ScopeFrame {
    ScopeLayout layout = ScopeLayout::Rfc4175Ycbcr422_10;
    uint32_t width = 0;
    uint32_t height = 0;           // Zeilen im Speicher (bei Halbbildern die Zeilen des Halbbildes)
    int depth = 10;                // nur bei planaren Ebenen von Bedeutung (8 … 16)
    const uint8_t* data = nullptr; // RFC 4175, UYVY, BGRA
    size_t stride = 0;             // Byte je Zeile (0 = ohne Füllbytes)
    const uint16_t* planes[3] = {nullptr, nullptr, nullptr};
};

// Komponenten, die eine Auswertung sammelt (Bitmaske).
enum ScopeComponent : unsigned {
    kScopeY = 1u << 0,
    kScopeCb = 1u << 1,
    kScopeCr = 1u << 2,
    kScopeR = 1u << 3,
    kScopeG = 1u << 4,
    kScopeB = 1u << 5,
    kScopeVector = 1u << 6,
};

struct ScopeRequest {
    unsigned components = kScopeY | kScopeVector;
    uint32_t columns = 960; // Spalten der Waveform (höchstens die Bildbreite)
    int line = -1;          // nur diese Zeile des Speichers für Waveform und Vektorskop (-1 = alle)
    int vectorGain = 1;     // Verstärkung des Vektorskops (1 oder 5)
};

// Zähler der Pegelprüfung (über alle Bildpunkte, unabhängig von der Zeilenwahl). Ein Bildpunkt zählt je
// Prüfung höchstens einmal; bei 4:2:2 gehört das Chromapaar zu beiden Bildpunkten.
struct LevelStats {
    uint64_t pixels = 0;
    uint64_t lumaOutside = 0;   // Y'CbCr NARROW: Y' außerhalb 16 … 235 (8 Bit; höhere Tiefe skaliert)
    uint64_t chromaOutside = 0; // Y'CbCr NARROW: Cb oder Cr außerhalb 16 … 240
    uint64_t rgbOutside = 0;    // R'G'B' NARROW: eine Komponente außerhalb 16 … 235
    uint64_t reservedCodes =
        0; // NARROW/FULLPROTECT: Sperrwerte (8 Bit 0 und 255, 10 Bit 0 … 3 und 1020 … 1023)
    uint64_t gamutErrors = 0; // EBU R 103 v3: R', G' oder B' außerhalb 20 … 984 (10 Bit, ≈ −5 … 105 %)
    uint64_t lumaR103Errors = 0; // EBU R 103 v3: Y' außerhalb 20 … 984 (10 Bit, ≈ −5 … 105 %)
    double lumaMinPct = 0;       // kleinster und größter Y'-Wert in %
    double lumaMaxPct = 0;
};

struct ScopeResult {
    static constexpr uint32_t kLevels = 1024;    // Pegelstufen der Waveform (Darstellungsbereich)
    static constexpr uint32_t kVectorSize = 512; // Kantenlänge des Vektorskops

    uint32_t columns = 0;
    unsigned components = 0;
    int vectorGain = 1;
    Colorimetry matrix = Colorimetry::Bt709; // benutzte Matrix (BT.601, BT.709 oder BT.2020)
    bool matrixFallback = false;             // Farbraum ohne eigene Matrix: BT.709 benutzt
    SignalRange range = SignalRange::Narrow;
    // Waveform je Komponente (Y, Cb, Cr, R, G, B): Zähler [Pegel × columns + Spalte], Pegel 0 unten; leer,
    // wenn nicht angefordert. Zähler sättigen bei 65535.
    std::array<std::vector<uint16_t>, 6> wave;
    // Vektorskop [Zeile × kVectorSize + Spalte]: Cb nach rechts, Cr nach oben (Zeile 0 oben).
    std::vector<uint32_t> vector;
    LevelStats levels;
};

// Wertet ein Bild aus; false bei ungültigen Angaben (Größe, Zeiger, Tiefe).
bool analyzeScope(const ScopeFrame& frame, const ColorInfo& color, const ScopeRequest& request,
                  ScopeResult& out);

// Darstellung für die Oberfläche.
enum class ScopeView { Luma, YcbcrParade, RgbParade, RgbOverlay, Vector };

// Komponenten, die eine Darstellung braucht.
unsigned scopeComponents(ScopeView view);

// Intensitätsbild mit 8 Bit, logarithmisch skaliert (einzelne Bildpunkte bleiben sichtbar). Waveform: Breite
// = Spalten (Paraden: drei Abschnitte mit je einem Drittel der Spalten), Höhe = rows, Zeile 0 = höchster
// Pegel; RgbOverlay mit drei Kanälen (R, G, B), sonst einer. Vektorskop: kVectorSize × kVectorSize, ein
// Kanal.
struct ScopeImage {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t channels = 1;
    std::vector<uint8_t> data;
};
ScopeImage renderScope(const ScopeResult& result, ScopeView view, uint32_t rows = 512);

// Farbangaben eines NDI-Bildes nach der Dokumentation des SDK: Y'CbCr bis 720 × 576 BT.601, bis 1920 × 1080
// BT.709, darüber BT.2020, jeweils SDR. UYVY im begrenzten Bereich (angenommen), BGRA im vollen Bereich.
ColorInfo ndiColorInfo(uint32_t width, uint32_t height, bool bgra);

} // namespace st2110

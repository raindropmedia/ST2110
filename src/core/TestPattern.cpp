#include "core/TestPattern.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace st2110 {
namespace {

constexpr uint16_t kFull = 65535;

const std::vector<TestPatternInfo> kPatterns = {
    {TestPattern::Bars75, "bars75", "Farbbalken 75 % mit Quadrat und Blitz",
     "Standardbild für die Sichtprüfung: 75-%-Balken (Farbtreue und Reihenfolge der Farben), Grautreppe "
     "(Pegel), ein laufendes Quadrat (Bewegung, Bildfolge, Ruckeln) und ein Blitz am Anfang jeder Sekunde "
     "(Laufzeit- und Latenzmessung mit Kamera oder Photodiode)."},
    {TestPattern::Bars100, "bars100", "Farbbalken 100 %",
     "Pegel und Farbtreue: volle Aussteuerung aller Primär- und Sekundärfarben plus Schwarz. Zeigt "
     "Begrenzung "
     "(Clipping) in Wandlern und Encodern, vertauschte Farbkanäle (Rot/Blau) und falsche Farbmatrix."},
    {TestPattern::Black, "black", "Schwarz (Vollfläche)",
     "Ruhezustand: kleinste Datenrate bei komprimierten Strömen (JPEG XS), Prüfung des Schwarzwerts "
     "(Y = 64 bei 10 Bit), Rauschen oder Aufhellung im Empfangsweg und Test auf „totes“ Bild ohne "
     "Inhalt."},
    {TestPattern::White, "white", "Weiß (Vollfläche)",
     "Prüfung des Spitzenwerts (Y = 940 bei 10 Bit) und der Begrenzung; Ausleuchtung und Gleichmäßigkeit "
     "eines Monitors; Gegenstück zu Schwarz bei Umschaltungen."},
    {TestPattern::Gray, "gray", "Mittelgrau 50 % (Vollfläche)",
     "Neutrale Fläche für Farbstich und Gleichmäßigkeit von Monitoren und Wandlern (Cb = Cr = 512 bei 10 "
     "Bit) und als Bezugsfläche für Kompressions- und Rauschmessungen."},
    {TestPattern::Ramp, "ramp", "Rampe (Grau, Rot, Grün, Blau)",
     "Bittiefe und Bänderbildung: je ein waagerechter Verlauf von 0 bis 100 % in Grau, Rot, Grün und Blau "
     "mit allen Stufen der gewählten Tiefe. Zeigt Abschneiden auf 8 Bit (sichtbare Stufen), "
     "Kanalvertauschung "
     "(falsche Reihenfolge der Bänder) und Kompressionsartefakte in glatten Verläufen."},
    {TestPattern::Checker, "checker", "Schachbrett mit Chroma-Gitter",
     "Geometrie, Abtastung und Chroma: großes Schwarz-Weiß-Schachbrett mit rotem Rand (Bildausschnitt, "
     "Verschiebung, Skalierung) und in der Mitte ein Rot-Grün-Gitter im Bildpunktabstand, an dem sich die "
     "Chroma-Abtastung (4:2:2 gegen 4:2:0 gegen 4:4:4) und Farbunschärfe erkennen lassen."},
    {TestPattern::Pathological, "pathological", "Pathologisch (Extremwerte, angenähert)",
     "Belastungstest für Pixelpackung und Encoder: Bildpunkt-Wechsel zwischen Schwarz und Weiß (höchste "
     "Ortsfrequenz), Wechsel zwischen Magenta und Grün (größter Farbsprung je Pixelgruppe) und Einzelpunkte "
     "auf Schwarz. Angenähert: das SDI-Prüffeld nach SMPTE RP 178 braucht Rohwerte der Komponenten, die hier "
     "über RGB nur nachgebildet sind."},
    {TestPattern::Counter, "counter", "Bildzähler",
     "Bildfolge und Verluste: Zähler als 32-Bit-Binärfeld (maschinell auswertbar) und als achtstellige Zahl, "
     "dazu ein laufendes Quadrat. Fehlende, doppelte oder vertauschte Bilder sowie Standbilder zeigen sich "
     "direkt im Zählerstand; mit zwei Empfängern (ST 2022-7) lässt sich der Versatz in Bildern ablesen. Bei "
     "Zeilensprung zählt jedes Halbbild."},
    {TestPattern::ZonePlate, "zoneplate", "Zonenplatte",
     "Auflösung und Aliasing: kreisförmiges Muster mit nach außen steigender Ortsfrequenz bis zur "
     "Nyquist-Grenze. Zeigt Tiefpass- und Skalierfehler, Moiré und den Frequenzgang von Encodern; als "
     "feinstrukturiertes Bild treibt es zugleich die Datenrate bei JPEG XS hoch."},
    {TestPattern::Noise, "noise", "Rauschen",
     "Ungünstigster Fall für Kompression: gleichverteiltes Rauschen in allen Komponenten, erzeugt höchste "
     "Datenrate und stärkste Verluste bei JPEG XS und anderen Encodern (Prüfung der Bitratenreserve), "
     "unkomprimiert ohne Besonderheit. Das Bild ist deterministisch und wiederholt sich je Bild."},
};

uint16_t scale16(uint64_t v, uint64_t max) {
    return static_cast<uint16_t>(max == 0 ? 0 : (v * kFull + max / 2) / max);
}

Rgb16 gray(uint16_t v) {
    return Rgb16{v, v, v};
}

// 100-%-Balken: Weiß, Gelb, Cyan, Grün, Magenta, Rot, Blau, Schwarz
constexpr uint16_t kBars100[8][3] = {{kFull, kFull, kFull}, {kFull, kFull, 0}, {0, kFull, kFull},
                                     {0, kFull, 0},         {kFull, 0, kFull}, {kFull, 0, 0},
                                     {0, 0, kFull},         {0, 0, 0}};

} // namespace

const std::vector<TestPatternInfo>& testPatterns() {
    return kPatterns;
}

const TestPatternInfo& testPatternInfo(TestPattern pattern) {
    for (const auto& p : kPatterns) {
        if (p.id == pattern) {
            return p;
        }
    }
    return kPatterns.front();
}

const char* testPatternKey(TestPattern pattern) {
    return testPatternInfo(pattern).key;
}

std::optional<TestPattern> parseTestPattern(const std::string& key) {
    std::string lower = key;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    for (const auto& p : kPatterns) {
        if (lower == p.key) {
            return p.id;
        }
    }
    return std::nullopt;
}

std::string testPatternKeys() {
    std::string out;
    for (const auto& p : kPatterns) {
        out += out.empty() ? "" : " | ";
        out += p.key;
    }
    return out;
}

void patternRow(TestPattern pattern, uint32_t width, uint32_t height, uint32_t y, Rgb16* row) {
    switch (pattern) {
    case TestPattern::Bars75:
        std::fill_n(row, width, Rgb16{});
        break;
    case TestPattern::Bars100:
        for (uint32_t x = 0; x < width; ++x) {
            const auto& c = kBars100[static_cast<uint64_t>(x) * 8 / width];
            row[x] = Rgb16{c[0], c[1], c[2]};
        }
        break;
    case TestPattern::Black:
        std::fill_n(row, width, Rgb16{});
        break;
    case TestPattern::White:
        std::fill_n(row, width, gray(kFull));
        break;
    case TestPattern::Gray:
        std::fill_n(row, width, gray(32768));
        break;
    case TestPattern::Ramp: {
        // vier Bänder übereinander: Grau, Rot, Grün, Blau
        const uint32_t band =
            std::min<uint32_t>(3, static_cast<uint32_t>(static_cast<uint64_t>(y) * 4 / height));
        for (uint32_t x = 0; x < width; ++x) {
            const uint16_t v = scale16(x, std::max<uint32_t>(1, width - 1));
            row[x] = band == 0   ? gray(v)
                     : band == 1 ? Rgb16{v, 0, 0}
                     : band == 2 ? Rgb16{0, v, 0}
                                 : Rgb16{0, 0, v};
        }
        break;
    }
    case TestPattern::Checker: {
        const uint32_t cell = std::max<uint32_t>(2, height / 8);
        const bool frameRow = y < 2 || y + 2 >= height;
        const bool patchRow = y >= height * 3 / 8 && y < height * 5 / 8;
        for (uint32_t x = 0; x < width; ++x) {
            const bool white = ((x / cell + y / cell) & 1u) != 0;
            row[x] = white ? gray(kFull) : Rgb16{};
            if (patchRow && x >= width * 3 / 8 && x < width * 5 / 8) {
                // Gitter im Bildpunktabstand: Rot und Grün wechseln in beiden Richtungen
                row[x] = ((x + y) & 1u) != 0 ? Rgb16{kFull, 0, 0} : Rgb16{0, kFull, 0};
            }
            if (frameRow || x < 2 || x + 2 >= width) {
                row[x] = Rgb16{kFull, 0, 0};
            }
        }
        break;
    }
    case TestPattern::Pathological: {
        const uint32_t band =
            std::min<uint32_t>(2, static_cast<uint32_t>(static_cast<uint64_t>(y) * 3 / height));
        for (uint32_t x = 0; x < width; ++x) {
            if (band == 0) {
                row[x] = (x & 1u) != 0 ? gray(kFull) : Rgb16{};
            } else if (band == 1) {
                row[x] = ((x >> 1) & 1u) != 0 ? Rgb16{kFull, 0, kFull} : Rgb16{0, kFull, 0};
            } else {
                row[x] = (x % 16u == 0 && (y & 1u) == 0) ? gray(kFull) : Rgb16{};
            }
        }
        break;
    }
    case TestPattern::Counter:
        std::fill_n(row, width, gray(16384)); // 25 % Grau als Untergrund
        break;
    case TestPattern::ZonePlate: {
        // Phase = π·r²/width: die Ortsfrequenz wächst mit dem Abstand r vom Mittelpunkt linear und erreicht
        // am waagerechten Bildrand (r = width/2) die Nyquist-Grenze von 0,5 Perioden je Bildpunkt.
        const double cx = (width - 1) / 2.0;
        const double cy = (height - 1) / 2.0;
        const double dy = y - cy;
        constexpr double kPi = 3.14159265358979323846;
        for (uint32_t x = 0; x < width; ++x) {
            const double dx = x - cx;
            const double v = 0.5 + 0.5 * std::sin(kPi * (dx * dx + dy * dy) / width);
            row[x] = gray(static_cast<uint16_t>(std::lround(v * kFull)));
        }
        break;
    }
    case TestPattern::Noise: {
        // xorshift64*; Startwert je Zeile, damit jede Zeile für sich berechenbar bleibt
        uint64_t s = (static_cast<uint64_t>(y) + 1) * 0x9E3779B97F4A7C15ull;
        for (uint32_t x = 0; x < width; ++x) {
            s ^= s >> 12;
            s ^= s << 25;
            s ^= s >> 27;
            const uint64_t r = s * 0x2545F4914F6CDD1Dull;
            row[x] = Rgb16{static_cast<uint16_t>(r >> 16), static_cast<uint16_t>(r >> 32),
                           static_cast<uint16_t>(r >> 48)};
        }
        break;
    }
    }
}

namespace {

uint32_t alignDown(uint32_t v, uint32_t g) {
    return g == 0 ? v : v / g * g;
}

// Lage aller Teile des Bildzählers; counterOverlay() und counterBitsFromProbe() benutzen dieselbe.
struct CounterLayout {
    uint32_t step;   // gemeinsames Raster aus gridX und gridY
    uint32_t cellW;  // Breite einer Bitzelle
    uint32_t bitH;   // Höhe der Bitfelder
    uint32_t bitX0;  // linke Kante der ersten Bitzelle
    uint32_t bitY;   // obere Kante der Bitfelder
    uint32_t dw, dh; // Maße einer Ziffer
    uint32_t th;     // Strichstärke
    uint32_t mid;    // Abstand des mittleren Segments von der Oberkante der Ziffer
    uint32_t gap;    // Abstand zwischen Ziffern
    uint32_t digX0, digY0;
    uint32_t boxSize, boxY;
};

CounterLayout counterLayout(uint32_t w, uint32_t h, uint32_t gx, uint32_t gy) {
    CounterLayout l{};
    l.step = std::lcm(std::max<uint32_t>(1, gx), std::max<uint32_t>(1, gy));
    const uint32_t s = l.step;
    l.cellW = std::max<uint32_t>(2 * s, alignDown(w / 36, s));
    l.bitH = std::max<uint32_t>(s, alignDown(h / 16, s));
    const uint32_t bitsW = 32 * l.cellW;
    l.bitX0 = bitsW < w ? alignDown((w - bitsW) / 2, s) : 0;
    l.bitY = l.bitH;
    l.dw = std::max<uint32_t>(3 * s, alignDown(std::min(h / 6, w / 12), s));
    l.dh = alignDown(2 * l.dw, s);
    l.th = std::max<uint32_t>(s, alignDown(l.dw / 5, s));
    l.mid = alignDown((l.dh - l.th) / 2, s);
    l.gap = std::max<uint32_t>(s, alignDown(l.dw / 2, s));
    const uint32_t total = 8 * l.dw + 7 * l.gap;
    l.digX0 = total < w ? alignDown((w - total) / 2, s) : 0;
    l.digY0 = alignDown(h / 2 > l.dh / 2 ? h / 2 - l.dh / 2 : 0, s);
    l.boxSize = std::max<uint32_t>(s, alignDown(std::max<uint32_t>(4, h / 12), s));
    l.boxY = std::min(alignDown(h * 3 / 4, s), alignDown(h > l.boxSize ? h - l.boxSize : 0, s));
    return l;
}

// Siebensegmentanzeige: Bit 0 a (oben), 1 b (oben rechts), 2 c (unten rechts), 3 d (unten), 4 e (unten
// links), 5 f (oben links), 6 g (Mitte)
constexpr uint8_t kSegments[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};

} // namespace

void counterOverlay(std::vector<OverlayRect>& out, uint32_t width, uint32_t height, uint64_t index,
                    double timeSec, uint32_t gridX, uint32_t gridY) {
    out.clear();
    const CounterLayout l = counterLayout(width, height, gridX, gridY);
    const auto add = [&](int64_t x, int64_t y, int64_t w, int64_t h, OverlayColor color) {
        const int64_t x0 = std::max<int64_t>(0, x);
        const int64_t y0 = std::max<int64_t>(0, y);
        const int64_t x1 = std::min<int64_t>(width, x + w);
        const int64_t y1 = std::min<int64_t>(height, y + h);
        if (x1 > x0 && y1 > y0) {
            out.push_back(OverlayRect{static_cast<uint32_t>(x0), static_cast<uint32_t>(y0),
                                      static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0), color});
        }
    };
    const int64_t s = l.step;

    // Binärfeld: schwarzer Streifen über die ganze Breite, darauf je gesetztem Bit ein weißes Feld; zwischen
    // den Feldern bleibt eine Rasterbreite schwarz, damit benachbarte Einsen getrennt bleiben.
    add(0, static_cast<int64_t>(l.bitY) - s, width, static_cast<int64_t>(l.bitH) + 2 * s,
        OverlayColor::Black);
    const auto bits = static_cast<uint32_t>(index & 0xFFFFFFFFull);
    for (uint32_t i = 0; i < 32; ++i) {
        if (((bits >> (31 - i)) & 1u) != 0) {
            add(static_cast<int64_t>(l.bitX0) + static_cast<int64_t>(i) * l.cellW, l.bitY, l.cellW - s,
                l.bitH, OverlayColor::White);
        }
    }

    // Zahl: schwarze Tafel, darauf die Segmente
    const int64_t total = 8LL * l.dw + 7LL * l.gap;
    add(static_cast<int64_t>(l.digX0) - l.th, static_cast<int64_t>(l.digY0) - l.th, total + 2LL * l.th,
        static_cast<int64_t>(l.dh) + 2LL * l.th, OverlayColor::Black);
    uint64_t value = index % 100000000ull;
    for (int d = 7; d >= 0; --d) {
        const unsigned digit = static_cast<unsigned>(value % 10);
        value /= 10;
        const uint8_t seg = kSegments[digit];
        const int64_t x = static_cast<int64_t>(l.digX0) + d * (static_cast<int64_t>(l.dw) + l.gap);
        const int64_t y = l.digY0;
        const int64_t dw = l.dw;
        const int64_t dh = l.dh;
        const int64_t th = l.th;
        const int64_t mid = l.mid;
        if ((seg & 0x01) != 0)
            add(x, y, dw, th, OverlayColor::White); // a
        if ((seg & 0x02) != 0)
            add(x + dw - th, y, th, mid + th, OverlayColor::White); // b
        if ((seg & 0x04) != 0)
            add(x + dw - th, y + mid, th, dh - mid, OverlayColor::White); // c
        if ((seg & 0x08) != 0)
            add(x, y + dh - th, dw, th, OverlayColor::White); // d
        if ((seg & 0x10) != 0)
            add(x, y + mid, th, dh - mid, OverlayColor::White); // e
        if ((seg & 0x20) != 0)
            add(x, y, th, mid + th, OverlayColor::White); // f
        if ((seg & 0x40) != 0)
            add(x, y + mid, dw, th, OverlayColor::White); // g
    }

    // laufendes Quadrat
    const double phase = std::fmod(timeSec * 0.25, 1.0);
    const uint32_t span = width > l.boxSize ? width - l.boxSize : 0;
    add(alignDown(static_cast<uint32_t>(phase * span), l.step), l.boxY, l.boxSize, l.boxSize,
        OverlayColor::Box);
}

uint32_t counterBitsFromProbe(uint32_t width, uint32_t height, uint32_t gridX, uint32_t gridY,
                              const std::function<bool(uint32_t, uint32_t)>& bitIsSet) {
    const CounterLayout l = counterLayout(width, height, gridX, gridY);
    uint32_t bits = 0;
    for (uint32_t i = 0; i < 32; ++i) {
        const uint64_t x =
            static_cast<uint64_t>(l.bitX0) + static_cast<uint64_t>(i) * l.cellW + (l.cellW - l.step) / 2;
        const uint32_t y = l.bitY + l.bitH / 2;
        if (x < width && y < height && bitIsSet(static_cast<uint32_t>(x), y)) {
            bits |= 1u << (31 - i);
        }
    }
    return bits;
}

} // namespace st2110

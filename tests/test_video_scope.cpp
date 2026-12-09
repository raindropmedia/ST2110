#include "core/PixelFormat.h"
#include "core/ScopeMonitor.h"
#include "core/TestSignal.h"
#include "core/VideoScope.h"

#include <array>
#include <cmath>
#include <doctest/doctest.h>
#include <tuple>
#include <vector>

using namespace st2110;

namespace {

ColorInfo color(Colorimetry c, SignalRange r) {
    ColorInfo info;
    info.colorimetry = c;
    info.range = r;
    return info;
}

// Unabhängige Rechnung in double: R'G'B' (0 … 1) → Y'CbCr-Codes (10 Bit, begrenzter Bereich).
struct Ref {
    double y, cb, cr;
};
Ref reference(double r, double g, double b, double kr, double kb) {
    const double y = kr * r + (1 - kr - kb) * g + kb * b;
    return {64 + 876 * y, 512 + 896 * (b - y) / (2 * (1 - kb)), 512 + 896 * (r - y) / (2 * (1 - kr))};
}

// 75-%-Farbbalken in der klassischen Reihenfolge (Weiß, Gelb, Cyan, Grün, Magenta, Rot, Blau, Schwarz).
const double kBars[8][3] = {{.75, .75, .75}, {.75, .75, 0}, {0, .75, .75}, {0, .75, 0},
                            {.75, 0, .75},   {.75, 0, 0},   {0, 0, .75},   {0, 0, 0}};

// Planares Y'CbCr 4:4:4 mit 10 Bit: acht Balken zu je barWidth Bildpunkten, height Zeilen.
struct Planes {
    uint32_t width = 0, height = 0;
    std::vector<uint16_t> y, cb, cr;
    ScopeFrame frame(ScopeLayout layout = ScopeLayout::PlanarYcbcr444, int depth = 10) const {
        ScopeFrame f;
        f.layout = layout;
        f.width = width;
        f.height = height;
        f.depth = depth;
        f.planes[0] = y.data();
        f.planes[1] = cb.data();
        f.planes[2] = cr.data();
        return f;
    }
};

Planes bars(uint32_t barWidth, uint32_t height, double kr, double kb) {
    Planes p;
    p.width = barWidth * 8;
    p.height = height;
    for (uint32_t row = 0; row < height; ++row) {
        for (uint32_t x = 0; x < p.width; ++x) {
            const auto* c = kBars[x / barWidth];
            const Ref ref = reference(c[0], c[1], c[2], kr, kb);
            p.y.push_back(static_cast<uint16_t>(std::lround(ref.y)));
            p.cb.push_back(static_cast<uint16_t>(std::lround(ref.cb)));
            p.cr.push_back(static_cast<uint16_t>(std::lround(ref.cr)));
        }
    }
    return p;
}

// Summe des Vektorskops in einem 3 × 3-Feld um den erwarteten Punkt (Rundung)
uint64_t vectorAround(const ScopeResult& r, double cbCode, double crCode) {
    const int half = ScopeResult::kVectorSize / 2;
    const int vx = half + static_cast<int>(std::floor((cbCode - 512) * r.vectorGain / 2));
    const int vy = half - static_cast<int>(std::floor((crCode - 512) * r.vectorGain / 2));
    uint64_t sum = 0;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            const int x = vx + dx, y = vy + dy;
            if (x >= 0 && y >= 0 && x < 512 && y < 512) {
                sum += r.vector[static_cast<size_t>(y) * 512 + static_cast<size_t>(x)];
            }
        }
    }
    return sum;
}

uint32_t waveAt(const ScopeResult& r, int component, uint32_t col, double code) {
    const auto level = static_cast<uint32_t>(std::lround(code));
    uint32_t sum = 0;
    for (uint32_t l = level - 1; l <= level + 1; ++l) {
        sum += r.wave[static_cast<size_t>(component)][static_cast<size_t>(l) * r.columns + col];
    }
    return sum;
}

} // namespace

TEST_CASE("Scope: 75-%-Farbbalken BT.709 treffen Vektorziele und Waveform-Pegel") {
    const Planes p = bars(16, 4, 0.2126, 0.0722);
    ScopeRequest req;
    req.components = kScopeY | kScopeCb | kScopeCr | kScopeR | kScopeG | kScopeB | kScopeVector;
    req.columns = p.width;
    ScopeResult r;
    REQUIRE(analyzeScope(p.frame(), color(Colorimetry::Bt709, SignalRange::Narrow), req, r));
    CHECK(r.matrix == Colorimetry::Bt709);
    CHECK_FALSE(r.matrixFallback);
    const uint64_t perBar = 16 * 4;
    for (int i = 0; i < 8; ++i) {
        const auto* c = kBars[i];
        const Ref ref = reference(c[0], c[1], c[2], 0.2126, 0.0722);
        INFO("Balken " << i);
        CHECK(vectorAround(r, ref.cb, ref.cr) >= perBar);
        const uint32_t col = static_cast<uint32_t>(i) * 16 + 8;
        CHECK(waveAt(r, 0, col, ref.y) == 4);
        // R'G'B' aus der Matrix zurück: 0 % = 64, 75 % = 721
        CHECK(waveAt(r, 3, col, 64 + 876 * c[0]) == 4);
        CHECK(waveAt(r, 4, col, 64 + 876 * c[1]) == 4);
        CHECK(waveAt(r, 5, col, 64 + 876 * c[2]) == 4);
    }
    // Schwarz und Weiß liegen in der Mitte des Vektorskops
    CHECK(vectorAround(r, 512, 512) == 2 * perBar);
    const LevelStats& s = r.levels;
    CHECK(s.pixels == 8 * perBar);
    CHECK(s.lumaOutside == 0);
    CHECK(s.chromaOutside == 0);
    CHECK(s.reservedCodes == 0);
    CHECK(s.gamutErrors == 0);
    CHECK(s.lumaR103Errors == 0);
    CHECK(s.lumaMinPct == doctest::Approx(0).epsilon(0.002));
    CHECK(s.lumaMaxPct == doctest::Approx(75).epsilon(0.002));
}

TEST_CASE("Scope: Matrix nach colorimetry (BT.601, BT.2020, Rückfall)") {
    for (auto [c, kr, kb, used] : {std::tuple{Colorimetry::Bt601, 0.299, 0.114, Colorimetry::Bt601},
                                   std::tuple{Colorimetry::Bt2100, 0.2627, 0.0593, Colorimetry::Bt2020}}) {
        const Planes p = bars(4, 2, kr, kb);
        ScopeResult r;
        REQUIRE(analyzeScope(p.frame(), color(c, SignalRange::Narrow), ScopeRequest{}, r));
        CHECK(r.matrix == used);
        for (int i = 0; i < 8; ++i) {
            const Ref ref = reference(kBars[i][0], kBars[i][1], kBars[i][2], kr, kb);
            CHECK(vectorAround(r, ref.cb, ref.cr) >= 8);
        }
        CHECK(r.levels.gamutErrors == 0);
    }
    const Planes p = bars(4, 2, 0.2126, 0.0722);
    ScopeResult r;
    REQUIRE(analyzeScope(p.frame(), color(Colorimetry::St2065_1, SignalRange::Narrow), ScopeRequest{}, r));
    CHECK(r.matrix == Colorimetry::Bt709);
    CHECK(r.matrixFallback);
}

TEST_CASE("Scope: Grenzverletzungen werden genau gezählt") {
    // Mittelgrau, dann einzelne Bildpunkte mit unzulässigen Werten (10 Bit, 4:4:4)
    Planes p;
    p.width = 64;
    p.height = 2;
    p.y.assign(128, 502);
    p.cb.assign(128, 512);
    p.cr.assign(128, 512);
    p.y[0] = 1000; // über 940
    p.y[1] = 950;  // über 940, innerhalb R 103 (bis 984)
    p.y[2] = 2;    // Sperrwert und unter 64
    p.y[3] = 1023; // Sperrwert
    p.cb[4] = 970; // Chroma über 960
    p.y[5] = 900;  // kräftiges Rot außerhalb des RGB-Gamuts
    p.cr[5] = 960;
    p.cb[6] = 0; // Sperrwert in der Chroma
    const ColorInfo narrow = color(Colorimetry::Bt709, SignalRange::Narrow);
    ScopeResult r;
    REQUIRE(analyzeScope(p.frame(), narrow, ScopeRequest{}, r));
    const LevelStats& s = r.levels;
    CHECK(s.pixels == 128);
    CHECK(s.lumaOutside == 4);    // 0, 1, 2, 3
    CHECK(s.chromaOutside == 2);  // 4, 6
    CHECK(s.reservedCodes == 3);  // 2, 3, 6
    CHECK(s.lumaR103Errors == 3); // 0 (≈ 106,8 %), 2 (≈ −7 %), 3
    // Gamut: 0, 2, 3 (Grau über/unter dem Bereich), 4 (Blau zu stark), 5 (Rot), 6 (Gelbgrün: B' < −5 %)
    CHECK(s.gamutErrors == 6);
    CHECK(s.lumaMaxPct == doctest::Approx((1023 - 64) / 876.0 * 100).epsilon(0.001));

    // Gleiche Codes im vollen Bereich: keine Bereichs- und Sperrwertprüfung
    ScopeResult full;
    REQUIRE(analyzeScope(p.frame(), color(Colorimetry::Bt709, SignalRange::Full), ScopeRequest{}, full));
    CHECK(full.levels.lumaOutside == 0);
    CHECK(full.levels.chromaOutside == 0);
    CHECK(full.levels.reservedCodes == 0);
    // FULLPROTECT: Sperrwerte ja, Nennbereich nein
    ScopeResult protect;
    REQUIRE(analyzeScope(p.frame(), color(Colorimetry::Bt709, SignalRange::FullProtect), ScopeRequest{},
                         protect));
    CHECK(protect.levels.reservedCodes == 3);
    CHECK(protect.levels.lumaOutside == 0);
}

TEST_CASE("Scope: Grenzen nach EBU R 103 v3 schließen die Codes 20 und 984 ein (8, 10, 12 Bit)") {
    // Grau (Cb = Cr = Mitte): Y′, R′, G′ und B′ haben denselben Wert.
    for (int depth : {8, 10, 12}) {
        const uint16_t shift = static_cast<uint16_t>(depth - 8);
        const auto code10 = [&](int c10) { // 10-Bit-Code in die Tiefe des Bildes (8 Bit: 20 → 5, 984 → 246)
            return static_cast<uint16_t>(depth == 8 ? (c10 == 20    ? 5
                                                       : c10 == 984 ? 246
                                                       : c10 == 19  ? 4
                                                                    : 247)
                                                    : c10 << (depth - 10));
        };
        Planes p;
        p.width = 4;
        p.height = 1;
        p.y = {code10(20), code10(984), code10(19), code10(985)};
        p.cb.assign(4, static_cast<uint16_t>(128u << shift));
        p.cr.assign(4, static_cast<uint16_t>(128u << shift));
        ScopeResult r;
        REQUIRE(analyzeScope(p.frame(ScopeLayout::PlanarYcbcr444, depth),
                             color(Colorimetry::Bt709, SignalRange::Narrow), ScopeRequest{}, r));
        INFO("Tiefe ", depth);
        CHECK(r.levels.lumaR103Errors == 2); // nur 19 und 985 (8 Bit: 4 und 247)
        CHECK(r.levels.gamutErrors == 2);
    }
}

TEST_CASE("Scope: Bittiefe 8 und 12 bilden auf dieselbe Darstellung ab") {
    const Planes p10 = bars(4, 2, 0.2126, 0.0722);
    for (int depth : {8, 12}) {
        Planes p = p10;
        for (auto* plane : {&p.y, &p.cb, &p.cr}) {
            for (auto& v : *plane) {
                v = static_cast<uint16_t>(depth == 8 ? (v + 2) >> 2 : v << 2);
            }
        }
        ScopeRequest req;
        req.components = kScopeY;
        req.columns = p.width;
        ScopeResult r;
        REQUIRE(analyzeScope(p.frame(ScopeLayout::PlanarYcbcr444, depth),
                             color(Colorimetry::Bt709, SignalRange::Narrow), req, r));
        CHECK(r.levels.lumaOutside == 0);
        CHECK(r.levels.reservedCodes == 0);
        CHECK(waveAt(r, 0, 2, 721) == 2); // 75 % Weiß
    }
}

TEST_CASE("Scope: RFC 4175, planar 4:2:2 und UYVY liefern gleiche Ergebnisse") {
    const uint32_t w = 192, h = 108;
    PixelPatternGenerator rfc(PixelFormat{Sampling::Ycbcr422, 10}, w, h, false);
    std::vector<uint8_t> frame(rfc.frameBytes());
    rfc.render(frame.data(), 0.3);
    PlanarPatternGenerator planar(w, h, false, 10);
    std::vector<uint16_t> y(planar.lumaSamples()), cb(planar.chromaSamples()), cr(planar.chromaSamples());
    planar.render(y.data(), cb.data(), cr.data(), 0.3);

    ScopeRequest req;
    req.components = kScopeY | kScopeCb | kScopeCr | kScopeR | kScopeG | kScopeB | kScopeVector;
    const ColorInfo c = color(Colorimetry::Bt709, SignalRange::Narrow);
    ScopeFrame fr;
    fr.layout = ScopeLayout::Rfc4175Ycbcr422_10;
    fr.width = w;
    fr.height = h;
    fr.data = frame.data();
    ScopeResult a, b;
    REQUIRE(analyzeScope(fr, c, req, a));
    ScopeFrame fp;
    fp.layout = ScopeLayout::PlanarYcbcr422;
    fp.width = w;
    fp.height = h;
    fp.planes[0] = y.data();
    fp.planes[1] = cb.data();
    fp.planes[2] = cr.data();
    REQUIRE(analyzeScope(fp, c, req, b));
    CHECK(a.wave == b.wave);
    CHECK(a.vector == b.vector);
    CHECK(a.levels.pixels == w * h);
    CHECK(a.levels.gamutErrors == b.levels.gamutErrors);
    CHECK(a.levels.lumaOutside == 0);

    // UYVY 8 Bit (NDI) aus demselben Testbild mit 8 Bit
    PlanarPatternGenerator planar8(w, h, false, 8);
    planar8.render(y.data(), cb.data(), cr.data(), 0.3);
    std::vector<uint8_t> uyvy(static_cast<size_t>(w) * 2 * h);
    planarToUyvy8(y.data(), cb.data(), cr.data(), w, h, 8, uyvy.data(), static_cast<size_t>(w) * 2);
    ScopeFrame fu;
    fu.layout = ScopeLayout::Uyvy8;
    fu.width = w;
    fu.height = h;
    fu.data = uyvy.data();
    fp.depth = 8;
    REQUIRE(analyzeScope(fu, c, req, a));
    REQUIRE(analyzeScope(fp, c, req, b));
    CHECK(a.wave == b.wave);
    CHECK(a.vector == b.vector);
    CHECK(a.levels.reservedCodes == 0);
}

TEST_CASE("Scope: BGRA (NDI) im vollen Bereich, Matrix nach Bildgröße") {
    // 2 × 1: Weiß 100 % und Rot 100 %
    const uint8_t bgra[8] = {255, 255, 255, 255, 0, 0, 255, 255};
    ScopeFrame f;
    f.layout = ScopeLayout::Bgra8;
    f.width = 2;
    f.height = 1;
    f.data = bgra;
    ScopeRequest req;
    req.components = kScopeY | kScopeR | kScopeVector;
    req.columns = 2;
    ScopeResult r;
    REQUIRE(analyzeScope(f, ndiColorInfo(1920, 1080, true), req, r));
    CHECK(r.range == SignalRange::Full);
    CHECK(waveAt(r, 0, 0, 940) == 1);
    CHECK(waveAt(r, 3, 1, 940) == 1);
    const Ref red = reference(1, 0, 0, 0.2126, 0.0722);
    CHECK(waveAt(r, 0, 1, red.y) == 1);
    CHECK(vectorAround(r, red.cb, red.cr) == 1);
    CHECK(vectorAround(r, 512, 512) == 1);
    CHECK(r.levels.gamutErrors == 0);
    CHECK(r.levels.reservedCodes == 0);
    CHECK(r.levels.lumaMaxPct == doctest::Approx(100).epsilon(0.002));

    CHECK(ndiColorInfo(720, 576, false).colorimetry == Colorimetry::Bt601);
    CHECK(ndiColorInfo(1280, 720, false).colorimetry == Colorimetry::Bt709);
    CHECK(ndiColorInfo(3840, 2160, false).colorimetry == Colorimetry::Bt2020);
    CHECK(ndiColorInfo(3840, 2160, false).range == SignalRange::Narrow);
}

TEST_CASE("Scope: Zeilenwahl, Verstärkung und ungültige Angaben") {
    Planes p = bars(4, 3, 0.2126, 0.0722);
    // Zeile 1 komplett Weiß 75 %
    for (uint32_t x = 0; x < p.width; ++x) {
        p.y[p.width + x] = 721;
        p.cb[p.width + x] = 512;
        p.cr[p.width + x] = 512;
    }
    ScopeRequest req;
    req.components = kScopeY | kScopeVector;
    req.columns = p.width;
    req.line = 1;
    ScopeResult r;
    REQUIRE(analyzeScope(p.frame(), color(Colorimetry::Bt709, SignalRange::Narrow), req, r));
    CHECK(waveAt(r, 0, 6, 721) == 1); // Spalte im Gelb-Balken zeigt nur Zeile 1
    CHECK(vectorAround(r, 512, 512) == p.width);
    CHECK(r.levels.pixels == p.width * 3); // Pegelprüfung über das ganze Bild

    req.line = -1;
    req.vectorGain = 5;
    REQUIRE(analyzeScope(p.frame(), color(Colorimetry::Bt709, SignalRange::Narrow), req, r));
    CHECK(r.vectorGain == 5);
    const Ref yellow = reference(.75, .75, 0, 0.2126, 0.0722);
    CHECK(vectorAround(r, yellow.cb, yellow.cr) == 0); // ×5 liegt außerhalb

    ScopeFrame bad = p.frame();
    bad.planes[2] = nullptr;
    CHECK_FALSE(analyzeScope(bad, ColorInfo{}, req, r));
    bad = p.frame(ScopeLayout::PlanarYcbcr444, 17);
    CHECK_FALSE(analyzeScope(bad, ColorInfo{}, req, r));
    ScopeFrame odd;
    odd.layout = ScopeLayout::Uyvy8;
    odd.width = 3;
    odd.height = 1;
    const uint8_t dummy[8] = {};
    odd.data = dummy;
    CHECK_FALSE(analyzeScope(odd, ColorInfo{}, req, r));
}

TEST_CASE("Scope: Darstellung als Intensitätsbild") {
    const Planes p = bars(16, 4, 0.2126, 0.0722);
    ScopeRequest req;
    req.components = kScopeY | kScopeCb | kScopeCr | kScopeR | kScopeG | kScopeB | kScopeVector;
    req.columns = 96;
    ScopeResult r;
    REQUIRE(analyzeScope(p.frame(), color(Colorimetry::Bt709, SignalRange::Narrow), req, r));

    ScopeImage luma = renderScope(r, ScopeView::Luma, 256);
    CHECK(luma.width == 96);
    CHECK(luma.height == 256);
    CHECK(luma.channels == 1);
    // 75 % Weiß (Code 721) in Spalte 0: Zeile (1023 − 721) · 256 / 1024 = 75
    CHECK(luma.data[75 * 96 + 0] > 0);
    CHECK(luma.data[10 * 96 + 0] == 0);

    ScopeImage parade = renderScope(r, ScopeView::RgbParade, 256);
    CHECK(parade.width == 96);
    ScopeImage overlay = renderScope(r, ScopeView::RgbOverlay, 256);
    CHECK(overlay.channels == 3);
    CHECK(overlay.data.size() == 96u * 256 * 3);
    ScopeImage vec = renderScope(r, ScopeView::Vector);
    CHECK(vec.width == 512);
    CHECK(vec.data[256 * 512 + 256] == 255); // Schwarz und Weiß: der hellste Punkt

    ScopeResult lumaOnly;
    req.components = scopeComponents(ScopeView::Luma);
    REQUIRE(analyzeScope(p.frame(), ColorInfo{}, req, lumaOnly));
    CHECK(lumaOnly.vector.empty());
    CHECK(renderScope(lumaOnly, ScopeView::Vector).data.empty());
    CHECK(renderScope(lumaOnly, ScopeView::RgbParade).data.empty());
}

TEST_CASE("Scope: Paraden und Overlay legen jede Komponente in ihren Abschnitt") {
    const Planes p = bars(16, 4, 0.2126, 0.0722); // 128 Bildpunkte, Rot 75 % in x = 80 … 95
    ScopeRequest req;
    req.components = kScopeY | kScopeCb | kScopeCr | kScopeR | kScopeG | kScopeB;
    req.columns = 96; // Rot in den Spalten 60 … 71
    ScopeResult r;
    REQUIRE(analyzeScope(p.frame(), color(Colorimetry::Bt709, SignalRange::Narrow), req, r));
    // Mit 1024 Zeilen gehört jede Zeile zu genau einer Pegelstufe: Zeile = 1023 − Code.
    const auto lit = [](const ScopeImage& img, uint32_t x, double code, uint32_t channel = 0) {
        const auto row = static_cast<uint32_t>(1023 - std::lround(code));
        unsigned sum = 0;
        for (uint32_t y = row - 1; y <= row + 1; ++y) {
            sum += img.data[(static_cast<size_t>(y) * img.width + x) * img.channels + channel];
        }
        return sum;
    };
    const Ref red = reference(.75, 0, 0, 0.2126, 0.0722);
    const double black = 64, red75 = 64 + 0.75 * 876;

    // RGB-Parade: drei Abschnitte zu 32 Spalten; Spalte 65 → 65 · 32 / 96 = 21 je Abschnitt
    const ScopeImage rgb = renderScope(r, ScopeView::RgbParade, 1024);
    REQUIRE(rgb.width == 96);
    CHECK(lit(rgb, 21, red75) > 0); // R′ 75 %
    CHECK(lit(rgb, 21, black) == 0);
    CHECK(lit(rgb, 32 + 21, black) > 0); // G′ 0 %
    CHECK(lit(rgb, 32 + 21, red75) == 0);
    CHECK(lit(rgb, 64 + 21, black) > 0); // B′ 0 %

    // Y′CbCr-Parade: Y′, Cb, Cr mit den Codes der unabhängigen Rechnung
    const ScopeImage ycc = renderScope(r, ScopeView::YcbcrParade, 1024);
    CHECK(lit(ycc, 21, red.y) > 0);
    CHECK(lit(ycc, 32 + 21, red.cb) > 0);
    CHECK(lit(ycc, 64 + 21, red.cr) > 0);
    CHECK(lit(ycc, 64 + 21, red.cb) == 0);

    // Overlay: volle Spaltenzahl, Kanal je Komponente
    const ScopeImage overlay = renderScope(r, ScopeView::RgbOverlay, 1024);
    REQUIRE(overlay.width == 96);
    CHECK(lit(overlay, 65, red75, 0) > 0);
    CHECK(lit(overlay, 65, red75, 1) == 0);
    CHECK(lit(overlay, 65, black, 1) > 0);
    CHECK(lit(overlay, 65, black, 2) > 0);
    CHECK(lit(overlay, 65, black, 0) == 0);
}

TEST_CASE("Scope: Pegelfehler der Demo werden in RFC 4175 und UYVY gefunden") {
    const uint32_t w = 192, h = 108;
    // Felder: Zeilen 80 … 90 % (86 … 96), Spalten 5–20 %, 25–40 %, 45–60 % der Breite (gerade gerundet)
    const auto cols = [&](uint32_t from, uint32_t to) {
        return ((w * to / 100) & ~1u) - ((w * from / 100) & ~1u);
    };
    const uint64_t rows = h * 90 / 100 - h * 80 / 100;
    const uint64_t superWhite = rows * cols(5, 20), subBlack = rows * cols(25, 40), red = rows * cols(45, 60);

    PixelPatternGenerator gen(PixelFormat{Sampling::Ycbcr422, 10}, w, h, false);
    std::vector<uint8_t> frame(gen.frameBytes());
    gen.render(frame.data(), 0.2);
    ScopeFrame f;
    f.layout = ScopeLayout::Rfc4175Ycbcr422_10;
    f.width = w;
    f.height = h;
    f.data = frame.data();
    ScopeResult clean, faulty;
    const ColorInfo c = color(Colorimetry::Bt709, SignalRange::Narrow);
    REQUIRE(analyzeScope(f, c, ScopeRequest{}, clean));
    CHECK(clean.levels.lumaOutside == 0);
    CHECK(clean.levels.lumaR103Errors == 0);
    // Das saubere Testbild hat je Zeile der Farbbalken ein Bildpunktpaar außerhalb des Gamuts: An einer Kante
    // teilen sich zwei sehr verschiedene Y'-Werte die gemittelte Chroma (4:2:2), wie es EBU R 103 für Kanten
    // beschreibt.
    CHECK(clean.levels.gamutErrors == h * 2 / 3);
    drawLevelFaultsRfc4175(frame.data(), w, h);
    REQUIRE(analyzeScope(f, c, ScopeRequest{}, faulty));
    CHECK(faulty.levels.lumaOutside == superWhite + subBlack);
    CHECK(faulty.levels.lumaR103Errors == superWhite + subBlack);
    CHECK(faulty.levels.gamutErrors == clean.levels.gamutErrors + superWhite + subBlack + red);
    CHECK(faulty.levels.lumaMaxPct > 106);
    CHECK(faulty.levels.lumaMinPct < -4);

    PlanarPatternGenerator planar(w, h, false, 8);
    std::vector<uint16_t> y(planar.lumaSamples()), cb(planar.chromaSamples()), cr(planar.chromaSamples());
    planar.render(y.data(), cb.data(), cr.data(), 0.2);
    std::vector<uint8_t> uyvy(static_cast<size_t>(w) * 2 * h);
    planarToUyvy8(y.data(), cb.data(), cr.data(), w, h, 8, uyvy.data(), static_cast<size_t>(w) * 2);
    ScopeFrame u;
    u.layout = ScopeLayout::Uyvy8;
    u.width = w;
    u.height = h;
    u.data = uyvy.data();
    // Das Testbild ist BT.709; ndiColorInfo nähme für 192 × 108 nach der NDI-Regel BT.601 (SD).
    REQUIRE(analyzeScope(u, c, ScopeRequest{}, clean));
    drawLevelFaultsUyvy8(uyvy.data(), w, h);
    REQUIRE(analyzeScope(u, c, ScopeRequest{}, faulty));
    CHECK(faulty.levels.lumaOutside == clean.levels.lumaOutside + superWhite + subBlack);
    CHECK(faulty.levels.gamutErrors == clean.levels.gamutErrors + superWhite + subBlack + red);
    ScopeResult sd;
    REQUIRE(analyzeScope(u, ndiColorInfo(w, h, false), ScopeRequest{}, sd));
    CHECK(sd.matrix == Colorimetry::Bt601);
    CHECK(sd.levels.gamutErrors > faulty.levels.gamutErrors); // falsche Matrix: Balken außerhalb
}

TEST_CASE("Scope: Pegelfehler der Demo im RGB-Vorschaubild wie auf einem Monitor") {
    const uint32_t w = 100, h = 20; // Felder in den Zeilen 16 und 17
    std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3, 128);
    drawLevelFaultsRgb8(rgb.data(), w, h);
    const auto px = [&](uint32_t x, uint32_t y) {
        const uint8_t* p = &rgb[(static_cast<size_t>(y) * w + x) * 3];
        return std::array<int, 3>{p[0], p[1], p[2]};
    };
    CHECK(px(10, 16) == std::array<int, 3>{255, 255, 255}); // Superweiß, begrenzt
    CHECK(px(30, 17) == std::array<int, 3>{0, 0, 0});       // Unterschwarz, begrenzt
    const auto red = px(50, 16);                            // R′ ≈ 124 %, G′ ≈ 42 %, B′ ≈ −9 %
    CHECK(red[0] == 255);
    CHECK(red[1] == doctest::Approx(106).epsilon(0.03));
    CHECK(red[2] == 0);
    CHECK(px(10, 15) == std::array<int, 3>{128, 128, 128}); // außerhalb der Zeilen unverändert
    CHECK(px(22, 16) == std::array<int, 3>{128, 128, 128}); // zwischen den Feldern unverändert
}

TEST_CASE("ScopeMonitor: Anforderung, Takt, mehrere Darstellungen, Beschreibung") {
    ScopeMonitor m;
    CHECK_FALSE(m.due(0));
    ScopeSettings s;
    s.views = {ScopeView::Luma, ScopeView::Vector, ScopeView::Luma};
    s.fps = 100; // wird auf 10 begrenzt
    s.gain = 3;  // nur 1 oder 5
    s.line = 1;
    m.request(10.0, s);
    CHECK(m.settings().views.size() == 2);
    CHECK(m.settings().fps == 10);
    CHECK(m.settings().gain == 1);
    CHECK(m.due(10.0));
    CHECK(m.waitNewer(0, 0.01).sequence == 0);

    const Planes p = bars(16, 4, 0.2126, 0.0722);
    REQUIRE(m.process(p.frame(), color(Colorimetry::Bt709, SignalRange::Narrow), 10.0));
    CHECK_FALSE(m.due(10.05)); // nächste Auswertung nach 0,1 s
    CHECK(m.due(10.1));
    CHECK_FALSE(m.due(14.0)); // ohne erneute Anforderung nach 3 s aus

    const ScopeSnapshot snap = m.waitNewer(0, 0.01);
    CHECK(snap.sequence == 1);
    REQUIRE(snap.views.size() == 2);
    CHECK(snap.views[0].view == ScopeView::Luma);
    CHECK(snap.views[1].image.width == ScopeResult::kVectorSize);
    CHECK(snap.line == 1);
    CHECK(snap.frameWidth == p.width);

    const auto info = scopeInfoJson(snap);
    CHECK(info["images"].size() == 2);
    CHECK(info["images"][0]["view"] == "luma");
    CHECK(info["images"][1]["offset"] == snap.views[0].image.data.size());
    CHECK(info["matrix"] == "BT709");
    CHECK(info["range"] == "NARROW");
    CHECK(info["levels"]["pixels"] == p.width * p.height);
    CHECK(info["levels"]["gamutErrorPpm"] == 0.0);

    // Zeile außerhalb des Bildes: ganze Fläche
    s.line = 99;
    m.request(10.2, s);
    REQUIRE(m.process(p.frame(), ColorInfo{}, 10.2));
    CHECK(m.latest().line == -1);
    CHECK(m.latest().sequence == 2);

    CHECK(parseScopeView("rgbParade") == ScopeView::RgbParade);
    CHECK_FALSE(parseScopeView("parade"));
    CHECK(std::string(scopeViewName(ScopeView::Vector)) == "vector");
}

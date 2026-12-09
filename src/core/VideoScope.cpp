#include "core/VideoScope.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace st2110 {

namespace {

// Darstellungsbereich in Sechzehntel-Codes (Q4), damit die Grenzen von EBU R 103 genau genug liegen.
constexpr int32_t kQ = 16;
constexpr int32_t kBlackQ = 64 * kQ;
constexpr int32_t kChromaZeroQ = 512 * kQ;
constexpr double kLumaSpan = 876.0;   // 0 … 100 %
constexpr double kChromaSpan = 896.0; // −0,5 … +0,5

int32_t q4(double code) {
    return static_cast<int32_t>(std::lround(code * kQ));
}

// EBU R 103 v3.0 (2020), bevorzugter Bereich für R', G', B' und Y': 10 Bit Codes 20 … 984 einschließlich
// (8 Bit 5 … 246, 12 Bit 80 … 3936), also rund −5 … 105 %. Die frühere Grenze −1 … 103 % für Y' stammt aus
// Version 1.1 (analog) und gilt nicht mehr. Die Codes anderer Tiefen fallen im Darstellungsbereich genau auf
// diese Grenzen.
constexpr int32_t kGamutLow = 20 * kQ;
constexpr int32_t kGamutHigh = 984 * kQ;
constexpr int32_t kLumaLow = kGamutLow;
constexpr int32_t kLumaHigh = kGamutHigh;

struct Matrix {
    double kr = 0.2126;
    double kb = 0.0722;
};

Matrix matrixFor(Colorimetry c, Colorimetry& used, bool& fallback) {
    fallback = false;
    switch (c) {
    case Colorimetry::Bt601:
        used = Colorimetry::Bt601;
        return {0.299, 0.114};
    case Colorimetry::Bt2020:
    case Colorimetry::Bt2100:
        used = Colorimetry::Bt2020;
        return {0.2627, 0.0593};
    case Colorimetry::Bt709:
        break;
    default:
        fallback = true;
        break;
    }
    used = Colorimetry::Bt709;
    return {};
}

int32_t fixed16(double v) {
    return static_cast<int32_t>(std::lround(v * 65536.0));
}

class Accumulator {
  public:
    Accumulator(const ScopeFrame& frame, const ColorInfo& color, const ScopeRequest& request, int depth,
                ScopeResult& out)
        : out_(out), components_(request.components), gain_(request.vectorGain == 5 ? 5 : 1) {
        const SignalRange range = color.effectiveRange();
        const Matrix m = matrixFor(color.effectiveColorimetry(), out.matrix, out.matrixFallback);
        out.range = range;
        out.columns = std::max<uint32_t>(1, std::min<uint32_t>({request.columns, frame.width, 4096}));
        out.components = components_;
        out.vectorGain = gain_;
        out.levels = {};
        for (size_t i = 0; i < out.wave.size(); ++i) {
            if ((components_ & (1u << i)) != 0) {
                out.wave[i].assign(static_cast<size_t>(out.columns) * ScopeResult::kLevels, 0);
            } else {
                out.wave[i].clear();
            }
        }
        for (uint32_t i = 0; i < 6; ++i) {
            if (!out.wave[i].empty()) {
                wavePtr_[i] = out.wave[i].data();
                active_[activeCount_++] = i;
            }
        }
        if ((components_ & kScopeVector) != 0) {
            out.vector.assign(static_cast<size_t>(ScopeResult::kVectorSize) * ScopeResult::kVectorSize, 0);
        } else {
            out.vector.clear();
        }
        colOf_.resize(frame.width);
        for (uint32_t x = 0; x < frame.width; ++x) {
            colOf_[x] = static_cast<uint16_t>(static_cast<uint64_t>(x) * out.columns / frame.width);
        }

        // Tabellen: Code in der Tiefe des Flows → Darstellungsbereich (Q4)
        const uint32_t codes = 1u << depth;
        const double unit = std::ldexp(1.0, depth - 8);
        const double maxCode = codes - 1.0;
        const bool narrow = range == SignalRange::Narrow;
        lumaLut_.resize(codes);
        chromaLut_.resize(codes);
        for (uint32_t v = 0; v < codes; ++v) {
            const double y = narrow ? (v - 16 * unit) / (219 * unit) : v / maxCode;
            const double c =
                narrow ? (v - 128 * unit) / (224 * unit) : (v - std::ldexp(1.0, depth - 1)) / maxCode;
            lumaLut_[v] = q4(64 + kLumaSpan * y);
            chromaLut_[v] = q4(512 + kChromaSpan * c);
        }
        // Prüfungen je Code als Kennzeichen
        const uint32_t u = 1u << (depth - 8);
        const bool checkReserved = range != SignalRange::Full;
        lumaFlags_.assign(codes, 0);
        chromaFlags_.assign(codes, 0);
        for (uint32_t v = 0; v < codes; ++v) {
            const bool reserved = checkReserved && (v < u || v > codes - 1 - u);
            uint32_t lf = reserved ? kReserved : 0u;
            uint32_t cf = lf;
            if (narrow && (v < 16 * u || v > 235 * u)) {
                lf |= kLumaOutside;
            }
            if (narrow && (v < 16 * u || v > 240 * u)) {
                cf |= kChromaOutside;
            }
            if (lumaLut_[v] < kLumaLow || lumaLut_[v] > kLumaHigh) {
                lf |= kLumaR103;
            }
            lumaFlags_[v] = static_cast<uint8_t>(lf);
            chromaFlags_[v] = static_cast<uint8_t>(cf);
        }

        // Matrix im Darstellungsbereich (Q16): Luma-Spanne 876, Chroma-Spanne 896
        const double kg = 1.0 - m.kr - m.kb;
        const double c2l = kLumaSpan / kChromaSpan;
        rFromCr_ = fixed16(c2l * 2 * (1 - m.kr));
        bFromCb_ = fixed16(c2l * 2 * (1 - m.kb));
        gFromCb_ = fixed16(c2l * 2 * (1 - m.kb) * m.kb / kg);
        gFromCr_ = fixed16(c2l * 2 * (1 - m.kr) * m.kr / kg);
        yFromR_ = fixed16(m.kr);
        yFromG_ = fixed16(kg);
        yFromB_ = fixed16(m.kb);
        cbFromBy_ = fixed16(1.0 / (c2l * 2 * (1 - m.kb)));
        crFromRy_ = fixed16(1.0 / (c2l * 2 * (1 - m.kr)));
    }

    // Anteil eines Chromapaars (Y'CbCr): einmal je Paar gerechnet, bei 4:2:2 für zwei Bildpunkte benutzt.
    struct Chroma {
        int32_t cb = 0, cr = 0;                // Darstellungsbereich (Q4)
        int32_t dr = 0, dg = 0, db = 0;        // R' = Y' + dr, G' = Y' + dg, B' = Y' + db
        int32_t gamutYLow = 0, gamutYHigh = 0; // Y' außerhalb → R'G'B' außerhalb −5 … 105 %
        uint32_t flags = 0;
    };

    [[gnu::always_inline]] Chroma chroma(uint32_t cbCode, uint32_t crCode) const {
        Chroma c;
        c.cb = chromaLut_[cbCode];
        c.cr = chromaLut_[crCode];
        const int32_t cb = c.cb - kChromaZeroQ;
        const int32_t cr = c.cr - kChromaZeroQ;
        c.dr = mul(rFromCr_, cr);
        c.dg = -mul(gFromCb_, cb) - mul(gFromCr_, cr);
        c.db = mul(bFromCb_, cb);
        const int32_t lowest = std::min({c.dr, c.dg, c.db});
        const int32_t highest = std::max({c.dr, c.dg, c.db});
        c.gamutYLow = kGamutLow - lowest;    // Y' + lowest < kGamutLow
        c.gamutYHigh = kGamutHigh - highest; // Y' + highest > kGamutHigh
        c.flags = chromaFlags_[cbCode] | chromaFlags_[crCode];
        return c;
    }

    // Ein Bildpunkt Y'CbCr mit dem Code von Y' in der Tiefe des Flows. Eingebettet erzwungen: Der Aufruf je
    // Bildpunkt kostete sonst rund ein Drittel der Zeit.
    [[gnu::always_inline]] void luma(uint32_t x, bool collect, uint32_t yCode, const Chroma& c) {
        const int32_t y = lumaLut_[yCode];
        uint32_t flags = lumaFlags_[yCode] | c.flags;
        flags |= (y < c.gamutYLow || y > c.gamutYHigh) ? kGamut : 0u;
        count(flags);
        minY_ = std::min(minY_, y);
        maxY_ = std::max(maxY_, y);
        if (collect) {
            collectPoint(x, y, c.cb, c.cr, y + c.dr, y + c.dg, y + c.db);
        }
    }

    // Ein Bildpunkt R'G'B' mit den Codes in der Tiefe des Flows.
    [[gnu::always_inline]] void rgb(uint32_t x, bool collect, uint32_t rc, uint32_t gc, uint32_t bc) {
        const int32_t r = lumaLut_[rc];
        const int32_t g = lumaLut_[gc];
        const int32_t b = lumaLut_[bc];
        const int32_t y = mul(yFromR_, r) + mul(yFromG_, g) + mul(yFromB_, b);
        // Bei R'G'B' gelten die Grenzen von Y' für jede Komponente (16 … 235 bzw. Sperrwerte)
        uint32_t flags = (lumaFlags_[rc] | lumaFlags_[gc] | lumaFlags_[bc]) & ~(kLumaOutside | kLumaR103);
        flags |= ((lumaFlags_[rc] | lumaFlags_[gc] | lumaFlags_[bc]) & kLumaOutside) != 0 ? kRgbOutside : 0u;
        flags |= (r < kGamutLow || r > kGamutHigh || g < kGamutLow || g > kGamutHigh || b < kGamutLow ||
                  b > kGamutHigh)
                     ? kGamut
                     : 0u;
        flags |= (y < kLumaLow || y > kLumaHigh) ? kLumaR103 : 0u;
        count(flags);
        minY_ = std::min(minY_, y);
        maxY_ = std::max(maxY_, y);
        if (collect) {
            collectPoint(x, y, kChromaZeroQ + mul(cbFromBy_, b - y), kChromaZeroQ + mul(crFromRy_, r - y), r,
                         g, b);
        }
    }

    void finish() {
        LevelStats& s = out_.levels;
        s.pixels = counts_[kCountPixels];
        s.lumaOutside = counts_[0];
        s.chromaOutside = counts_[1];
        s.rgbOutside = counts_[2];
        s.reservedCodes = counts_[3];
        s.gamutErrors = counts_[4];
        s.lumaR103Errors = counts_[5];
        if (s.pixels > 0) {
            s.lumaMinPct = percent(minY_);
            s.lumaMaxPct = percent(maxY_);
        }
    }

    // Waveform oder Vektorskop angefordert (sonst nur Pegelprüfung)
    bool collects() const { return components_ != 0; }

  private:
    enum Flag : uint32_t {
        kLumaOutside = 1u << 0,
        kChromaOutside = 1u << 1,
        kRgbOutside = 1u << 2,
        kReserved = 1u << 3,
        kGamut = 1u << 4,
        kLumaR103 = 1u << 5,
    };
    static constexpr size_t kCountPixels = 6;

    void count(uint32_t flags) {
        ++counts_[kCountPixels];
        if (flags != 0) {
            for (size_t i = 0; i < 6; ++i) {
                counts_[i] += (flags >> i) & 1u;
            }
        }
    }

    void collectPoint(uint32_t x, int32_t y, int32_t cb, int32_t cr, int32_t r, int32_t g, int32_t b) {
        const size_t col = colOf_[x];
        const int32_t values[6] = {y, cb, cr, r, g, b};
        for (uint32_t k = 0; k < activeCount_; ++k) {
            const uint32_t i = active_[k];
            uint16_t& bin = wavePtr_[i][static_cast<size_t>(level(values[i])) * out_.columns + col];
            bin = static_cast<uint16_t>(bin + (bin != 0xFFFF));
        }
        if ((components_ & kScopeVector) != 0) {
            constexpr int32_t half = ScopeResult::kVectorSize / 2;
            // Q4 → Code (/16), Code → Bin (/2)
            const int32_t vx = half + (((cb - kChromaZeroQ) * gain_) >> 5);
            const int32_t vy = half - (((cr - kChromaZeroQ) * gain_) >> 5);
            if (vx >= 0 && vx < static_cast<int32_t>(ScopeResult::kVectorSize) && vy >= 0 &&
                vy < static_cast<int32_t>(ScopeResult::kVectorSize)) {
                ++out_.vector[static_cast<size_t>(vy) * ScopeResult::kVectorSize + static_cast<size_t>(vx)];
            }
        }
    }

    static int32_t mul(int32_t coeff, int32_t v) {
        return static_cast<int32_t>((static_cast<int64_t>(coeff) * v) >> 16);
    }
    static uint32_t level(int32_t q) {
        return static_cast<uint32_t>(std::clamp<int32_t>((q + kQ / 2) >> 4, 0, ScopeResult::kLevels - 1));
    }
    static double percent(int32_t q) { return (static_cast<double>(q) / kQ - 64.0) / kLumaSpan * 100.0; }

    ScopeResult& out_;
    unsigned components_;
    int32_t gain_;
    std::vector<uint16_t> colOf_;
    std::vector<int32_t> lumaLut_;
    std::vector<int32_t> chromaLut_;
    std::vector<uint8_t> lumaFlags_;   // je Code: Nennbereich, Sperrwert, R 103 (Y')
    std::vector<uint8_t> chromaFlags_; // je Code: Nennbereich, Sperrwert (Cb, Cr)
    uint64_t counts_[7] = {};
    uint16_t* wavePtr_[6] = {};
    uint32_t active_[6] = {};
    uint32_t activeCount_ = 0;
    int32_t rFromCr_ = 0, bFromCb_ = 0, gFromCb_ = 0, gFromCr_ = 0;
    int32_t yFromR_ = 0, yFromG_ = 0, yFromB_ = 0, cbFromBy_ = 0, crFromRy_ = 0;
    int32_t minY_ = std::numeric_limits<int32_t>::max();
    int32_t maxY_ = std::numeric_limits<int32_t>::min();
};

bool valid(const ScopeFrame& f) {
    if (f.width < 2 || f.height == 0 || f.width > 65535) {
        return false;
    }
    switch (f.layout) {
    case ScopeLayout::Rfc4175Ycbcr422_10:
    case ScopeLayout::Uyvy8:
        return f.data != nullptr && f.width % 2 == 0;
    case ScopeLayout::Bgra8:
        return f.data != nullptr;
    case ScopeLayout::PlanarYcbcr422:
        if (f.width % 2 != 0) {
            return false;
        }
        [[fallthrough]];
    case ScopeLayout::PlanarYcbcr444:
    case ScopeLayout::PlanarRgb:
        return f.planes[0] != nullptr && f.planes[1] != nullptr && f.planes[2] != nullptr && f.depth >= 8 &&
               f.depth <= 16;
    }
    return false;
}

int depthOf(const ScopeFrame& f) {
    switch (f.layout) {
    case ScopeLayout::Rfc4175Ycbcr422_10:
        return 10;
    case ScopeLayout::Uyvy8:
    case ScopeLayout::Bgra8:
        return 8;
    default:
        return f.depth;
    }
}

uint8_t intensity(uint64_t count, double logRef) {
    if (count == 0) {
        return 0;
    }
    // Mindesthelligkeit 48, damit einzelne Bildpunkte sichtbar bleiben (wie das Nachleuchten am Röhrengerät)
    const double v = 48.0 + 207.0 * std::log1p(static_cast<double>(count)) / logRef;
    return static_cast<uint8_t>(std::min<long>(255, std::lround(v)));
}

} // namespace

bool analyzeScope(const ScopeFrame& frame, const ColorInfo& color, const ScopeRequest& request,
                  ScopeResult& out) {
    if (!valid(frame)) {
        return false;
    }
    const int depth = depthOf(frame);
    Accumulator acc(frame, color, request, depth, out);
    const uint32_t w = frame.width;
    const auto collectRow = [&](uint32_t row) {
        return acc.collects() && (request.line < 0 || static_cast<uint32_t>(request.line) == row);
    };

    switch (frame.layout) {
    case ScopeLayout::Rfc4175Ycbcr422_10: {
        const size_t stride = frame.stride != 0 ? frame.stride : static_cast<size_t>(w / 2) * 5;
        for (uint32_t row = 0; row < frame.height; ++row) {
            const uint8_t* g = frame.data + static_cast<size_t>(row) * stride;
            const bool collect = collectRow(row);
            for (uint32_t x = 0; x < w; x += 2, g += 5) {
                const uint32_t cb = (g[0] << 2) | (g[1] >> 6);
                const uint32_t y0 = ((g[1] & 0x3F) << 4) | (g[2] >> 4);
                const uint32_t cr = ((g[2] & 0x0F) << 6) | (g[3] >> 2);
                const uint32_t y1 = ((g[3] & 0x03) << 8) | g[4];
                const auto c = acc.chroma(cb, cr);
                acc.luma(x, collect, y0, c);
                acc.luma(x + 1, collect, y1, c);
            }
        }
        break;
    }
    case ScopeLayout::Uyvy8: {
        const size_t stride = frame.stride != 0 ? frame.stride : static_cast<size_t>(w) * 2;
        for (uint32_t row = 0; row < frame.height; ++row) {
            const uint8_t* g = frame.data + static_cast<size_t>(row) * stride;
            const bool collect = collectRow(row);
            for (uint32_t x = 0; x < w; x += 2, g += 4) {
                const auto c = acc.chroma(g[0], g[2]);
                acc.luma(x, collect, g[1], c);
                acc.luma(x + 1, collect, g[3], c);
            }
        }
        break;
    }
    case ScopeLayout::Bgra8: {
        const size_t stride = frame.stride != 0 ? frame.stride : static_cast<size_t>(w) * 4;
        for (uint32_t row = 0; row < frame.height; ++row) {
            const uint8_t* p = frame.data + static_cast<size_t>(row) * stride;
            const bool collect = collectRow(row);
            for (uint32_t x = 0; x < w; ++x, p += 4) {
                acc.rgb(x, collect, p[2], p[1], p[0]);
            }
        }
        break;
    }
    case ScopeLayout::PlanarYcbcr422:
    case ScopeLayout::PlanarYcbcr444:
    case ScopeLayout::PlanarRgb: {
        const bool half = frame.layout == ScopeLayout::PlanarYcbcr422;
        const uint32_t cw = half ? w / 2 : w;
        const uint32_t mask = (1u << depth) - 1;
        for (uint32_t row = 0; row < frame.height; ++row) {
            const uint16_t* a = frame.planes[0] + static_cast<size_t>(row) * w;
            const uint16_t* b = frame.planes[1] + static_cast<size_t>(row) * cw;
            const uint16_t* c = frame.planes[2] + static_cast<size_t>(row) * cw;
            const bool collect = collectRow(row);
            if (frame.layout == ScopeLayout::PlanarRgb) {
                for (uint32_t x = 0; x < w; ++x) {
                    acc.rgb(x, collect, a[x] & mask, b[x] & mask, c[x] & mask);
                }
            } else if (half) {
                for (uint32_t x = 0; x < w; x += 2) {
                    const auto ch = acc.chroma(b[x / 2] & mask, c[x / 2] & mask);
                    acc.luma(x, collect, a[x] & mask, ch);
                    acc.luma(x + 1, collect, a[x + 1] & mask, ch);
                }
            } else {
                for (uint32_t x = 0; x < w; ++x) {
                    acc.luma(x, collect, a[x] & mask, acc.chroma(b[x] & mask, c[x] & mask));
                }
            }
        }
        break;
    }
    }
    acc.finish();
    return true;
}

unsigned scopeComponents(ScopeView view) {
    switch (view) {
    case ScopeView::Luma:
        return kScopeY;
    case ScopeView::YcbcrParade:
        return kScopeY | kScopeCb | kScopeCr;
    case ScopeView::RgbParade:
    case ScopeView::RgbOverlay:
        return kScopeR | kScopeG | kScopeB;
    case ScopeView::Vector:
        return kScopeVector;
    }
    return 0;
}

ScopeImage renderScope(const ScopeResult& result, ScopeView view, uint32_t rows) {
    ScopeImage img;
    if (view == ScopeView::Vector) {
        if (result.vector.empty()) {
            return img;
        }
        img.width = img.height = ScopeResult::kVectorSize;
        const uint32_t peak = *std::max_element(result.vector.begin(), result.vector.end());
        const double logRef = std::log1p(std::max<double>(1, peak));
        img.data.resize(result.vector.size());
        for (size_t i = 0; i < result.vector.size(); ++i) {
            img.data[i] = intensity(result.vector[i], logRef);
        }
        return img;
    }

    const uint32_t cols = result.columns;
    rows = std::clamp<uint32_t>(rows, 16, ScopeResult::kLevels);
    std::vector<size_t> parts; // Indizes in result.wave
    if (view == ScopeView::Luma) {
        parts = {0};
    } else if (view == ScopeView::YcbcrParade) {
        parts = {0, 1, 2};
    } else {
        parts = {3, 4, 5};
    }
    for (size_t p : parts) {
        if (result.wave[p].empty()) {
            return img;
        }
    }
    const bool parade = view == ScopeView::YcbcrParade || view == ScopeView::RgbParade;
    const bool overlay = view == ScopeView::RgbOverlay;
    const uint32_t section = parade ? std::max<uint32_t>(1, cols / 3) : cols;
    img.width = parade ? section * 3 : cols;
    img.height = rows;
    img.channels = overlay ? 3 : 1;

    // Zähler je Zielpunkt sammeln (mehrere Pegel bzw. Spalten fallen zusammen)
    std::vector<uint32_t> sums(static_cast<size_t>(img.width) * rows * img.channels, 0);
    for (size_t k = 0; k < parts.size(); ++k) {
        const auto& wave = result.wave[parts[k]];
        for (uint32_t level = 0; level < ScopeResult::kLevels; ++level) {
            const uint32_t row = (ScopeResult::kLevels - 1 - level) * rows / ScopeResult::kLevels;
            const uint16_t* src = wave.data() + static_cast<size_t>(level) * cols;
            for (uint32_t col = 0; col < cols; ++col) {
                if (src[col] == 0) {
                    continue;
                }
                uint32_t x = col;
                uint32_t channel = 0;
                if (parade) {
                    x = static_cast<uint32_t>(k) * section +
                        static_cast<uint32_t>(static_cast<uint64_t>(col) * section / cols);
                } else if (overlay) {
                    channel = static_cast<uint32_t>(k);
                }
                sums[(static_cast<size_t>(row) * img.width + x) * img.channels + channel] += src[col];
            }
        }
    }
    const uint32_t peak = *std::max_element(sums.begin(), sums.end());
    const double logRef = std::log1p(std::max<double>(1, peak));
    img.data.resize(sums.size());
    for (size_t i = 0; i < sums.size(); ++i) {
        img.data[i] = intensity(sums[i], logRef);
    }
    return img;
}

ColorInfo ndiColorInfo(uint32_t width, uint32_t height, bool bgra) {
    ColorInfo c;
    if (width <= 720 && height <= 576) {
        c.colorimetry = Colorimetry::Bt601;
    } else if (width <= 1920 && height <= 1080) {
        c.colorimetry = Colorimetry::Bt709;
    } else {
        c.colorimetry = Colorimetry::Bt2020;
    }
    c.transfer = TransferCharacteristic::Sdr;
    c.range = bgra ? SignalRange::Full : SignalRange::Narrow;
    return c;
}

} // namespace st2110

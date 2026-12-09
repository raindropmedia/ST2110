#include "core/TestSignal.h"

#include "core/Preview.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>

namespace st2110 {
namespace {

void packPair(uint8_t* p, const Ycbcr10& a, const Ycbcr10& b) {
    // Cb und Cr aus dem Mittel beider Bildpunkte (4:2:2)
    const uint16_t cb = static_cast<uint16_t>((a.cb + b.cb + 1) / 2);
    const uint16_t cr = static_cast<uint16_t>((a.cr + b.cr + 1) / 2);
    const uint16_t y0 = a.y;
    const uint16_t y1 = b.y;
    p[0] = static_cast<uint8_t>(cb >> 2);
    p[1] = static_cast<uint8_t>(((cb & 0x3) << 6) | (y0 >> 4));
    p[2] = static_cast<uint8_t>(((y0 & 0xF) << 4) | (cr >> 6));
    p[3] = static_cast<uint8_t>(((cr & 0x3F) << 2) | (y1 >> 8));
    p[4] = static_cast<uint8_t>(y1 & 0xFF);
}

// Wandelt eine RGB-Zeile (width Bildpunkte) in eine RFC-4175-Zeile.
std::vector<uint8_t> packLine(const uint8_t* rgb, uint32_t width) {
    std::vector<uint8_t> line(static_cast<size_t>(width / 2) * 5);
    for (uint32_t x = 0; x + 1 < width; x += 2) {
        const uint8_t* p = rgb + static_cast<size_t>(x) * 3;
        packPair(line.data() + static_cast<size_t>(x / 2) * 5, rgbToYcbcr709(p[0], p[1], p[2]),
                 rgbToYcbcr709(p[3], p[4], p[5]));
    }
    return line;
}

} // namespace

Ycbcr10 rgbToYcbcr709(uint8_t r, uint8_t g, uint8_t b) {
    const double rn = r / 255.0;
    const double gn = g / 255.0;
    const double bn = b / 255.0;
    const double y = 0.2126 * rn + 0.7152 * gn + 0.0722 * bn;
    const double pb = (bn - y) / 1.8556;
    const double pr = (rn - y) / 1.5748;
    const auto clamp10 = [](double v, int lo, int hi) {
        return static_cast<uint16_t>(std::clamp(static_cast<int>(std::lround(v)), lo, hi));
    };
    return Ycbcr10{clamp10(64 + 876 * y, 64, 940), clamp10(512 + 896 * pb, 64, 960),
                   clamp10(512 + 896 * pr, 64, 960)};
}

TestPatternGenerator::TestPatternGenerator(uint32_t width, uint32_t height, bool interlaced,
                                           TestPattern pattern)
    : width_(width & ~1u), height_(height), interlaced_(interlaced),
      lineBytes_(static_cast<size_t>(width_ / 2) * 5) {
    if (pattern != TestPattern::Bars75) {
        generic_ = std::make_unique<PixelPatternGenerator>(PixelFormat{Sampling::Ycbcr422, 10}, width_,
                                                           height_, interlaced_, pattern);
        return;
    }
    // Gleiche Aufteilung wie renderTestPattern(): Balken bis 2/3, Treppe bis 5/6, darunter dunkel.
    barsEnd_ = height_ * 2 / 3;
    rampEnd_ = height_ * 5 / 6;
    box_ = std::max<uint32_t>(4, height_ / 6) & ~1u;
    boxY_ = barsEnd_ + (rampEnd_ - barsEnd_ - std::min(box_, rampEnd_ - barsEnd_)) / 2;

    // Musterzeilen aus der Vorschau-Funktion holen (ein Bild mit kleiner Höhe genügt nicht, weil die
    // Bänder relativ zur Höhe liegen; deshalb je Band eine Zeile des vollen Bildes rendern).
    PreviewImage image;
    renderTestPattern(image, width_, height_, 0.5, 0, false); // t = 0,5: kein Blitz, Quadrat in der Mitte
    const auto rowOf = [&](uint32_t y) { return image.rgb.data() + static_cast<size_t>(y) * width_ * 3; };
    barsLine_ = packLine(rowOf(0), width_);
    // Treppe: eine Zeile oberhalb des Quadrats
    rampLine_ = packLine(rowOf(barsEnd_), width_);
    bottomLine_ = packLine(rowOf(height_ - 1), width_);
    PreviewImage flash;
    renderTestPattern(flash, width_, height_, 0.0, 0, false); // t = 0: Blitz an
    flashLine_ = packLine(flash.rgb.data() + static_cast<size_t>(height_ - 1) * width_ * 3, width_);
    boxPair_.resize(5);
    const Ycbcr10 c = rgbToYcbcr709(235, 64, 32);
    packPair(boxPair_.data(), c, c);
}

TestPatternGenerator::~TestPatternGenerator() = default;

TestPatternGenerator::Band TestPatternGenerator::bandOf(uint32_t line) const {
    if (line < barsEnd_) {
        return Band::Bars;
    }
    return line < rampEnd_ ? Band::Ramp : Band::Bottom;
}

void TestPatternGenerator::render(uint8_t* dst, size_t linesize, double t, bool secondField,
                                  uint64_t frameIndex) const {
    if (generic_) {
        if (linesize == lineBytes_) {
            generic_->render(dst, t, secondField, frameIndex);
            return;
        }
        std::vector<uint8_t> packed(generic_->frameBytes());
        generic_->render(packed.data(), t, secondField, frameIndex);
        for (uint32_t i = 0; i < linesPerFrame(); ++i) {
            std::memcpy(dst + i * linesize, packed.data() + i * lineBytes_, lineBytes_);
        }
        return;
    }
    const bool flash = std::fmod(t, 1.0) < 0.08;
    const double phase = std::fmod(t * 0.25, 1.0);
    const uint32_t boxX = static_cast<uint32_t>(phase * (width_ - box_)) & ~1u;
    const uint32_t lines = linesPerFrame();
    for (uint32_t i = 0; i < lines; ++i) {
        const uint32_t y = interlaced_ ? 2 * i + (secondField ? 1 : 0) : i;
        uint8_t* row = dst + i * linesize;
        switch (bandOf(y)) {
        case Band::Bars:
            std::memcpy(row, barsLine_.data(), lineBytes_);
            break;
        case Band::Ramp:
            std::memcpy(row, rampLine_.data(), lineBytes_);
            break;
        case Band::Bottom:
            std::memcpy(row, (flash ? flashLine_ : bottomLine_).data(), lineBytes_);
            break;
        }
        if (y >= boxY_ && y < boxY_ + box_) {
            for (uint32_t x = boxX; x < boxX + box_ && x + 1 < width_; x += 2) {
                std::memcpy(row + static_cast<size_t>(x / 2) * 5, boxPair_.data(), 5);
            }
        }
    }
}

namespace {

// Schreibt Werte mit fester Bitbreite, höchstwertiges Bit zuerst.
class BitWriter {
  public:
    explicit BitWriter(uint8_t* dst) : dst_(dst) {}
    void put(uint32_t value, int bits) {
        for (int i = bits - 1; i >= 0; --i) {
            if (fill_ == 0) {
                dst_[pos_] = 0;
            }
            dst_[pos_] = static_cast<uint8_t>(dst_[pos_] | (((value >> i) & 1u) << (7 - fill_)));
            if (++fill_ == 8) {
                fill_ = 0;
                ++pos_;
            }
        }
    }
    size_t bytes() const { return pos_ + (fill_ != 0 ? 1 : 0); }

  private:
    uint8_t* dst_;
    size_t pos_ = 0;
    int fill_ = 0;
};

struct Rgb8 {
    uint8_t r, g, b;
};

// Komponenten eines Bildpunkts in der Tiefe des Formats: YCbCr (begrenzter Bereich, BT.709) oder RGB (voll).
struct Comps {
    uint32_t a; // Y bzw. R
    uint32_t b; // Cb bzw. G
    uint32_t c; // Cr bzw. B
};

Comps toComps(const PixelFormat& pf, const Rgb8& p) {
    const int shift = pf.depth - 8;
    if (pf.sampling == Sampling::Rgb) {
        const uint32_t maxValue = (1u << pf.depth) - 1;
        auto scale = [&](uint8_t v) { return static_cast<uint32_t>((v * maxValue + 127) / 255); };
        return Comps{scale(p.r), scale(p.g), scale(p.b)};
    }
    const double rn = p.r / 255.0;
    const double gn = p.g / 255.0;
    const double bn = p.b / 255.0;
    const double y = 0.2126 * rn + 0.7152 * gn + 0.0722 * bn;
    const double pb = (bn - y) / 1.8556;
    const double pr = (rn - y) / 1.5748;
    const double unit = static_cast<double>(1u << shift);
    auto q = [&](double v, int lo, int hi) {
        return static_cast<uint32_t>(
            std::clamp(static_cast<int>(std::lround(v * unit)), lo << shift, hi << shift));
    };
    return Comps{q(16 + 219 * y, 16, 235), q(128 + 224 * pb, 16, 240), q(128 + 224 * pr, 16, 240)};
}

Comps average(const Comps& a, const Comps& b) {
    return Comps{(a.a + b.a + 1) / 2, (a.b + b.b + 1) / 2, (a.c + b.c + 1) / 2};
}

Comps toComps(const PixelFormat& pf, const Rgb16& p) {
    if (pf.sampling == Sampling::Rgb) {
        const uint64_t maxValue = (1ull << pf.depth) - 1;
        auto scale = [&](uint16_t v) { return static_cast<uint32_t>((v * maxValue + 32767) / 65535); };
        return Comps{scale(p.r), scale(p.g), scale(p.b)};
    }
    const int shift = pf.depth - 8;
    const double rn = p.r / 65535.0;
    const double gn = p.g / 65535.0;
    const double bn = p.b / 65535.0;
    const double y = 0.2126 * rn + 0.7152 * gn + 0.0722 * bn;
    const double pb = (bn - y) / 1.8556;
    const double pr = (rn - y) / 1.5748;
    const double unit = static_cast<double>(1u << shift);
    auto q = [&](double v, int lo, int hi) {
        return static_cast<uint32_t>(
            std::clamp(static_cast<int>(std::lround(v * unit)), lo << shift, hi << shift));
    };
    return Comps{q(16 + 219 * y, 16, 235), q(128 + 224 * pb, 16, 240), q(128 + 224 * pr, 16, 240)};
}

template <typename Px>
void convertRow(const PixelFormat& pf, const Px* row, uint32_t width, std::vector<Comps>& out) {
    out.resize(width);
    for (uint32_t x = 0; x < width; ++x) {
        out[x] = toComps(pf, row[x]);
    }
}

// Packt eine Einheitszeile: row0 (und bei 4:2:0 row1) sind Zeilen mit width Bildpunkten in Komponenten.
void packUnit(const PixelFormat& pf, const Comps* row0, const Comps* row1, uint32_t width, uint8_t* out) {
    BitWriter w(out);
    const int d = pf.depth;
    switch (pf.sampling) {
    case Sampling::Ycbcr422:
        for (uint32_t x = 0; x < width; x += 2) {
            const Comps a = row0[x];
            const Comps b = row0[x + 1];
            const Comps c = average(a, b);
            w.put(c.b, d);
            w.put(a.a, d);
            w.put(c.c, d);
            w.put(b.a, d);
        }
        break;
    case Sampling::Ycbcr444:
    case Sampling::Rgb:
        for (uint32_t x = 0; x < width; ++x) {
            const Comps a = row0[x];
            // YCbCr: Cb Y Cr; RGB: R G B
            if (pf.sampling == Sampling::Rgb) {
                w.put(a.a, d);
                w.put(a.b, d);
                w.put(a.c, d);
            } else {
                w.put(a.b, d);
                w.put(a.a, d);
                w.put(a.c, d);
            }
        }
        break;
    case Sampling::Ycbcr420:
        for (uint32_t x = 0; x < width; x += 2) {
            const Comps a00 = row0[x];
            const Comps a01 = row0[x + 1];
            const Comps a10 = row1[x];
            const Comps a11 = row1[x + 1];
            const Comps c = average(average(a00, a01), average(a10, a11));
            w.put(a00.a, d);
            w.put(a01.a, d);
            w.put(a10.a, d);
            w.put(a11.a, d);
            w.put(c.b, d);
            w.put(c.c, d);
        }
        break;
    }
}

} // namespace

PixelPatternGenerator::PixelPatternGenerator(const PixelFormat& format, uint32_t width, uint32_t height,
                                             bool interlaced, TestPattern pattern)
    : pattern_(pattern), format_(format), width_(width), height_(height), interlaced_(interlaced) {
    rowsPerUnit_ = format.sampling == Sampling::Ycbcr420 ? 2 : 1;
    // Spalten je Pixelgruppe in einer Einheitszeile (4:2:0: eine Gruppe deckt rowsPerUnit_ Zeilen ab)
    align_ = format.pgroupPixels() / rowsPerUnit_;
    unitRows_ = (interlaced ? height / 2 : height) / rowsPerUnit_;
    lineBytes_ = static_cast<size_t>(width / format.pgroupPixels()) * format.pgroupBytes();
    // Eine Einheit = rowsPerUnit_ Pufferzeilen (bei 4:2:0 zwei Pufferzeilen je Blockzeile aus zwei
    // Bildzeilen)
    unitBytes_ = lineBytes_ * rowsPerUnit_;
    // Bänder wie TestPatternGenerator (Höhen in Bildzeilen); bei 4:2:0 auf Blockzeilen gerundet
    barsEnd_ = height * 2 / 3;
    rampEnd_ = height * 5 / 6;
    if (rowsPerUnit_ == 2) {
        barsEnd_ &= ~1u;
        rampEnd_ &= ~1u;
    }
    // Quadrat: Breite ein Vielfaches der Pixelgruppe, Höhe ein Vielfaches der Einheit
    const uint32_t step = std::lcm(align_, rowsPerUnit_);
    box_ = std::max<uint32_t>(step, (std::max<uint32_t>(4, height / 6) / step) * step);
    boxY_ = barsEnd_ + (rampEnd_ - barsEnd_ - std::min(box_, rampEnd_ - barsEnd_)) / 2;
    if (rowsPerUnit_ == 2) {
        boxY_ &= ~1u;
    }

    if (pattern_ == TestPattern::Bars75) {
        PreviewImage image;
        renderTestPattern(image, width, height, 0.5, 0, false);
        PreviewImage flash;
        renderTestPattern(flash, width, height, 0.0, 0, false);
        std::vector<Comps> c0;
        std::vector<Comps> c1;
        auto unit = [&](const PreviewImage& img, uint32_t y) {
            const auto rowOf = [&](uint32_t line) {
                return reinterpret_cast<const Rgb8*>(img.rgb.data() + static_cast<size_t>(line) * width * 3);
            };
            convertRow(format, rowOf(y), width, c0);
            convertRow(format, rowOf(std::min(y + rowsPerUnit_ - 1, height - 1)), width, c1);
            std::vector<uint8_t> out(unitBytes_);
            packUnit(format, c0.data(), c1.data(), width, out.data());
            return out;
        };
        barsUnit_ = unit(image, 0);
        rampUnit_ = unit(image, barsEnd_);
        bottomUnit_ = unit(image, height - rowsPerUnit_);
        flashUnit_ = unit(flash, height - rowsPerUnit_);
    } else {
        buildFrame();
    }

    // Pixelgruppen in den Farben der Rechtecke (Quadrat, Bildzähler): eine Zeile (bei 4:2:0 zwei) aus lauter
    // gleichen Bildpunkten
    const Rgb8 colors[3] = {{0, 0, 0}, {255, 255, 255}, {235, 64, 32}};
    for (int i = 0; i < 3; ++i) {
        std::vector<Comps> row(align_, toComps(format, colors[i]));
        overlayGroups_[i].assign(format.pgroupBytes(), 0);
        packUnit(format, row.data(), row.data(), align_, overlayGroups_[i].data());
    }
    boxGroup_ = overlayGroups_[static_cast<int>(OverlayColor::Box)];
}

void PixelPatternGenerator::buildFrame() {
    const uint32_t units = height_ / rowsPerUnit_;
    frame_.assign(unitBytes_ * units, 0);
    std::vector<Rgb16> r0(width_);
    std::vector<Rgb16> r1(width_);
    std::vector<Comps> c0;
    std::vector<Comps> c1;
    for (uint32_t u = 0; u < units; ++u) {
        const uint32_t y = u * rowsPerUnit_;
        patternRow(pattern_, width_, height_, y, r0.data());
        convertRow(format_, r0.data(), width_, c0);
        if (rowsPerUnit_ == 2) {
            patternRow(pattern_, width_, height_, y + 1, r1.data());
            convertRow(format_, r1.data(), width_, c1);
        } else {
            c1 = c0;
        }
        packUnit(format_, c0.data(), c1.data(), width_, frame_.data() + u * unitBytes_);
    }
}

void PixelPatternGenerator::fillRect(uint8_t* dst, const OverlayRect& rect, bool secondField) const {
    const auto& group = overlayGroups_[static_cast<int>(rect.color)];
    const size_t groupBytes = format_.pgroupBytes();
    for (uint32_t y = rect.y; y < rect.y + rect.h; ++y) {
        uint32_t u = y;
        if (interlaced_) {
            if ((y & 1u) != (secondField ? 1u : 0u)) {
                continue;
            }
            u = y >> 1;
        } else if (rowsPerUnit_ == 2) {
            if ((y & 1u) != 0) {
                continue;
            }
            u = y >> 1;
        }
        if (u >= unitRows_) {
            continue;
        }
        uint8_t* row = dst + u * unitBytes_;
        for (uint32_t x = rect.x; x < rect.x + rect.w; x += align_) {
            std::memcpy(row + static_cast<size_t>(x / align_) * groupBytes, group.data(), groupBytes);
        }
    }
}

uint32_t PixelPatternGenerator::unitsPerFrame() const {
    return unitRows_;
}

void PixelPatternGenerator::render(uint8_t* dst, double t, bool secondField, uint64_t frameIndex) const {
    if (pattern_ != TestPattern::Bars75) {
        for (uint32_t u = 0; u < unitRows_; ++u) {
            const uint32_t y = interlaced_ ? 2 * u + (secondField ? 1 : 0) : u * rowsPerUnit_;
            std::memcpy(dst + u * unitBytes_,
                        frame_.data() + static_cast<size_t>(y / rowsPerUnit_) * unitBytes_, unitBytes_);
        }
        if (pattern_ == TestPattern::Counter) {
            counterOverlay(rects_, width_, height_, frameIndex, t, align_,
                           std::lcm(rowsPerUnit_, interlaced_ ? 2u : 1u));
            for (const auto& rect : rects_) {
                fillRect(dst, rect, secondField);
            }
        }
        return;
    }
    const bool flash = std::fmod(t, 1.0) < 0.08;
    const double phase = std::fmod(t * 0.25, 1.0);
    const uint32_t boxX = (static_cast<uint32_t>(phase * (width_ - box_)) / align_) * align_;
    const size_t groupBytes = format_.pgroupBytes();
    for (uint32_t u = 0; u < unitRows_; ++u) {
        // Bildzeile der Einheit: bei Zeilensprung jede zweite Zeile des Vollbilds
        const uint32_t y = interlaced_ ? 2 * u + (secondField ? 1 : 0) : u * rowsPerUnit_;
        uint8_t* row = dst + u * unitBytes_;
        const std::vector<uint8_t>* src;
        if (y < barsEnd_) {
            src = &barsUnit_;
        } else if (y < rampEnd_) {
            src = &rampUnit_;
        } else {
            src = flash ? &flashUnit_ : &bottomUnit_;
        }
        std::memcpy(row, src->data(), unitBytes_);
        if (y >= boxY_ && y < boxY_ + box_) {
            // Quadrat: Pixelgruppen der Einheitszeile überschreiben
            for (uint32_t x = boxX; x < boxX + box_ && x < width_; x += align_) {
                std::memcpy(row + static_cast<size_t>(x / align_) * groupBytes, boxGroup_.data(), groupBytes);
            }
        }
    }
}

PlanarPatternGenerator::PlanarPatternGenerator(uint32_t width, uint32_t height, bool interlaced, int depth,
                                               TestPattern pattern)
    : width_(width & ~1u), height_(height), interlaced_(interlaced), depth_(depth), pattern_(pattern) {
    barsEnd_ = height * 2 / 3;
    rampEnd_ = height * 5 / 6;
    box_ = std::max<uint32_t>(4, height / 6) & ~1u;
    boxY_ = barsEnd_ + (rampEnd_ - barsEnd_ - std::min(box_, rampEnd_ - barsEnd_)) / 2;
    const PixelFormat pf{Sampling::Ycbcr422, depth};
    if (pattern_ != TestPattern::Bars75) {
        fullY_.resize(static_cast<size_t>(width_) * height);
        fullCb_.resize(static_cast<size_t>(width_ / 2) * height);
        fullCr_.resize(static_cast<size_t>(width_ / 2) * height);
        std::vector<Rgb16> row(width_);
        std::vector<Comps> comps;
        for (uint32_t y = 0; y < height; ++y) {
            patternRow(pattern_, width_, height, y, row.data());
            convertRow(pf, row.data(), width_, comps);
            for (uint32_t x = 0; x < width_; x += 2) {
                const Comps c = average(comps[x], comps[x + 1]);
                fullY_[static_cast<size_t>(y) * width_ + x] = static_cast<uint16_t>(comps[x].a);
                fullY_[static_cast<size_t>(y) * width_ + x + 1] = static_cast<uint16_t>(comps[x + 1].a);
                fullCb_[static_cast<size_t>(y) * (width_ / 2) + x / 2] = static_cast<uint16_t>(c.b);
                fullCr_[static_cast<size_t>(y) * (width_ / 2) + x / 2] = static_cast<uint16_t>(c.c);
            }
        }
        const Rgb8 colors[3] = {{0, 0, 0}, {255, 255, 255}, {235, 64, 32}};
        for (int i = 0; i < 3; ++i) {
            const Comps c = toComps(pf, colors[i]);
            overlay_[i][0] = static_cast<uint16_t>(c.a);
            overlay_[i][1] = static_cast<uint16_t>(c.b);
            overlay_[i][2] = static_cast<uint16_t>(c.c);
        }
        return;
    }
    PreviewImage image;
    renderTestPattern(image, width_, height, 0.5, 0, false);
    PreviewImage flash;
    renderTestPattern(flash, width_, height, 0.0, 0, false);
    auto build = [&](const PreviewImage& img, uint32_t y) {
        Line line;
        line.y.resize(width_);
        line.cb.resize(width_ / 2);
        line.cr.resize(width_ / 2);
        const auto* row = reinterpret_cast<const Rgb8*>(img.rgb.data() + static_cast<size_t>(y) * width_ * 3);
        for (uint32_t x = 0; x < width_; x += 2) {
            const Comps a = toComps(pf, row[x]);
            const Comps b = toComps(pf, row[x + 1]);
            const Comps c = average(a, b);
            line.y[x] = static_cast<uint16_t>(a.a);
            line.y[x + 1] = static_cast<uint16_t>(b.a);
            line.cb[x / 2] = static_cast<uint16_t>(c.b);
            line.cr[x / 2] = static_cast<uint16_t>(c.c);
        }
        return line;
    };
    bars_ = build(image, 0);
    ramp_ = build(image, barsEnd_);
    bottom_ = build(image, height - 1);
    flash_ = build(flash, height - 1);
    const Comps box = toComps(pf, Rgb8{235, 64, 32});
    boxY16_ = static_cast<uint16_t>(box.a);
    boxCb_ = static_cast<uint16_t>(box.b);
    boxCr_ = static_cast<uint16_t>(box.c);
}

void PlanarPatternGenerator::render(uint16_t* y, uint16_t* cb, uint16_t* cr, double t, bool secondField,
                                    uint64_t frameIndex) const {
    if (pattern_ != TestPattern::Bars75) {
        const uint32_t lines = linesPerFrame();
        for (uint32_t i = 0; i < lines; ++i) {
            const uint32_t row = interlaced_ ? 2 * i + (secondField ? 1 : 0) : i;
            std::memcpy(y + static_cast<size_t>(i) * width_,
                        fullY_.data() + static_cast<size_t>(row) * width_, width_ * sizeof(uint16_t));
            std::memcpy(cb + static_cast<size_t>(i) * (width_ / 2),
                        fullCb_.data() + static_cast<size_t>(row) * (width_ / 2),
                        (width_ / 2) * sizeof(uint16_t));
            std::memcpy(cr + static_cast<size_t>(i) * (width_ / 2),
                        fullCr_.data() + static_cast<size_t>(row) * (width_ / 2),
                        (width_ / 2) * sizeof(uint16_t));
        }
        if (pattern_ == TestPattern::Counter) {
            counterOverlay(rects_, width_, height_, frameIndex, t, 2, interlaced_ ? 2 : 1);
            for (const auto& rect : rects_) {
                const auto* c = overlay_[static_cast<int>(rect.color)];
                for (uint32_t line = rect.y; line < rect.y + rect.h; ++line) {
                    uint32_t i = line;
                    if (interlaced_) {
                        if ((line & 1u) != (secondField ? 1u : 0u)) {
                            continue;
                        }
                        i = line >> 1;
                    }
                    if (i >= lines) {
                        continue;
                    }
                    uint16_t* dy = y + static_cast<size_t>(i) * width_;
                    uint16_t* dcb = cb + static_cast<size_t>(i) * (width_ / 2);
                    uint16_t* dcr = cr + static_cast<size_t>(i) * (width_ / 2);
                    for (uint32_t x = rect.x; x < rect.x + rect.w; x += 2) {
                        dy[x] = dy[x + 1] = c[0];
                        dcb[x / 2] = c[1];
                        dcr[x / 2] = c[2];
                    }
                }
            }
        }
        return;
    }
    const bool flash = std::fmod(t, 1.0) < 0.08;
    const double phase = std::fmod(t * 0.25, 1.0);
    const uint32_t boxX = static_cast<uint32_t>(phase * (width_ - box_)) & ~1u;
    const uint32_t lines = linesPerFrame();
    for (uint32_t i = 0; i < lines; ++i) {
        const uint32_t row = interlaced_ ? 2 * i + (secondField ? 1 : 0) : i;
        const Line* src = row < barsEnd_ ? &bars_ : row < rampEnd_ ? &ramp_ : (flash ? &flash_ : &bottom_);
        uint16_t* dy = y + static_cast<size_t>(i) * width_;
        uint16_t* dcb = cb + static_cast<size_t>(i) * (width_ / 2);
        uint16_t* dcr = cr + static_cast<size_t>(i) * (width_ / 2);
        std::memcpy(dy, src->y.data(), width_ * sizeof(uint16_t));
        std::memcpy(dcb, src->cb.data(), (width_ / 2) * sizeof(uint16_t));
        std::memcpy(dcr, src->cr.data(), (width_ / 2) * sizeof(uint16_t));
        if (row >= boxY_ && row < boxY_ + box_) {
            for (uint32_t x = boxX; x < boxX + box_ && x + 1 < width_; x += 2) {
                dy[x] = dy[x + 1] = boxY16_;
                dcb[x / 2] = boxCb_;
                dcr[x / 2] = boxCr_;
            }
        }
    }
}

void renderTestTonePcm(uint8_t* dst, uint64_t sampleIndex, size_t frames, uint16_t channels,
                       uint32_t sampleRate, uint8_t bitDepth) {
    std::vector<float> samples;
    generateTestTone(samples, sampleIndex, frames, channels, sampleRate);
    const double scale = bitDepth == 16 ? 32767.0 : 8388607.0;
    const size_t bytes = bitDepth == 16 ? 2 : 3;
    for (size_t i = 0; i < samples.size(); ++i) {
        const auto v = static_cast<int32_t>(std::lround(std::clamp(samples[i], -1.0f, 1.0f) * scale));
        const auto u = static_cast<uint32_t>(v);
        uint8_t* p = dst + i * bytes;
        if (bytes == 2) {
            p[0] = static_cast<uint8_t>(u >> 8);
            p[1] = static_cast<uint8_t>(u);
        } else {
            p[0] = static_cast<uint8_t>(u >> 16);
            p[1] = static_cast<uint8_t>(u >> 8);
            p[2] = static_cast<uint8_t>(u);
        }
    }
}

void planarToUyvy8(const uint16_t* y, const uint16_t* cb, const uint16_t* cr, uint32_t width, uint32_t lines,
                   int depth, uint8_t* dst, size_t stride) {
    const int shift = std::max(0, depth - 8);
    for (uint32_t row = 0; row < lines; ++row) {
        const uint16_t* yl = y + static_cast<size_t>(row) * width;
        const uint16_t* bl = cb + static_cast<size_t>(row) * (width / 2);
        const uint16_t* rl = cr + static_cast<size_t>(row) * (width / 2);
        uint8_t* out = dst + static_cast<size_t>(row) * stride;
        for (uint32_t x = 0; x + 1 < width; x += 2) {
            out[0] = static_cast<uint8_t>(std::min<int>(255, bl[x / 2] >> shift));
            out[1] = static_cast<uint8_t>(std::min<int>(255, yl[x] >> shift));
            out[2] = static_cast<uint8_t>(std::min<int>(255, rl[x / 2] >> shift));
            out[3] = static_cast<uint8_t>(std::min<int>(255, yl[x + 1] >> shift));
            out += 4;
        }
    }
}

void renderTestToneFloatPlanar(float* dst, uint64_t sampleIndex, size_t frames, uint16_t channels,
                               uint32_t sampleRate) {
    std::vector<float> interleaved;
    generateTestTone(interleaved, sampleIndex, frames, channels, sampleRate);
    for (size_t f = 0; f < frames; ++f) {
        for (uint16_t c = 0; c < channels; ++c) {
            dst[static_cast<size_t>(c) * frames + f] = interleaved[f * channels + c];
        }
    }
}

} // namespace st2110

// Nur gebaut, wenn SVT-JPEG-XS vorhanden ist (ST2110_WITH_SVT_JPEGXS).
#include "core/JpegXs.h"
#include "core/TestSignal.h"
#include "jxs/JxsEncoder.h"

#include <cmath>
#include <doctest/doctest.h>
#include <vector>

using namespace st2110;

TEST_CASE("JPEG-XS-Encoder: Testbild ergibt gültigen Codestream mit passendem Kopf") {
    const uint32_t w = 640, h = 360;
    PlanarPatternGenerator gen(w, h, false, 10);
    std::vector<uint16_t> y(gen.lumaSamples()), cb(gen.chromaSamples()), cr(gen.chromaSamples());
    gen.render(y.data(), cb.data(), cr.data(), 0.5);

    JxsEncoderConfig cfg;
    cfg.width = w;
    cfg.height = h;
    cfg.depth = 10;
    cfg.bppNumerator = 3;
    cfg.fpsNumerator = 25;
    std::string error;
    auto enc = JxsEncoder::create(cfg, error);
    REQUIRE_MESSAGE(enc != nullptr, error);

    std::vector<uint8_t> out(enc->maxCodestreamBytes());
    size_t size = 0;
    REQUIRE_MESSAGE(enc->encode(y.data(), cb.data(), cr.data(), out.data(), out.size(), size, error), error);
    CHECK(size > 1000);
    CHECK(size <= out.size());
    // Rund 3 Bit je Pixel
    CHECK(size * 8.0 / (w * h) < 3.2);

    const auto info = parseJxsCodestreamHeader(out.data(), size);
    REQUIRE(info.has_value());
    CHECK(info->width == w);
    CHECK(info->height == h);
    CHECK(info->components == 3);
    CHECK(info->sx[1] == 2);
    CHECK(info->sy[1] == 1);
    CHECK(info->bitDepth == 10);
    // Ende des Codestreams: EOC (FF11)
    CHECK(out[size - 2] == 0xFF);
    CHECK(out[size - 1] == 0x11);
}

#include "jxs/JxsDecoder.h"

TEST_CASE("JPEG-XS-Decoder: Rundlauf Testbild → Codestream → Bild, Proxy-Verkleinerung") {
    const uint32_t w = 640, h = 360;
    PlanarPatternGenerator gen(w, h, false, 10);
    std::vector<uint16_t> y(gen.lumaSamples()), cb(gen.chromaSamples()), cr(gen.chromaSamples());
    gen.render(y.data(), cb.data(), cr.data(), 0.5);
    JxsEncoderConfig cfg;
    cfg.width = w;
    cfg.height = h;
    cfg.bppNumerator = 6; // reichlich Bitrate: geringe Abweichung
    std::string error;
    auto enc = JxsEncoder::create(cfg, error);
    REQUIRE_MESSAGE(enc != nullptr, error);
    std::vector<uint8_t> out(enc->maxCodestreamBytes());
    size_t size = 0;
    REQUIRE_MESSAGE(enc->encode(y.data(), cb.data(), cr.data(), out.data(), out.size(), size, error), error);

    JxsDecoder decoder;
    JxsPicture full;
    REQUIRE_MESSAGE(decoder.decode(out.data(), size, w, full, error), error);
    CHECK(full.format == JxsPicture::Format::Yuv422);
    CHECK(full.width == w);
    CHECK(full.height == h);
    CHECK(full.depth == 10);
    REQUIRE(full.plane[0].size() == y.size());
    REQUIRE(full.plane[1].size() == cb.size());
    // mittlere Abweichung der Luma-Werte klein (verlustbehaftet, aber 6 Bit je Pixel)
    double diff = 0;
    for (size_t i = 0; i < y.size(); ++i) {
        diff += std::abs(static_cast<int>(y[i]) - static_cast<int>(full.plane[0][i]));
    }
    CHECK(diff / static_cast<double>(y.size()) < 6.0);

    // Vorschau wird kleiner angefordert: halbe Breite
    JxsPicture half;
    REQUIRE_MESSAGE(decoder.decode(out.data(), size, w / 2, half, error), error);
    CHECK(half.width == w / 2);
    CHECK(half.height == h / 2);
    // zurück auf volle Größe: der Decoder baut sich neu auf
    JxsPicture again;
    REQUIRE_MESSAGE(decoder.decode(out.data(), size, w, again, error), error);
    CHECK(again.width == w);

    // kaputte Daten: Fehler statt Absturz
    std::vector<uint8_t> junk(200, 0x55);
    CHECK_FALSE(decoder.decode(junk.data(), junk.size(), w, again, error));
}

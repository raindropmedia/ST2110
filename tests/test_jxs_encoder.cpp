// Nur gebaut, wenn SVT-JPEG-XS vorhanden ist (ST2110_WITH_SVT_JPEGXS).
#include "core/JpegXs.h"
#include "core/TestSignal.h"
#include "jxs/JxsEncoder.h"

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

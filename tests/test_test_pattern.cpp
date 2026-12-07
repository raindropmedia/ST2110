#include "core/Options.h"
#include "core/TestPattern.h"
#include "core/TestSender.h"
#include "core/TestSignal.h"

#include <algorithm>
#include <doctest/doctest.h>
#include <set>
#include <string>
#include <vector>

using namespace st2110;

namespace {

// Y-Wert (10 Bit) eines Bildpunkts aus einem RFC-4175-Bild (4:2:2, 10 Bit)
uint16_t lumaAt(const std::vector<uint8_t>& frame, size_t lineBytes, uint32_t x, uint32_t y) {
    const uint8_t* p = frame.data() + y * lineBytes + static_cast<size_t>(x / 2) * 5;
    return (x & 1u) == 0 ? static_cast<uint16_t>(((p[1] & 0x3F) << 4) | (p[2] >> 4))
                         : static_cast<uint16_t>(((p[3] & 0x03) << 8) | p[4]);
}

} // namespace

TEST_CASE("Testbilder: Katalog mit Schlüssel, Name und Anwendungsfall") {
    const auto& all = testPatterns();
    CHECK(all.size() == 11);
    std::set<std::string> keys;
    for (const auto& p : all) {
        CHECK(std::string(p.name).size() > 3);
        // Der Anwendungsfall ist der Hinweistext in der Oberfläche: ein vollständiger Satz, nicht nur ein
        // Wort
        CHECK(std::string(p.usage).size() > 60);
        keys.insert(p.key);
        const auto parsed = parseTestPattern(p.key);
        REQUIRE(parsed.has_value());
        CHECK(*parsed == p.id);
        CHECK(std::string(testPatternKey(p.id)) == p.key);
    }
    CHECK(keys.size() == all.size());
    CHECK(all.front().id == TestPattern::Bars75); // Vorgabe steht oben
    CHECK(parseTestPattern("RAMP").value() == TestPattern::Ramp);
    CHECK_FALSE(parseTestPattern("regenbogen").has_value());
    CHECK(testPatternKeys().find("zoneplate") != std::string::npos);
}

TEST_CASE("Testbilder: Zeilen der einfachen Muster") {
    const uint32_t w = 640;
    const uint32_t h = 360;
    std::vector<Rgb16> row(w);

    patternRow(TestPattern::Black, w, h, 10, row.data());
    CHECK(
        std::all_of(row.begin(), row.end(), [](const Rgb16& p) { return p.r == 0 && p.g == 0 && p.b == 0; }));
    patternRow(TestPattern::White, w, h, 10, row.data());
    CHECK(std::all_of(row.begin(), row.end(),
                      [](const Rgb16& p) { return p.r == 65535 && p.g == 65535 && p.b == 65535; }));
    patternRow(TestPattern::Gray, w, h, 10, row.data());
    CHECK(row[0].r == 32768);
    CHECK(row[w - 1].b == 32768);

    patternRow(TestPattern::Bars100, w, h, 0, row.data());
    CHECK(row[0].r == 65535); // Weiß
    CHECK(row[0].b == 65535);
    CHECK(row[w / 8 + 1].b == 0); // Gelb
    CHECK(row[w / 8 + 1].r == 65535);
    CHECK(row[w - 1].r == 0); // Schwarz
    CHECK(row[w - 1].g == 0);
    std::set<uint64_t> colors;
    for (const auto& p : row) {
        colors.insert((static_cast<uint64_t>(p.r) << 32) | (static_cast<uint64_t>(p.g) << 16) | p.b);
    }
    CHECK(colors.size() == 8);

    // Rampe: vier Bänder, jede Zeile steigt über die Breite von 0 auf 65535
    patternRow(TestPattern::Ramp, w, h, 0, row.data()); // Grau
    CHECK(row[0].r == 0);
    CHECK(row[w - 1].r == 65535);
    CHECK(row[100].r == row[100].g);
    CHECK(std::is_sorted(row.begin(), row.end(), [](const Rgb16& a, const Rgb16& b) { return a.r < b.r; }));
    patternRow(TestPattern::Ramp, w, h, h / 4 + 1, row.data()); // Rot
    CHECK(row[w - 1].r == 65535);
    CHECK(row[w - 1].g == 0);
    patternRow(TestPattern::Ramp, w, h, h / 2 + 1, row.data()); // Grün
    CHECK(row[w - 1].g == 65535);
    CHECK(row[w - 1].r == 0);
    patternRow(TestPattern::Ramp, w, h, h - 1, row.data()); // Blau
    CHECK(row[w - 1].b == 65535);
    CHECK(row[w - 1].g == 0);

    // Schachbrett: roter Rand, Gitter in der Mitte wechselt je Bildpunkt
    patternRow(TestPattern::Checker, w, h, 0, row.data());
    CHECK(row[w / 2].r == 65535);
    CHECK(row[w / 2].g == 0);
    patternRow(TestPattern::Checker, w, h, h / 2, row.data());
    CHECK(row[w / 2].r != row[w / 2 + 1].r);
    CHECK(row[w / 2].g != row[w / 2 + 1].g);

    // Pathologisch: oben Schwarz/Weiß im Bildpunktabstand
    patternRow(TestPattern::Pathological, w, h, 0, row.data());
    CHECK(row[0].r == 0);
    CHECK(row[1].r == 65535);

    // Rauschen: deterministisch, Zeilen verschieden
    std::vector<Rgb16> other(w);
    patternRow(TestPattern::Noise, w, h, 7, row.data());
    patternRow(TestPattern::Noise, w, h, 7, other.data());
    CHECK(std::equal(row.begin(), row.end(), other.begin(),
                     [](const Rgb16& a, const Rgb16& b) { return a.r == b.r && a.g == b.g && a.b == b.b; }));
    patternRow(TestPattern::Noise, w, h, 8, other.data());
    CHECK_FALSE(std::equal(row.begin(), row.end(), other.begin(), [](const Rgb16& a, const Rgb16& b) {
        return a.r == b.r && a.g == b.g && a.b == b.b;
    }));

    // Zonenplatte: Mitte hell oder dunkel, nach außen schneller wechselnd (mehr Vorzeichenwechsel am Rand)
    patternRow(TestPattern::ZonePlate, w, h, h / 2, row.data());
    const auto changes = [&](uint32_t from, uint32_t to) {
        int n = 0;
        for (uint32_t x = from + 1; x < to; ++x) {
            n += ((row[x].r >= 32768) != (row[x - 1].r >= 32768)) ? 1 : 0;
        }
        return n;
    };
    CHECK(changes(w * 3 / 4, w) > 2 * changes(w / 2, w * 3 / 4) / 2);
    CHECK(changes(w * 3 / 4, w) > changes(w * 5 / 12, w * 7 / 12));
}

TEST_CASE("Testbilder: Rampe hat bei 10 Bit alle Stufen (kein Abschneiden auf 8 Bit)") {
    PixelPatternGenerator gen({Sampling::Ycbcr422, 10}, 1920, 1080, false, TestPattern::Ramp);
    std::vector<uint8_t> frame(gen.frameBytes());
    gen.render(frame.data(), 0.0);
    std::set<uint16_t> levels;
    for (uint32_t x = 0; x < 1920; ++x) {
        levels.insert(lumaAt(frame, gen.lineBytes(), x, 0));
    }
    CHECK(*levels.begin() == 64);
    CHECK(*levels.rbegin() == 940);
    CHECK(levels.size() > 600); // mit 8 Bit wären es höchstens 220 Stufen
}

TEST_CASE("Testbilder: Vollflächen im begrenzten Bereich") {
    for (const auto& [pattern, expected] :
         std::vector<std::pair<TestPattern, uint16_t>>{{TestPattern::Black, 64}, {TestPattern::White, 940}}) {
        PixelPatternGenerator gen({Sampling::Ycbcr422, 10}, 64, 36, false, pattern);
        std::vector<uint8_t> frame(gen.frameBytes());
        gen.render(frame.data(), 0.0);
        for (uint32_t y = 0; y < 36; y += 7) {
            for (uint32_t x = 0; x < 64; x += 5) {
                CHECK(lumaAt(frame, gen.lineBytes(), x, y) == expected);
            }
        }
    }
}

TEST_CASE("Testbilder: statische Muster in allen 16 Formaten, Größe stimmt, Inhalt ändert sich nicht") {
    for (const auto& pf : allPixelFormats()) {
        for (const auto& info : testPatterns()) {
            if (info.id == TestPattern::Bars75 || info.id == TestPattern::Counter) {
                continue;
            }
            CAPTURE(pf.name());
            CAPTURE(info.key);
            PixelPatternGenerator gen(pf, 96, 48, false, info.id);
            REQUIRE(gen.frameBytes() > 0);
            std::vector<uint8_t> a(gen.frameBytes(), 0xEE);
            std::vector<uint8_t> b(gen.frameBytes(), 0x11);
            gen.render(a.data(), 0.0);
            gen.render(b.data(), 1.37, false, 99);
            CHECK(a == b);
        }
    }
}

TEST_CASE("Testbilder: Halbbilder wählen die geraden bzw. ungeraden Zeilen") {
    // Pathologisch: im unteren Drittel liegen die Einzelpunkte nur in geraden Zeilen
    PixelPatternGenerator gen({Sampling::Ycbcr422, 10}, 64, 40, true, TestPattern::Pathological);
    std::vector<uint8_t> f1(gen.frameBytes());
    std::vector<uint8_t> f2(gen.frameBytes());
    gen.render(f1.data(), 0.0, false);
    gen.render(f2.data(), 0.0, true);
    CHECK(f1 != f2);
    // letzte Zeile des ersten Halbbilds = Vollbildzeile 38 (gerade): Punkt bei x = 0 hell
    CHECK(lumaAt(f1, gen.lineBytes(), 0, 19) == 940);
    // letzte Zeile des zweiten Halbbilds = Vollbildzeile 39 (ungerade): dunkel
    CHECK(lumaAt(f2, gen.lineBytes(), 0, 19) == 64);
}

TEST_CASE("Testbilder: Bildzähler lässt sich aus dem Binärfeld zurücklesen") {
    const uint32_t w = 1920;
    const uint32_t h = 1080;
    PixelPatternGenerator gen({Sampling::Ycbcr422, 10}, w, h, false, TestPattern::Counter);
    std::vector<uint8_t> frame(gen.frameBytes());
    for (const uint64_t index : {0ull, 1ull, 2ull, 50ull, 123456789ull, 0xDEADBEEFull, 0x1FFFFFFFFull}) {
        CAPTURE(index);
        gen.render(frame.data(), static_cast<double>(index) / 50.0, false, index);
        const uint32_t bits = counterBitsFromProbe(
            w, h, 2, 1, [&](uint32_t x, uint32_t y) { return lumaAt(frame, gen.lineBytes(), x, y) > 512; });
        CHECK(bits == static_cast<uint32_t>(index & 0xFFFFFFFFull));
    }
    // Aufeinanderfolgende Bilder unterscheiden sich
    std::vector<uint8_t> next(gen.frameBytes());
    gen.render(frame.data(), 0.0, false, 10);
    gen.render(next.data(), 0.0, false, 11);
    CHECK(frame != next);
}

TEST_CASE("Testbilder: Rechtecke des Bildzählers liegen im Bild und auf dem Raster") {
    struct Grid {
        uint32_t x, y;
    };
    for (const Grid g :
         {Grid{1, 1}, Grid{2, 1}, Grid{2, 2}, Grid{4, 1}, Grid{5, 1}, Grid{3, 1}, Grid{2, 4}}) {
        const uint32_t w = 1920;
        const uint32_t h = 1080;
        std::vector<OverlayRect> rects;
        counterOverlay(rects, w, h, 87654321, 1.0, g.x, g.y);
        CAPTURE(g.x);
        CAPTURE(g.y);
        REQUIRE(rects.size() > 20);
        for (const auto& r : rects) {
            CHECK(r.x % g.x == 0);
            CHECK(r.y % g.y == 0);
            CHECK(r.w % g.x == 0);
            CHECK(r.h % g.y == 0);
            CHECK(r.x + r.w <= w);
            CHECK(r.y + r.h <= h);
            CHECK(r.w > 0);
            CHECK(r.h > 0);
        }
    }
    // Kleines Bild: Rechtecke werden beschnitten, nichts liegt außerhalb
    std::vector<OverlayRect> rects;
    counterOverlay(rects, 64, 36, 12345678, 0.5, 2, 1);
    for (const auto& r : rects) {
        CHECK(r.x + r.w <= 64);
        CHECK(r.y + r.h <= 36);
    }
}

TEST_CASE("Testbilder: Bildzähler in allen 16 Formaten, auch mit Zeilensprung") {
    for (const auto& pf : allPixelFormats()) {
        for (const bool interlaced : {false, true}) {
            if (interlaced && pf.sampling == Sampling::Ycbcr420) {
                continue; // gibt es nicht
            }
            CAPTURE(pf.name());
            CAPTURE(interlaced);
            PixelPatternGenerator gen(pf, 640, 360, interlaced, TestPattern::Counter);
            std::vector<uint8_t> a(gen.frameBytes(), 0);
            std::vector<uint8_t> b(gen.frameBytes(), 0);
            gen.render(a.data(), 0.0, false, 5);
            gen.render(b.data(), 0.0, false, 6);
            CHECK(a != b);
        }
    }
}

TEST_CASE(
    "Testbilder: TestPatternGenerator liefert für andere Muster dieselben Bytes wie PixelPatternGenerator") {
    const uint32_t w = 128;
    const uint32_t h = 72;
    for (const auto pattern :
         {TestPattern::Ramp, TestPattern::Checker, TestPattern::Counter, TestPattern::Noise}) {
        CAPTURE(testPatternKey(pattern));
        TestPatternGenerator gen(w, h, false, pattern);
        PixelPatternGenerator reference({Sampling::Ycbcr422, 10}, w, h, false, pattern);
        REQUIRE(gen.lineBytes() * h == reference.frameBytes());
        std::vector<uint8_t> expected(reference.frameBytes());
        reference.render(expected.data(), 0.4, false, 33);
        std::vector<uint8_t> tight(expected.size(), 0);
        gen.render(tight.data(), gen.lineBytes(), 0.4, false, 33);
        CHECK(tight == expected);
        // mit Füllbytes am Zeilenende
        const size_t linesize = gen.lineBytes() + 32;
        std::vector<uint8_t> padded(linesize * h, 0xAA);
        gen.render(padded.data(), linesize, 0.4, false, 33);
        for (uint32_t y = 0; y < h; ++y) {
            CHECK(std::equal(expected.begin() + y * gen.lineBytes(),
                             expected.begin() + (y + 1) * gen.lineBytes(), padded.begin() + y * linesize));
            CHECK(padded[y * linesize + gen.lineBytes()] == 0xAA);
        }
    }
}

TEST_CASE("Testbilder: Bars75 bleibt unverändert, Muster Bars75 ändert nichts an der Ausgabe") {
    PixelPatternGenerator implicit({Sampling::Ycbcr422, 10}, 128, 72, false);
    PixelPatternGenerator explicitPattern({Sampling::Ycbcr422, 10}, 128, 72, false, TestPattern::Bars75);
    std::vector<uint8_t> a(implicit.frameBytes());
    std::vector<uint8_t> b(explicitPattern.frameBytes());
    implicit.render(a.data(), 2.3);
    explicitPattern.render(b.data(), 2.3, false, 777);
    CHECK(a == b);
}

TEST_CASE("Testbilder: planares Bild für JPEG XS") {
    PlanarPatternGenerator black(64, 36, false, 10, TestPattern::Black);
    std::vector<uint16_t> y(black.lumaSamples());
    std::vector<uint16_t> cb(black.chromaSamples());
    std::vector<uint16_t> cr(black.chromaSamples());
    black.render(y.data(), cb.data(), cr.data(), 0.0);
    CHECK(std::all_of(y.begin(), y.end(), [](uint16_t v) { return v == 64; }));
    CHECK(std::all_of(cb.begin(), cb.end(), [](uint16_t v) { return v == 512; }));

    PlanarPatternGenerator ramp(1920, 8, false, 10, TestPattern::Ramp);
    y.assign(ramp.lumaSamples(), 0);
    cb.assign(ramp.chromaSamples(), 0);
    cr.assign(ramp.chromaSamples(), 0);
    ramp.render(y.data(), cb.data(), cr.data(), 0.0);
    CHECK(y.front() == 64);
    CHECK(y[1919] == 940);
    CHECK(std::is_sorted(y.begin(), y.begin() + 1920));
    std::set<uint16_t> levels(y.begin(), y.begin() + 1920);
    CHECK(levels.size() > 600);

    // Bildzähler: lesbar und je Bild verschieden
    PlanarPatternGenerator counter(1280, 720, false, 10, TestPattern::Counter);
    std::vector<uint16_t> y1(counter.lumaSamples());
    std::vector<uint16_t> y2(counter.lumaSamples());
    cb.assign(counter.chromaSamples(), 0);
    cr.assign(counter.chromaSamples(), 0);
    counter.render(y1.data(), cb.data(), cr.data(), 0.0, false, 0xA5A5A5A5u);
    counter.render(y2.data(), cb.data(), cr.data(), 0.0, false, 0xA5A5A5A4u);
    CHECK(y1 != y2);
    const uint32_t bits = counterBitsFromProbe(1280, 720, 2, 1, [&](uint32_t x, uint32_t line) {
        return y1[static_cast<size_t>(line) * 1280 + x] > 512;
    });
    CHECK(bits == 0xA5A5A5A5u);
}

TEST_CASE("Testbilder: Angabe pattern= bei --tx-video und --tx-jxs") {
    FlowConfig video;
    std::string error;
    REQUIRE(parseFlowSpec(Media::Video, "239.10.0.1:20000,format=1920x1080p50,pattern=ramp", video, error));
    CHECK(video.video->pattern == TestPattern::Ramp);
    REQUIRE(parseFlowSpec(Media::Video, "239.10.0.1:20000,format=1920x1080p50", video, error));
    CHECK(video.video->pattern == TestPattern::Bars75);
    CHECK_FALSE(parseFlowSpec(Media::Video, "239.10.0.1:20000,pattern=regenbogen", video, error));
    CHECK(error.find("pattern") != std::string::npos);
    CHECK(error.find("zoneplate") != std::string::npos); // nennt die möglichen Werte

    FlowConfig jxs;
    REQUIRE(parseFlowSpec(Media::Jxs, "239.10.0.2:20000,format=1920x1080p50,pattern=noise", jxs, error));
    CHECK(jxs.jxs->pattern == TestPattern::Noise);

    FlowConfig audio;
    CHECK_FALSE(parseFlowSpec(Media::Audio, "239.10.0.3:30000,pattern=ramp", audio, error));
}

TEST_CASE("Testbilder: Testsender meldet Muster und Auswahl samt Anwendungsfall") {
    class NullBackend : public TxBackend {
      public:
        std::unique_ptr<Session> open(const FlowConfig&, std::string&) override {
            return std::make_unique<Session>();
        }
    } backend;
    TestSender sender(backend, 4, "0000:00:00.0", "192.168.1.10");
    FlowConfig flow;
    std::string error;
    REQUIRE(parseFlowSpec(Media::Video, "239.10.0.1:20000,format=1920x1080p50,pattern=counter", flow, error));
    std::string id;
    REQUIRE(sender.add(flow, false, id, error));
    const auto j = sender.toJson();
    REQUIRE(j.contains("patterns"));
    CHECK(j["patterns"].size() == testPatterns().size());
    for (const auto& p : j["patterns"]) {
        CHECK_FALSE(p["key"].get<std::string>().empty());
        CHECK_FALSE(p["name"].get<std::string>().empty());
        CHECK(p["usage"].get<std::string>().size() > 60);
    }
    REQUIRE(j["flows"].size() == 1);
    CHECK(j["flows"][0]["video"]["pattern"] == "counter");
}

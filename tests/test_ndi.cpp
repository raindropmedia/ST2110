#include "core/MonitorHub.h"
#include "core/NdiAnalyzer.h"
#include "core/NmosApi.h"
#include "core/Preview.h"
#include "core/TestSender.h"
#include "core/TestSignal.h"

#include <cmath>
#include <cstring>
#include <doctest/doctest.h>

using namespace st2110;
using json = nlohmann::json;

namespace {

NdiVideoReport frame(int64_t timecode, int64_t timestamp = 0, uint32_t n = 50, uint32_t d = 1) {
    NdiVideoReport r;
    r.width = 1920;
    r.height = 1080;
    std::memcpy(r.fourcc, "UYVY", 5);
    r.rateNumerator = n;
    r.rateDenominator = d;
    r.timecode = timecode;
    r.timestamp = timestamp;
    r.bytes = 1920u * 1080u * 2u;
    return r;
}

constexpr int64_t kPeriod100ns = 200000; // 20 ms bei 50 Hz

// Liefert count Bilder im Takt; der Abstand zum vorigen Bild lässt sich je Bild verändern.
double feed(NdiAnalyzer& a, int count, double start, int64_t tcStart, double jitterAt = -1,
            double jitterSec = 0) {
    double t = start;
    for (int i = 0; i < count; ++i) {
        t += 0.02 + (i == static_cast<int>(jitterAt) ? jitterSec : 0.0);
        a.addVideo(frame(tcStart + static_cast<int64_t>(i + 1) * kPeriod100ns), t, 0);
    }
    return t;
}

} // namespace

TEST_CASE("NdiAnalyzer: gleichmäßiger Strom ist in Ordnung, Format und Rate stimmen") {
    NdiAnalyzer a("RECHNER (Kamera)");
    const double end = feed(a, 150, 0, 0);
    CHECK(a.hasFrames());
    CHECK(a.frames() == 150);
    CHECK(a.verdict(end) == NdiAnalyzer::Level::Ok);
    const auto j = a.toJson(end, 60, 100);
    CHECK(j["verdict"] == "ok");
    CHECK(j["format"]["width"] == 1920);
    CHECK(j["format"]["fourcc"] == "UYVY");
    CHECK(j["format"]["fps"].get<double>() == doctest::Approx(50.0));
    CHECK(j["rate"]["fps"].get<double>() == doctest::Approx(50.0).epsilon(0.05));
    CHECK(j["interval"]["late"] == 0);
    CHECK(j["timecodeJumps"] == 0);
    CHECK(j["source"] == "RECHNER (Kamera)");
    CHECK(j["periodUs"].get<double>() == doctest::Approx(20000.0));
}

TEST_CASE("NdiAnalyzer: verspätetes Bild, Zeitcode-Sprung, Format- und Stillstandsurteil") {
    NdiAnalyzer a("q");
    double t = feed(a, 20, 0, 0);
    // Bild mit 3 Perioden Abstand
    t += 0.06;
    auto note = a.addVideo(frame(21 * kPeriod100ns), t, 0);
    REQUIRE(note.has_value());
    CHECK(note->level == NdiAnalyzer::Level::Warn);
    CHECK(a.verdict(t) == NdiAnalyzer::Level::Warn);
    CHECK(a.toJson(t, 10, 10)["interval"]["late"] == 1);
    // nach dem Fenster wieder in Ordnung
    t = feed(a, 600, t, 21 * kPeriod100ns);
    CHECK(a.verdict(t) == NdiAnalyzer::Level::Ok);

    // Zeitcode springt um 1 s
    t += 0.02;
    note = a.addVideo(frame(10'000'000 * 100), t, 0);
    REQUIRE(note.has_value());
    CHECK(note->text.find("Zeitcode") != std::string::npos);
    CHECK(a.toJson(t, 10, 10)["timecodeJumps"] == 1);
    CHECK(a.verdict(t) == NdiAnalyzer::Level::Warn);

    // Formatwechsel
    t += 0.02;
    auto other = frame(0, 0, 25, 1);
    note = a.addVideo(other, t, 0);
    REQUIRE(note.has_value());
    CHECK(a.toJson(t, 10, 10)["formatChanges"] == 1);

    // Stillstand: kein Bild seit mehr als 2 s
    CHECK(a.verdict(t + 3.0) == NdiAnalyzer::Level::Fail);
    CHECK(a.toJson(t + 3.0, 10, 10)["stalled"] == true);
}

TEST_CASE("NdiAnalyzer: verworfene Bilder, Verbindung, Warteschlange") {
    NdiAnalyzer a("q");
    double t = feed(a, 50, 0, 0);
    NdiPerformance p;
    p.videoFrames = 50;
    p.connections = 1;
    CHECK_FALSE(a.addPerformance(p, t).has_value());
    CHECK(a.verdict(t) == NdiAnalyzer::Level::Ok);

    p.videoFrames = 100;
    p.videoDropped = 3;
    auto note = a.addPerformance(p, t);
    REQUIRE(note.has_value());
    CHECK(note->level == NdiAnalyzer::Level::Fail);
    CHECK(a.verdict(t) == NdiAnalyzer::Level::Fail);
    CHECK(a.verdict(t + 11.0 + 0.0) !=
          NdiAnalyzer::Level::Ok); // Stillstand zählt dann; kein Bild nachgeliefert

    // Verbindung weg und wieder da
    NdiAnalyzer b("q");
    t = feed(b, 10, 0, 0);
    NdiPerformance q;
    q.connections = 1;
    b.addPerformance(q, t);
    q.connections = 0;
    note = b.addPerformance(q, t);
    REQUIRE(note.has_value());
    CHECK(note->text.find("keine Verbindung") != std::string::npos);
    CHECK(b.verdict(t) == NdiAnalyzer::Level::Warn);
    q.connections = 1;
    note = b.addPerformance(q, t);
    REQUIRE(note.has_value());
    CHECK(note->level == NdiAnalyzer::Level::Ok);
    CHECK(b.verdict(t) == NdiAnalyzer::Level::Ok);

    // Warteschlange füllt sich
    q.videoQueued = 5;
    b.addPerformance(q, t);
    CHECK(b.verdict(t) == NdiAnalyzer::Level::Warn);
    const auto j = b.toJson(t, 10, 10);
    CHECK(j["sdk"]["videoQueuedMax"] == 5);
    CHECK(j["sdk"]["connections"] == 1);
}

TEST_CASE("NdiAnalyzer: Sendezeitstempel gegen lokale Uhr, Jitter und Drift") {
    NdiAnalyzer a("q");
    // lokale Uhr läuft 100 µs je Sekunde schneller als die des Senders (Drift 100 ppm), Grundversatz 5 ms
    double t = 0;
    const int64_t wall0 = 1'800'000'000'000'000'000LL; // ns
    for (int i = 0; i < 20 * 50; ++i) {
        t += 0.02;
        const int64_t wall = wall0 + static_cast<int64_t>(t * 1e9 * (1.0 + 100e-6));
        const int64_t sendTs =
            static_cast<int64_t>((wall0 + static_cast<int64_t>(t * 1e9) - 5'000'000) / 100);
        a.addVideo(frame(static_cast<int64_t>(i) * kPeriod100ns, sendTs), t, wall);
    }
    const auto j = a.toJson(t, 60, 100);
    REQUIRE(j["offset"].is_object());
    CHECK(j["offset"]["minUs"].get<double>() == doctest::Approx(5000.0).epsilon(0.05));
    CHECK(j["offset"]["driftPpm"].is_number());
    CHECK(j["offset"]["driftPpm"].get<double>() == doctest::Approx(100.0).epsilon(0.1));
    CHECK(j["offset"]["jitterMaxUs"].get<double>() > 1000.0); // Drift über 20 s = 2 ms über dem Minimum
}

TEST_CASE("NdiAnalyzer: Ton, Lücken, Bild/Ton-Versatz, Schnittstellenrate, Zurücksetzen") {
    NdiAnalyzer a("q");
    double t = feed(a, 10, 0, 0);
    NdiAudioReport block;
    block.sampleRate = 48000;
    block.channels = 2;
    block.samples = 960;                         // 20 ms
    block.timecode = 10 * kPeriod100ns + 100000; // 10 ms nach dem letzten Bild
    CHECK_FALSE(a.addAudio(block, t, 0).has_value());
    block.timecode += kPeriod100ns;
    CHECK_FALSE(a.addAudio(block, t, 0).has_value());
    // Lücke: 50 ms fehlen
    block.timecode += kPeriod100ns + 500000;
    auto note = a.addAudio(block, t, 0);
    REQUIRE(note.has_value());
    CHECK(note->text.find("Ton") != std::string::npos);
    auto j = a.toJson(t, 10, 10);
    CHECK(j["audio"]["blocks"] == 3);
    CHECK(j["audio"]["gaps"] == 1);
    CHECK(j["avOffset"]["lastMs"].get<double>() > 50.0);

    a.addInterfaceBytes(0, 0, 0);
    a.addInterfaceBytes(12'500'000, 1'250'000, 1.0);
    j = a.toJson(t, 10, 10);
    CHECK(j["rate"]["interfaceRxMbit"].get<double>() == doctest::Approx(100.0));
    CHECK(j["rate"]["interfaceTxMbit"].get<double>() == doctest::Approx(10.0));

    a.reset();
    CHECK_FALSE(a.hasFrames());
    CHECK(a.sourceName() == "q");
    CHECK(a.toJson(t, 10, 10)["verdict"].is_null());
}

TEST_CASE("NDI: Flow über den Hub, eindeutige Quelle, Quellenliste") {
    HubConfig config;
    MonitorHub hub(config);
    FlowConfig flow;
    std::string error;
    REQUIRE(parseFlowSpec(Media::Ndi, "RECHNER (Kamera 1),name=Kamera NDI", flow, error));
    REQUIRE(flow.ndi.has_value());
    CHECK(flow.ndi->source == "RECHNER (Kamera 1)");
    CHECK(flow.label == "Kamera NDI");
    CHECK(std::string(flow.kind()) == "ndi");
    CHECK(flow.formatName() == "NDI RECHNER (Kamera 1)");

    auto monitor = hub.addFlow(flow, error);
    REQUIRE_MESSAGE(monitor != nullptr, error);
    CHECK(monitor->id() == "n1");
    CHECK_FALSE(hub.addFlow(flow, error)); // dieselbe Quelle
    CHECK(error.find("NDI-Quelle") != std::string::npos);

    // ein zweiter NDI-Flow mit anderem Namen und ein ST-2110-Flow stören sich nicht
    FlowConfig second;
    REQUIRE(parseFlowSpec(Media::Ndi, "RECHNER (Kamera 2)", second, error));
    CHECK(hub.addFlow(second, error) != nullptr);
    FlowConfig video;
    REQUIRE(parseFlowSpec(Media::Video, "239.1.1.1:20000", video, error));
    CHECK(hub.addFlow(video, error) != nullptr);

    // Messwerte kommen über den Monitor in den Snapshot
    NdiVideoReport r = frame(0);
    for (int i = 0; i < 3; ++i) {
        r.timecode = i * kPeriod100ns;
        monitor->onNdiVideo(r, 0);
    }
    const auto snap = monitor->snapshot();
    CHECK(snap["kind"] == "ndi");
    CHECK(snap["ndi"]["frames"] == 3);
    CHECK(snap["ndi"]["source"] == "RECHNER (Kamera 1)");
    CHECK(monitor->received() == 3);

    hub.setNdiSources({{"RECHNER (Kamera 1)", "192.168.1.5:5961"}, {"STUDIO (Quelle)", ""}}, true);
    const auto list = hub.flowsJson();
    REQUIRE(list["ndi"]["sources"].size() == 2);
    CHECK(list["ndi"]["available"] == true);
    CHECK(list["ndi"]["sources"][0]["monitored"] == "n1");
    CHECK(list["ndi"]["sources"][1]["monitored"].is_null());
    CHECK(list["ndi"]["sources"][1]["url"].is_null());
    hub.setNdiSources({}, false, "NDI SDK fehlt");
    CHECK(hub.flowsJson()["ndi"]["note"] == "NDI SDK fehlt");
}

TEST_CASE("NDI: Angaben der Flow-Beschreibung") {
    FlowConfig f;
    std::string error;
    REQUIRE(parseFlowSpec(Media::Ndi,
                          "HOST (Test),url=192.168.1.5:5961,format=1280x720p25,channels=8,samplerate=96000,"
                          "timecode=synth,name=Test",
                          f, error));
    CHECK(f.ndi->url == "192.168.1.5:5961");
    CHECK(f.ndi->format.width == 1280);
    CHECK(f.ndi->audioChannels == 8);
    CHECK(f.ndi->audioSampleRate == 96000);
    CHECK_FALSE(f.ndi->wallClockTimecode);
    CHECK_FALSE(parseFlowSpec(Media::Ndi, "", f, error));
    CHECK_FALSE(parseFlowSpec(Media::Ndi, "X,channels=99", f, error));
    CHECK_FALSE(parseFlowSpec(Media::Ndi, "X,samplerate=12345", f, error));
    CHECK_FALSE(parseFlowSpec(Media::Ndi, "X,timecode=foo", f, error));
    CHECK_FALSE(parseFlowSpec(Media::Ndi, "X,bogus=1", f, error));
    CHECK_FALSE(parseFlowSpec(Media::Ndi, "X,url=nonsense", f, error));

    auto parsed = parseOptions({"st2110-monitor", "--port", "0000:af:00.0", "--local-ip", "192.168.10.10",
                                "--tx-port", "0000:af:00.1", "--tx-local-ip", "192.168.10.11", "--ndi",
                                "A (B)", "--tx-ndi", "Sender,channels=2"});
    CHECK(parsed.errors.empty());
    REQUIRE(parsed.options.has_value());
    REQUIRE(parsed.options->flows.size() == 1);
    CHECK(parsed.options->flows.back().ndi.has_value());
    REQUIRE(parsed.options->txFlows.size() == 1);
    CHECK(parsed.options->txFlows[0].label == "Testsender NDI");
    FlowConfig bad;
    REQUIRE(parseFlowSpec(Media::Ndi, "X,format=1920x1080i50", bad, error));
    std::vector<std::string> errors, warnings;
    validateFlow(bad, errors, warnings);
    CHECK_FALSE(errors.empty()); // nur progressiv
}

namespace {
class NullBackend : public TxBackend {
  public:
    class Sess : public Session {};
    std::unique_ptr<Session> open(const FlowConfig&, std::string&) override {
        return std::make_unique<Sess>();
    }
};
class NullController : public FlowController {
  public:
    std::string addFlow(const FlowConfig&, std::string&) override { return "x"; }
    bool removeFlow(const std::string&, std::string&) override { return true; }
};
} // namespace

TEST_CASE("NDI-Testsender: anlegen, eindeutiger Name, JSON, keine SDP, nicht in NMOS") {
    NullBackend backend;
    TestSender sender(backend, 4, "demo", "192.168.1.5");
    FlowConfig f;
    std::string id, error;
    REQUIRE(parseFlowSpec(Media::Ndi, "Messplatz Test,format=1280x720p50", f, error));
    REQUIRE_MESSAGE(sender.add(f, false, id, error), error);
    CHECK_FALSE(sender.add(f, false, id, error));
    CHECK(error.find("existiert schon") != std::string::npos);

    FlowConfig video;
    REQUIRE(parseFlowSpec(Media::Video, "239.211.0.1:20000", video, error));
    REQUIRE(sender.add(video, false, id, error)); // gleiche (leere) Adresse eines NDI-Senders stört nicht
    FlowConfig other;
    REQUIRE(parseFlowSpec(Media::Ndi, "Zweiter", other, error));
    REQUIRE(sender.add(other, false, id, error));

    const auto json = sender.toJson();
    REQUIRE(json["flows"].size() == 3);
    CHECK(json["flows"][0]["kind"] == "ndi");
    CHECK(json["flows"][0]["ndi"]["source"] == "Messplatz Test");
    CHECK(json["flows"][0]["ndi"]["width"] == 1280);
    CHECK(json["flows"][0]["label"] == "Test-NDI t1");
    CHECK(sender.sdp("t1", error).empty());
    CHECK(error.find("keine SDP") != std::string::npos);
    CHECK_FALSE(sender.sdp("t2", error).empty());

    HubConfig hc;
    MonitorHub hub(hc);
    NullController controller;
    NmosConfig nc;
    nc.host = "10.0.0.1";
    nc.seed = "s";
    NmosApi nmos(nc, hub, &controller, &sender);
    const auto senders = json::parse(nmos.handle("GET", "/x-nmos/node/v1.3/senders", "").body);
    CHECK(senders.size() == 1); // nur der ST-2110-Sender
}

TEST_CASE("NDI: UYVY-Testbild und Vorschau-Umrechnung") {
    const uint32_t w = 320, h = 180;
    PlanarPatternGenerator gen(w, h, false, 10);
    std::vector<uint16_t> y(gen.lumaSamples()), cb(gen.chromaSamples()), cr(gen.chromaSamples());
    gen.render(y.data(), cb.data(), cr.data(), 0.5);
    std::vector<uint8_t> uyvy(static_cast<size_t>(w) * 2 * h);
    planarToUyvy8(y.data(), cb.data(), cr.data(), w, h, 10, uyvy.data(), w * 2);
    PreviewImage image;
    REQUIRE(convertNdiToRgb("UYVY", uyvy.data(), w * 2, w, h, w, image));
    CHECK(image.width == w);
    CHECK(image.height == h);
    PreviewImage reference;
    renderTestPattern(reference, w, h, 0.5, 0, false);
    int worst = 0;
    for (uint32_t bar = 0; bar < 7; ++bar) {
        const uint32_t x = (bar * 2 + 1) * w / 14;
        for (int c = 0; c < 3; ++c) {
            worst = std::max(worst,
                             std::abs(image.rgb[(5 * w + x) * 3 + c] - reference.rgb[(5 * w + x) * 3 + c]));
        }
    }
    CHECK(worst <= 6); // 8 statt 10 Bit

    PreviewImage small;
    REQUIRE(convertNdiToRgb("UYVY", uyvy.data(), w * 2, w, h, 80, small));
    CHECK(small.width == 80);
    // BGRA und ungültige Angaben
    std::vector<uint8_t> bgra(4 * 4 * 4, 0);
    for (size_t i = 0; i < bgra.size(); i += 4) {
        bgra[i] = 10;     // B
        bgra[i + 1] = 20; // G
        bgra[i + 2] = 30; // R
        bgra[i + 3] = 255;
    }
    PreviewImage color;
    REQUIRE(convertNdiToRgb("BGRA", bgra.data(), 16, 4, 4, 4, color));
    CHECK(color.rgb[0] == 30);
    CHECK(color.rgb[1] == 20);
    CHECK(color.rgb[2] == 10);
    CHECK_FALSE(convertNdiToRgb("P216", uyvy.data(), w * 2, w, h, w, color));
    CHECK_FALSE(convertNdiToRgb("UYVY", uyvy.data(), 10, w, h, w, color)); // Zeilenabstand zu klein
    CHECK_FALSE(convertNdiToRgb("UYVY", nullptr, w * 2, w, h, w, color));
}

TEST_CASE("NDI: Testton planar entspricht dem verschachtelten Testton") {
    const size_t frames = 480;
    std::vector<float> interleaved;
    generateTestTone(interleaved, 1000, frames, 3, 48000);
    std::vector<float> planar(frames * 3);
    renderTestToneFloatPlanar(planar.data(), 1000, frames, 3, 48000);
    for (size_t f = 0; f < frames; f += 17) {
        for (uint16_t c = 0; c < 3; ++c) {
            CHECK(planar[c * frames + f] == interleaved[f * 3 + c]);
        }
    }
}

#include "core/FlowTable.h"
#include "core/JpegXs.h"
#include "core/JxsAnalyzer.h"
#include "core/MonitorHub.h"
#include "core/Options.h"

#include <algorithm>
#include <doctest/doctest.h>
#include <vector>

using namespace st2110;

namespace {

JxsCodestreamInfo mainInfo() {
    JxsCodestreamInfo i;
    i.ppih = 0x3540;                // Main 422.10
    i.plev = (0x0004 << 10) | 0x03; // 2k-1, Sublev2bpp
    i.width = 1920;
    i.height = 1080;
    i.components = 3;
    i.bitDepth = 10;
    i.sx[0] = 1;
    i.sy[0] = 1;
    i.sx[1] = 2;
    i.sy[1] = 1;
    i.sx[2] = 2;
    i.sy[2] = 1;
    i.nlx = 5;
    i.nly = 2;
    i.fq = 8;
    i.bw = 20;
    i.codestreamBytes = 518400;
    return i;
}

// RTP-Paket nach RFC 9134 (T=1, K=0) mit Zählern; das erste Paket eines Bildes trägt den Codestream-Kopf.
std::vector<uint8_t> jxsPacket(uint16_t seq, uint32_t ts, bool marker, uint8_t fCounter, uint32_t index,
                               size_t payload, const std::vector<uint8_t>* header = nullptr,
                               uint8_t interlace = 0) {
    std::vector<uint8_t> p(12 + 4 + payload, 0);
    p[0] = 0x80;
    p[1] = static_cast<uint8_t>((marker ? 0x80 : 0) | 112);
    p[2] = static_cast<uint8_t>(seq >> 8);
    p[3] = static_cast<uint8_t>(seq);
    for (int i = 0; i < 4; ++i) {
        p[4 + i] = static_cast<uint8_t>(ts >> (24 - 8 * i));
    }
    p[8] = 1;
    p[9] = 2;
    p[10] = 3;
    p[11] = 4;
    const uint32_t sep = index / 2048;
    const uint32_t pc = index % 2048;
    const uint32_t w = (1u << 31) | ((marker ? 1u : 0u) << 29) | (static_cast<uint32_t>(interlace) << 27) |
                       (static_cast<uint32_t>(fCounter & 0x1F) << 22) | (sep << 11) | pc;
    for (int i = 0; i < 4; ++i) {
        p[12 + i] = static_cast<uint8_t>(w >> (24 - 8 * i));
    }
    if (header) {
        std::copy(header->begin(), header->end(), p.begin() + 16);
    }
    return p;
}

} // namespace

TEST_CASE("JPEG XS: RFC-9134-Kopf lesen") {
    const auto p = jxsPacket(500, 123456, true, 21, 2049, 100);
    JxsPacket parsed;
    REQUIRE(parseJxsPacket(p.data(), p.size(), parsed));
    CHECK(parsed.version == 2);
    CHECK(parsed.marker);
    CHECK(parsed.payloadType == 112);
    CHECK(parsed.sequence == 500);
    CHECK(parsed.timestamp == 123456);
    CHECK(parsed.header.sequential);
    CHECK_FALSE(parsed.header.sliceMode);
    CHECK(parsed.header.last);
    CHECK(parsed.header.frameCounter == 21);
    CHECK(parsed.header.sepCounter == 1);
    CHECK(parsed.header.packetCounter == 1);
    CHECK(parsed.payloadBytes == 100);
    const auto fields = jxsPacket(1, 2, false, 31, 0, 8, nullptr, 3);
    REQUIRE(parseJxsPacket(fields.data(), fields.size(), parsed));
    CHECK(parsed.header.interlace == 3);
    CHECK(parsed.header.frameCounter == 31);
    CHECK_FALSE(parseJxsPacket(p.data(), 15, parsed));
}

TEST_CASE("JPEG XS: Codestream-Kopf bauen und lesen, Namen nach ISO/IEC 21122-2") {
    const auto header = buildJxsCodestreamHeader(mainInfo());
    const auto parsed = parseJxsCodestreamHeader(header.data(), header.size());
    REQUIRE(parsed.has_value());
    CHECK(parsed->width == 1920);
    CHECK(parsed->height == 1080);
    CHECK(parsed->components == 3);
    CHECK(parsed->bitDepth == 10);
    CHECK(parsed->ppih == 0x3540);
    CHECK(parsed->nlx == 5);
    CHECK(parsed->nly == 2);
    CHECK(parsed->fq == 8);
    CHECK(parsed->codestreamBytes == 518400);
    CHECK(jxsProfileName(parsed->ppih) == "Main 422.10");
    CHECK(jxsLevelName(parsed->plev) == "2k-1");
    CHECK(jxsSublevelName(parsed->plev) == "Sublev2bpp");
    CHECK(jxsSamplingName(*parsed) == "YCbCr 4:2:2");
    CHECK(jxsProfileName(0x6EC0) == "MLS.12");
    CHECK(jxsProfileName(0x1234).empty());
    // kein SOC, abgeschnittene Köpfe
    const std::vector<uint8_t> noSoc{0x00, 0x01, 0x02};
    CHECK_FALSE(parseJxsCodestreamHeader(noSoc.data(), noSoc.size()).has_value());
    CHECK_FALSE(parseJxsCodestreamHeader(header.data(), 20).has_value());
    // RGB mit Farbtransformation
    JxsCodestreamInfo rgb = mainInfo();
    rgb.sx[1] = 1;
    rgb.sx[2] = 1;
    rgb.cpih = 1;
    const auto h2 = buildJxsCodestreamHeader(rgb);
    CHECK(jxsSamplingName(*parseJxsCodestreamHeader(h2.data(), h2.size())) == "RGB");
}

TEST_CASE("JPEG XS: Strom ohne Fehler, danach Paketverlust und springender F-Zähler") {
    VideoFormat format;
    format.width = 1920;
    format.height = 1080;
    format.rate = FrameRate::P25;
    JxsAnalyzer a(format);
    const auto header = buildJxsCodestreamHeader(mainInfo());
    const uint64_t base = 1'700'000'000ULL * 1'000'000'000ULL;
    const uint32_t packets = 40;
    uint16_t seq = 10;
    double t = 0;
    auto sendFrame = [&](int frame, uint8_t fCounter, bool skipOne) {
        const uint64_t epoch = base + static_cast<uint64_t>(frame) * 40'000'000ULL;
        const uint64_t seconds = epoch / 1'000'000'000ULL;
        const uint64_t rest = epoch % 1'000'000'000ULL;
        const auto ts = static_cast<uint32_t>(seconds * 90000ULL + rest * 90000ULL / 1'000'000'000ULL);
        for (uint32_t i = 0; i < packets; ++i) {
            const bool last = i + 1 == packets;
            const auto p = jxsPacket(seq++, ts, last, fCounter, i, 1000, i == 0 ? &header : nullptr);
            if (skipOne && i == 7) {
                continue;
            }
            a.addPacket(p.data(), p.size(), epoch + 300'000 + i * 900'000ULL, true, t);
            t += 0.001;
        }
    };
    for (int f = 0; f < 5; ++f) {
        sendFrame(f, static_cast<uint8_t>(f), false);
    }
    auto j = a.toJson(t, 60, 100);
    CHECK(j["frames"] == 4); // das letzte Bild ist noch offen
    CHECK(j["lost"] == 0);
    CHECK(j["verdict"] == "ok");
    CHECK(j["format"]["profile"] == "Main 422.10");
    CHECK(j["format"]["level"] == "2k-1");
    CHECK(j["format"]["width"] == 1920);
    CHECK(j["format"]["sampling"] == "YCbCr 4:2:2");
    CHECK(j["format"]["bitDepth"] == 10);
    CHECK(j["mode"]["packetization"] == "Codestream (K=0)");
    CHECK(j["frameSize"]["cbr"] == true);
    CHECK(j["frameSize"]["lastPackets"] == packets);
    CHECK(j["frameSize"]["lastBytes"] == packets * 1000ULL);
    CHECK(j["rtpStep"]["min"] == 3600);
    CHECK(j["rtpStep"]["max"] == 3600);
    CHECK(j["latency"]["minUs"].get<double>() == doctest::Approx(300).epsilon(0.05));
    CHECK(j["sendDuration"]["lastPct"].get<double>() ==
          doctest::Approx(87.75).epsilon(0.02)); // 39 × 0,9 ms / 40 ms
    CHECK(j["system10"].size() == 4);
    // F-Zähler springt (Bild 5 trägt 9 statt 5) und ein Paket fehlt
    sendFrame(5, 9, true);
    sendFrame(6, 10, false);
    j = a.toJson(t, 60, 100);
    CHECK(j["lost"] == 1);
    CHECK(j["frameCounterErrors"] == 1);
    CHECK(j["verdict"] == "failed");
}

TEST_CASE("JPEG XS: Flow-Angabe, SDP und Überwachung im Hub") {
    FlowConfig f;
    std::string error;
    REQUIRE(parseFlowSpec(
        Media::Jxs, "239.1.1.7:20000,format=1920x1080i50,pt=112,bpp=5/2,packetization=0,name=JXS", f, error));
    REQUIRE(f.jxs);
    CHECK(f.jxs->format.interlaced);
    CHECK(f.jxs->bppNumerator == 5);
    CHECK(f.jxs->bppDenominator == 2);
    CHECK(std::string(f.kind()) == "jxs");
    CHECK(f.formatName() == "JPEG XS 1920x1080i50");
    CHECK_FALSE(parseFlowSpec(Media::Jxs, "239.1.1.7:20000,bpp=0", f, error));
    CHECK_FALSE(parseFlowSpec(Media::Jxs, "239.1.1.7:20000,packetization=2", f, error));

    const std::string sdp =
        "v=0\r\no=- 1 1 IN IP4 10.0.0.1\r\ns=Studio\r\nt=0 0\r\n"
        "m=video 20000 RTP/AVP 112\r\nc=IN IP4 239.1.1.7/32\r\na=rtpmap:112 jxsv/90000\r\n"
        "a=fmtp:112 packetmode=0; profile=Main422.10; level=2k-1; sublevel=Sublev3bpp; depth=10; width=1920; "
        "height=1080; "
        "exactframerate=50; sampling=YCbCr-4:2:2; colorimetry=BT709; TCS=SDR; RANGE=NARROW; TP=2110TPNL; "
        "SSN=ST2110-22:2019\r\n";
    std::vector<std::string> errors;
    const auto flows = flowsFromSdp(sdp, errors);
    REQUIRE(flows.size() == 1);
    CHECK(errors.empty());
    REQUIRE(flows[0].jxs);
    CHECK(flows[0].jxs->payloadType == 112);
    CHECK(flows[0].jxs->format.width == 1920);
    CHECK(flows[0].jxs->format.rate == FrameRate::P50);
    CHECK(flows[0].jxs->format.color.colorimetry == Colorimetry::Bt709);
    CHECK(flows[0].jxs->format.color.range == SignalRange::Narrow);

    HubConfig c;
    c.demo = true;
    c.maxFlows = 4;
    MonitorHub hub(c);
    auto monitor = hub.addFlow(f, error);
    REQUIRE(monitor);
    CHECK(monitor->id() == "j1");
    const auto header = buildJxsCodestreamHeader(mainInfo());
    const auto packet = jxsPacket(1, 1000, true, 0, 0, 100, &header, 2);
    monitor->onJxsPacket(packet.data(), packet.size(), 1'700'000'000ULL * 1'000'000'000ULL, true);
    const auto snap = hub.snapshot("j1");
    CHECK(snap["flow"]["kind"] == "jxs");
    CHECK(snap["flow"]["jxs"]["packets"] == 1);
    CHECK(snap["flow"]["jxs"]["format"]["profile"] == "Main 422.10");
    CHECK(snap["flow"]["jxs"]["color"]["name"] == "BT709 SDR NARROW");
    CHECK(snap["flow"]["jxs"]["color"]["colorimetryGiven"] == false);
    CHECK(snap["flow"].contains("system10"));
    CHECK(snap["flows"][0]["verdict"]["P"].is_string());
}

TEST_CASE("Erkennung: JPEG-XS-Strom im Netz") {
    FlowTable table;
    const auto header = buildJxsCodestreamHeader(mainInfo());
    double now = 0;
    uint16_t seq = 0;
    for (int frame = 0; frame < 60; ++frame) {
        PacketInfo p;
        p.srcIp = 0x0A000001;
        p.dstIp = (239u << 24) | 0x640003;
        p.srcPort = 10000;
        p.dstPort = 20000;
        p.rtp = true;
        p.payloadType = 112;
        p.ssrc = 5;
        p.timestamp = static_cast<uint32_t>(frame) * 3600;
        p.wireBytes = 1456;
        p.rtpPayload = 1384;
        p.sequence = seq++;
        p.jxsStart = true;
        p.jxsWidth = 1920;
        p.jxsHeight = 1080;
        p.jxsPpih = 0x3540;
        p.jxsPlev = (0x0004 << 10) | 0x03;
        p.jxsComponents = 3;
        p.jxsBitDepth = 10;
        table.observe(p, now);
        now += 0.0005;
        p.jxsStart = false;
        p.sequence = seq++;
        p.marker = true;
        table.observe(p, now, 300);
        now += 0.0395;
    }
    const auto list = table.list(now);
    REQUIRE(list.size() == 1);
    CHECK(list[0].kind == "jxs");
    CHECK(list[0].jxsWidth == 1920);
    CHECK(list[0].formatGuess() == "JPEG XS 1920x1080p25 Main 422.10");
    const auto json = discoveredFlowToJson(list[0], now, "");
    CHECK(json["jxs"]["level"] == "2k-1");
    CHECK(json["jxs"]["sublevel"] == "Sublev2bpp");
}

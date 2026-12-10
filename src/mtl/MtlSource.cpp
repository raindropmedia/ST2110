#include "mtl/MtlSource.h"

#include "core/AncAnalyzer.h"
#include "core/FrameCheck.h"
#include "core/TestSender.h"
#include "core/TestSignal.h"
#include "ndi/NdiSource.h"
#ifdef ST2110_WITH_SVT_JPEGXS
#include "jxs/JxsDecoder.h"
#include "jxs/JxsEncoder.h"
#endif

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mtl_api.h>
#include <mutex>
#include <st20_api.h>
#include <st30_api.h>
#include <st30_pipeline_api.h>
#include <st40_api.h>
#include <st_pipeline_api.h>
#include <thread>
#include <vector>

namespace st2110 {
namespace {

enum st_fps toMtlFps(FrameRate rate) {
    switch (rate) {
    case FrameRate::P23_98:
        return ST_FPS_P23_98;
    case FrameRate::P24:
        return ST_FPS_P24;
    case FrameRate::P25:
        return ST_FPS_P25;
    case FrameRate::P29_97:
        return ST_FPS_P29_97;
    case FrameRate::P30:
        return ST_FPS_P30;
    case FrameRate::P50:
        return ST_FPS_P50;
    case FrameRate::P59_94:
        return ST_FPS_P59_94;
    case FrameRate::P60:
        return ST_FPS_P60;
    case FrameRate::P100:
        return ST_FPS_P100;
    case FrameRate::P119_88:
        return ST_FPS_P119_88;
    case FrameRate::P120:
        return ST_FPS_P120;
    }
    return ST_FPS_MAX;
}

// Transportformat nach ST 2110-20 (RFC 4175) für Abtastung und Tiefe.
enum st20_fmt toMtlFmt(const PixelFormat& pf) {
    struct Row {
        Sampling s;
        int d;
        enum st20_fmt fmt;
    };
    static const Row rows[] = {
        {Sampling::Ycbcr422, 8, ST20_FMT_YUV_422_8BIT},
        {Sampling::Ycbcr422, 10, ST20_FMT_YUV_422_10BIT},
        {Sampling::Ycbcr422, 12, ST20_FMT_YUV_422_12BIT},
        {Sampling::Ycbcr422, 16, ST20_FMT_YUV_422_16BIT},
        {Sampling::Ycbcr420, 8, ST20_FMT_YUV_420_8BIT},
        {Sampling::Ycbcr420, 10, ST20_FMT_YUV_420_10BIT},
        {Sampling::Ycbcr420, 12, ST20_FMT_YUV_420_12BIT},
        {Sampling::Ycbcr420, 16, ST20_FMT_YUV_420_16BIT},
        {Sampling::Ycbcr444, 8, ST20_FMT_YUV_444_8BIT},
        {Sampling::Ycbcr444, 10, ST20_FMT_YUV_444_10BIT},
        {Sampling::Ycbcr444, 12, ST20_FMT_YUV_444_12BIT},
        {Sampling::Ycbcr444, 16, ST20_FMT_YUV_444_16BIT},
        {Sampling::Rgb, 8, ST20_FMT_RGB_8BIT},
        {Sampling::Rgb, 10, ST20_FMT_RGB_10BIT},
        {Sampling::Rgb, 12, ST20_FMT_RGB_12BIT},
        {Sampling::Rgb, 16, ST20_FMT_RGB_16BIT},
    };
    for (const auto& r : rows) {
        if (r.s == pf.sampling && r.d == pf.depth) {
            return r.fmt;
        }
    }
    return ST20_FMT_YUV_422_10BIT;
}

enum st20_packing toMtlPacking(Packing p) {
    switch (p) {
    case Packing::Gpm:
        return ST20_PACKING_GPM;
    case Packing::GpmSl:
        return ST20_PACKING_GPM_SL;
    case Packing::Bpm:
        break;
    }
    return ST20_PACKING_BPM;
}

enum st30_ptime toMtlPtime(PacketTime p) {
    switch (p) {
    case PacketTime::P125us:
        return ST30_PTIME_125US;
    case PacketTime::P250us:
        return ST30_PTIME_250US;
    case PacketTime::P333us:
        return ST30_PTIME_333US;
    case PacketTime::P1ms:
        return ST30_PTIME_1MS;
    case PacketTime::P4ms:
        return ST30_PTIME_4MS;
    }
    return ST30_PTIME_1MS;
}

enum mtl_log_level toMtlLogLevel(LogLevel level) {
    switch (level) {
    case LogLevel::Debug:
        return MTL_LOG_LEVEL_DEBUG;
    case LogLevel::Info:
        return MTL_LOG_LEVEL_INFO;
    case LogLevel::Notice:
        return MTL_LOG_LEVEL_NOTICE;
    case LogLevel::Warning:
        return MTL_LOG_LEVEL_WARNING;
    case LogLevel::Error:
        return MTL_LOG_LEVEL_ERR;
    }
    return MTL_LOG_LEVEL_INFO;
}

Compliance toCompliance(enum st_rx_tp_compliant value) {
    switch (value) {
    case ST_RX_TP_COMPLIANT_NARROW:
        return Compliance::Narrow;
    case ST_RX_TP_COMPLIANT_WIDE:
        return Compliance::Wide;
    default:
        return Compliance::Failed;
    }
}

FrameTiming toFrameTiming(const struct st20_rx_tp_meta& tp) {
    FrameTiming out;
    out.cinstMin = tp.cinst_min;
    out.cinstMax = tp.cinst_max;
    out.cinstAvg = tp.cinst_avg;
    out.vrxMin = tp.vrx_min;
    out.vrxMax = tp.vrx_max;
    out.vrxAvg = tp.vrx_avg;
    out.iptMinNs = tp.ipt_min;
    out.iptMaxNs = tp.ipt_max;
    out.iptAvgNs = tp.ipt_avg;
    out.fptNs = tp.fpt;
    out.latencyNs = tp.latency;
    out.rtpOffset = tp.rtp_offset;
    out.rtpTsDelta = tp.rtp_ts_delta;
    out.compliance = toCompliance(tp.compliant);
    out.failedCause.assign(tp.failed_cause, strnlen(tp.failed_cause, sizeof(tp.failed_cause)));
    out.packets = tp.pkts_cnt;
    return out;
}

AudioTiming toAudioTiming(const struct st30_rx_tp_meta& tp) {
    AudioTiming out;
    out.dpvrMinUs = tp.dpvr_min;
    out.dpvrMaxUs = tp.dpvr_max;
    out.dpvrAvgUs = tp.dpvr_avg;
    out.iptMinNs = tp.ipt_min;
    out.iptMaxNs = tp.ipt_max;
    out.iptAvgNs = tp.ipt_avg;
    out.tsdfUs = tp.tsdf;
    out.compliance = toCompliance(tp.compliant);
    out.failedCause.assign(tp.failed_cause, strnlen(tp.failed_cause, sizeof(tp.failed_cause)));
    out.packets = tp.pkts_cnt;
    return out;
}

PassCriteria toPassCriteria(const struct st20_rx_tp_pass& pass) {
    PassCriteria out;
    out.cinstMaxNarrow = pass.cinst_max_narrow;
    out.cinstMaxWide = pass.cinst_max_wide;
    out.vrxMaxNarrow = pass.vrx_max_narrow;
    out.vrxMaxWide = pass.vrx_max_wide;
    out.trOffsetNs = pass.tr_offset;
    out.latencyMaxNs = pass.latency_max;
    out.latencyMinNs = pass.latency_min;
    out.rtpOffsetMax = pass.rtp_offset_max;
    out.rtpOffsetMin = pass.rtp_offset_min;
    out.rtpTsDeltaMax = pass.rtp_ts_delta_max;
    out.rtpTsDeltaMin = pass.rtp_ts_delta_min;
    return out;
}

StreamCounters toCounters(const struct st_rx_user_stats& c, uint64_t framesIncomplete) {
    StreamCounters out;
    for (size_t i = 0; i < kPathCount; ++i) {
        out.paths[i].packets = c.port[i].packets;
        out.paths[i].bytes = c.port[i].bytes;
        out.paths[i].lost = c.port[i].lost_packets;
        out.paths[i].reordered = c.port[i].reordered_packets;
        out.paths[i].duplicates = c.port[i].duplicates_same_port;
        out.paths[i].errors = c.port[i].err_packets;
    }
    out.received = c.stat_pkts_received;
    out.lost = c.stat_lost_packets;
    out.unrecovered = c.stat_pkts_unrecovered;
    out.redundant = c.stat_pkts_redundant;
    out.wrongPayloadType = c.stat_pkts_wrong_pt_dropped;
    out.wrongSsrc = c.stat_pkts_wrong_ssrc_dropped;
    out.framesIncomplete = framesIncomplete;
    return out;
}

bool toIpv4(const std::string& text, uint8_t* out) {
    return inet_pton(AF_INET, text.c_str(), out) == 1;
}

} // namespace

// Eine Sitzung des Testsenders: eigener Thread, der Bilder bzw. Tonblöcke füllt. MTL taktet die
// Ausgabe (get_frame blockiert, bis ein Puffer frei ist) und setzt die Zeitstempel aus der PTP-Zeit.
struct TxSession : TxBackend::Session {
    FlowConfig flow;
    st20p_tx_handle video = nullptr;
    st30p_tx_handle audio = nullptr;
    // ST 2110-40: Frame-Ebene; alle Puffer enthalten denselben Inhalt, get_next_frame reicht sie reihum
    // weiter.
    st40_tx_handle anc = nullptr;
    std::vector<uint8_t> ancData;
    std::atomic<uint16_t> ancNextFrame{0};
    static constexpr uint16_t kAncFrames = 3;
    // ST 2110-20 auf Frame-Ebene (st20_tx) für alle Pixelformate außer YCbCr 4:2:2 10 Bit und für GPM: Das
    // Testbild liegt schon als Folge von Pixelgruppen vor (PixelPatternGenerator), MTL wandelt nichts.
    st20_tx_handle framed = nullptr;
    std::unique_ptr<PixelPatternGenerator> pixelPattern;
    static constexpr uint16_t kFramedBuffers = 3;
    struct FramedSlot {
        std::atomic<int> state{0}; // 0 frei, 1 gefüllt, 2 wird gesendet
        bool secondField = false;
    };
    FramedSlot slots[kFramedBuffers];
    std::atomic<uint16_t> framedNext{0};
    std::mutex framedMutex;
    std::condition_variable framedCv;
    // ST 2110-22: Das Testbild kodiert der SVT-JPEG-XS-Encoder in einem eigenen Thread direkt in die
    // Bildpuffer von st22_tx (Codestream-Paketierung, MTL setzt die RFC-9134-Köpfe).
    st22_tx_handle jxsTx = nullptr;
#ifdef ST2110_WITH_SVT_JPEGXS
    std::unique_ptr<JxsEncoder> jxsEncoder;
    std::unique_ptr<PlanarPatternGenerator> planar;
#endif
    size_t jxsBytes[3] = {0, 0, 0};
    // ST 2022-6: RTP-Passthrough über eine st20-Sitzung auf RTP-Ebene (MTL kennt ST 2022-6 nicht).
    st20_tx_handle hbrmt = nullptr;
    mtl_handle mtlHandle = nullptr;
    std::unique_ptr<TestPatternGenerator> pattern;
    std::atomic<bool> stopping{false};
    std::thread thread;

    ~TxSession() override { stop(); }

    void stop() {
        stopping = true;
        framedCv.notify_all();
        if (thread.joinable()) {
            thread.join();
        }
        if (video != nullptr) {
            st20p_tx_free(video);
            video = nullptr;
        }
        if (audio != nullptr) {
            st30p_tx_free(audio);
            audio = nullptr;
        }
        if (anc != nullptr) {
            st40_tx_free(anc);
            anc = nullptr;
        }
        if (hbrmt != nullptr) {
            st20_tx_free(hbrmt);
            hbrmt = nullptr;
        }
        if (framed != nullptr) {
            st20_tx_free(framed);
            framed = nullptr;
        }
        if (jxsTx != nullptr) {
            st22_tx_free(jxsTx);
            jxsTx = nullptr;
        }
    }

    // Port und Ziel eintragen (ohne ST 2022-7).
    static bool fillPort(struct st_tx_port& port, const std::string& txPort, const FlowConfig& flow,
                         std::string& error) {
        port.num_port = 1;
        std::snprintf(port.port[0], MTL_PORT_MAX_LEN, "%s", txPort.c_str());
        if (!toIpv4(flow.primary().ip, port.dip_addr[0])) {
            error = "Ungültige Zieladresse: " + flow.primary().ip;
            return false;
        }
        port.udp_port[0] = flow.primary().udpPort;
        port.payload_type = flow.payloadType();
        return true;
    }

    bool open(mtl_handle mtl, const std::string& txPort, std::string& error) {
        if (flow.video && (!flow.video->format.pixel.isDefault() || flow.video->packing != Packing::Bpm)) {
            return openFramed(mtl, txPort, error);
        }
        if (flow.video) {
            const auto& v = *flow.video;
            struct st20p_tx_ops ops {};
            ops.name = flow.label.c_str();
            ops.priv = this;
            if (!fillPort(ops.port, txPort, flow, error)) {
                return false;
            }
            ops.width = v.format.width;
            ops.height = v.format.height;
            ops.fps = toMtlFps(v.format.rate);
            ops.interlaced = v.format.interlaced;
            // Das Testbild liegt schon im Transportformat vor: keine Wandlung in MTL.
            ops.input_fmt = ST_FRAME_FMT_YUV422RFC4175PG2BE10;
            ops.transport_fmt = ST20_FMT_YUV_422_10BIT;
            ops.transport_pacing = ST21_PACING_NARROW;
            ops.device = ST_PLUGIN_DEVICE_AUTO;
            ops.framebuff_cnt = 3;
            ops.start_vrx = v.startVrx;
            ops.flags = ST20P_TX_FLAG_BLOCK_GET;
            pattern =
                std::make_unique<TestPatternGenerator>(v.format.width, v.format.height, v.format.interlaced);
            video = st20p_tx_create(mtl, &ops);
            if (video == nullptr) {
                error = "st20p_tx_create fehlgeschlagen (Format, Adresse, Sendeport; Details im MTL-Log).";
                return false;
            }
            thread = std::thread([this] { videoLoop(); });
            return true;
        }
        if (flow.jxs) {
            return openJxs(mtl, txPort, error);
        }
        if (flow.anc) {
            return openAnc(mtl, txPort, error);
        }
        if (flow.hbrmt) {
            return openHbrmt(mtl, txPort, error);
        }
        const auto& a = *flow.audio;
        struct st30p_tx_ops ops {};
        ops.name = flow.label.c_str();
        ops.priv = this;
        if (!fillPort(ops.port, txPort, flow, error)) {
            return false;
        }
        ops.fmt = a.format.bitDepth == 16 ? ST30_FMT_PCM16 : ST30_FMT_PCM24;
        ops.channel = a.format.channels;
        ops.sampling = a.format.sampleRate == 96000 ? ST30_SAMPLING_96K : ST30_SAMPLING_48K;
        ops.ptime = toMtlPtime(a.format.ptime);
        ops.framebuff_cnt = 4;
        // Blöcke zu 10 ms: wenig Aufwand je Block, Ton bleibt nah an der Echtzeit.
        const int size = st30_calculate_framebuff_size(ops.fmt, ops.ptime, ops.sampling, ops.channel,
                                                       10ULL * 1000 * 1000, nullptr);
        if (size <= 0) {
            error = "Tonformat wird von MTL nicht unterstützt (st30_calculate_framebuff_size).";
            return false;
        }
        ops.framebuff_size = static_cast<uint32_t>(size);
        ops.flags = ST30P_TX_FLAG_BLOCK_GET;
        audio = st30p_tx_create(mtl, &ops);
        if (audio == nullptr) {
            error = "st30p_tx_create fehlgeschlagen (Format, Adresse, Sendeport; keine freie Sende-Queue? "
                    "Ton mit Paketzeit unter 1 ms braucht zwei Queues, --max-tx-flows erhöhen; Details im "
                    "MTL-Log).";
            return false;
        }
        thread = std::thread([this] { audioLoop(); });
        return true;
    }

    // ST 2110-40: Testdaten (Zeitcode, AFD, Untertitel, Payload-ID) in jedem Bild. Die Nutzdaten sind
    // Platzhalter, keine gültigen Inhalte; DID, SDID, Zeilen und Zeitbezug stimmen. MTL ergänzt Parität,
    // Prüfsumme und RTP-Aufbau selbst.
    static int onAncNextFrame(void* priv, uint16_t* next, struct st40_tx_frame_meta*) {
        auto* self = static_cast<TxSession*>(priv);
        const uint16_t idx = self->ancNextFrame.load();
        *next = idx;
        self->ancNextFrame = static_cast<uint16_t>((idx + 1) % kAncFrames);
        return 0;
    }

    bool openAnc(mtl_handle mtl, const std::string& txPort, std::string& error) {
        const auto& d = *flow.anc;
        struct st40_tx_ops ops {};
        ops.name = flow.label.c_str();
        ops.priv = this;
        ops.num_port = 1;
        std::snprintf(ops.port[0], MTL_PORT_MAX_LEN, "%s", txPort.c_str());
        if (!toIpv4(flow.primary().ip, ops.dip_addr[0])) {
            error = "Ungültige Zieladresse: " + flow.primary().ip;
            return false;
        }
        ops.udp_port[0] = flow.primary().udpPort;
        ops.type = ST40_TYPE_FRAME_LEVEL;
        ops.fps = toMtlFps(d.format.rate);
        ops.payload_type = d.payloadType;
        ops.interlaced = d.format.interlaced;
        ops.framebuff_cnt = kAncFrames;
        ops.get_next_frame = &TxSession::onAncNextFrame;
        anc = st40_tx_create(mtl, &ops);
        if (anc == nullptr) {
            error = "st40_tx_create fehlgeschlagen (Format, Adresse, Sendeport, keine freie Sende-Queue; "
                    "Details im "
                    "MTL-Log).";
            return false;
        }
        struct Item {
            uint8_t did, sdid;
            uint16_t line;
            uint16_t size;
        };
        const Item items[] = {
            {0x41, 0x01, 10, 4}, {0x60, 0x60, 9, 16}, {0x41, 0x05, 11, 8}, {0x61, 0x01, 12, 42}};
        size_t total = 0;
        for (const auto& it : items) {
            total += it.size;
        }
        ancData.assign(total, 0);
        for (size_t i = 0; i < ancData.size(); ++i) {
            ancData[i] = static_cast<uint8_t>(0x10 + i);
        }
        for (uint16_t f = 0; f < kAncFrames; ++f) {
            auto* frame = static_cast<struct st40_frame*>(st40_tx_get_framebuffer(anc, f));
            if (frame == nullptr) {
                error = "st40_tx_get_framebuffer lieferte keinen Puffer.";
                return false;
            }
            uint16_t offset = 0;
            uint32_t n = 0;
            for (const auto& it : items) {
                struct st40_meta& m = frame->meta[n++];
                m.c = 0;
                m.line_number = it.line;
                m.hori_offset = 0;
                m.s = 0;
                m.stream_num = 0;
                m.did = it.did;
                m.sdid = it.sdid;
                m.udw_size = it.size;
                m.udw_offset = offset;
                offset = static_cast<uint16_t>(offset + it.size);
            }
            frame->meta_num = n;
            frame->data = ancData.data();
            frame->data_size = static_cast<uint32_t>(ancData.size());
        }
        return true;
    }

    // ST 2022-6: Datagramme mit 1376 Byte Nutzlast (SD-SDI 625 Zeilen, 25 Hz, 4:2:2 10 Bit, Nutzlast mit
    // Platzhalterdaten). MTL überschreibt im RTP-Passthrough bei Bildwechsel den Zeitstempel; mit
    // ST20_TX_FLAG_USER_TIMESTAMP bleibt er erhalten. MTL erkennt Bilder am wechselnden RTP-Zeitstempel,
    // deshalb trägt hier jedes Datagramm eines Bildes denselben Zeitstempel (27 MHz, Bildbeginn) statt eines
    // eigenen je Datagramm, und CF = 0 (kein Video-Zeitstempel). Die Norm sieht Zeitstempel je Datagramm vor.
    static int onHbrmtDone(void*) { return 0; }

    bool openHbrmt(mtl_handle mtl, const std::string& txPort, std::string& error) {
        mtlHandle = mtl;
        const auto& h = *flow.hbrmt;
        struct st20_tx_ops ops {};
        ops.name = flow.label.c_str();
        ops.priv = this;
        ops.num_port = 1;
        std::snprintf(ops.port[0], MTL_PORT_MAX_LEN, "%s", txPort.c_str());
        if (!toIpv4(flow.primary().ip, ops.dip_addr[0])) {
            error = "Ungültige Zieladresse: " + flow.primary().ip;
            return false;
        }
        ops.udp_port[0] = flow.primary().udpPort;
        ops.type = ST20_TYPE_RTP_LEVEL;
        ops.pacing = ST21_PACING_NARROW;
        ops.packing = ST20_PACKING_BPM;
        // Platzhalter für die Taktung: MTL verteilt rtp_frame_total_pkts Pakete auf die Bildzeit.
        ops.width = 1920;
        ops.height = 1080;
        ops.fps = ST_FPS_P25;
        ops.fmt = ST20_FMT_YUV_422_10BIT;
        ops.payload_type = h.payloadType;
        ops.flags = ST20_TX_FLAG_USER_TIMESTAMP;
        ops.rtp_ring_size = 8192;
        ops.rtp_frame_total_pkts = kHbrmtDatagrams;
        ops.rtp_pkt_size = static_cast<uint16_t>(kHbrmtPacketBytes);
        ops.notify_rtp_done = &TxSession::onHbrmtDone;
        hbrmt = st20_tx_create(mtl, &ops);
        if (hbrmt == nullptr) {
            error = "st20_tx_create (RTP-Passthrough für ST 2022-6) fehlgeschlagen (Adresse, Sendeport, "
                    "keine freie "
                    "Sende-Queue; Details im MTL-Log).";
            return false;
        }
        thread = std::thread([this] { hbrmtLoop(); });
        return true;
    }

    // Datagramme je Bild (ST 2022-6 Abschnitt 6.5, 625 Zeilen, 864 Samples, 10 Bit 4:2:2) und Paketgröße.
    static constexpr uint32_t kHbrmtDatagrams = 982;
    static constexpr size_t kHbrmtPacketBytes = 12 + 8 + 1376;

    void hbrmtLoop() {
        const double periodNs = 40e6; // 25 Hz
        const uint32_t pt = flow.hbrmt->payloadType;
        // Erstes Bild: nächste volle Bildperiode nach der PTP-Zeit; danach zählt der Zeitstempel je Bild
        // weiter.
        const uint64_t now = mtl_ptp_read_time(mtlHandle);
        uint64_t frame = static_cast<uint64_t>(static_cast<double>(now) / periodNs) + 2;
        uint16_t seq = 0;
        uint32_t index = 0;
        uint32_t ts = ticks27(frame, periodNs);
        while (!stopping) {
            void* usrptr = nullptr;
            void* mbuf = st20_tx_get_mbuf(hbrmt, &usrptr);
            if (mbuf == nullptr) {
                std::this_thread::sleep_for(std::chrono::microseconds(50));
                continue;
            }
            auto* p = static_cast<uint8_t*>(usrptr);
            const bool last = index + 1 == kHbrmtDatagrams;
            p[0] = 0x80; // V=2, P=0, X=0, CC=0
            p[1] = static_cast<uint8_t>((last ? 0x80 : 0x00) | (pt & 0x7F));
            p[2] = static_cast<uint8_t>(seq >> 8);
            p[3] = static_cast<uint8_t>(seq);
            put32(p + 4, ts);
            put32(p + 8, 0x32303232); // SSRC (vom Sender frei wählbar)
            // Nutzdaten-Header: F=1, FRCount, R=2 (UTC), CF=0 | FRAME 0x11 (625), FRATE 0x18 (25 Hz), SAMPLE
            // 1
            put32(p + 12, (1u << 27) | (static_cast<uint32_t>(frame & 0xFF) << 16) | (2u << 14));
            put32(p + 16, (0x11u << 20) | (0x18u << 12) | (0x01u << 8));
            std::memset(p + 20, static_cast<int>(0x20 + (index & 0x3F)), 1376);
            st20_tx_put_mbuf(hbrmt, mbuf, static_cast<uint16_t>(kHbrmtPacketBytes));
            ++seq;
            if (last) {
                index = 0;
                ++frame;
                ts = ticks27(frame, periodNs);
            } else {
                ++index;
            }
        }
    }

    static void put32(uint8_t* at, uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            at[i] = static_cast<uint8_t>(v >> (24 - 8 * i));
        }
    }

    static uint32_t ticks27(uint64_t frame, double periodNs) {
        const auto ns = static_cast<uint64_t>(static_cast<long double>(frame) * periodNs);
        return static_cast<uint32_t>((ns / 1'000'000'000ULL) * 27'000'000ULL +
                                     (ns % 1'000'000'000ULL) * 27'000'000ULL / 1'000'000'000ULL);
    }

    // --- ST 2110-20 auf Frame-Ebene ---
    static int onFramedNext(void* priv, uint16_t* next, struct st20_tx_frame_meta* meta) {
        auto* self = static_cast<TxSession*>(priv);
        const uint16_t i = self->framedNext.load();
        if (self->slots[i].state.load() != 1) {
            return -EBUSY; // noch nicht gefüllt: MTL fragt erneut
        }
        self->slots[i].state = 2;
        *next = i;
        meta->second_field = self->slots[i].secondField;
        self->framedNext = static_cast<uint16_t>((i + 1) % kFramedBuffers);
        return 0;
    }

    static int onFramedDone(void* priv, uint16_t idx, struct st20_tx_frame_meta*) {
        auto* self = static_cast<TxSession*>(priv);
        self->slots[idx].state = 0;
        self->framedCv.notify_all();
        return 0;
    }

    bool openFramed(mtl_handle mtl, const std::string& txPort, std::string& error) {
        const auto& v = *flow.video;
        struct st20_tx_ops ops {};
        ops.name = flow.label.c_str();
        ops.priv = this;
        ops.num_port = 1;
        std::snprintf(ops.port[0], MTL_PORT_MAX_LEN, "%s", txPort.c_str());
        if (!toIpv4(flow.primary().ip, ops.dip_addr[0])) {
            error = "Ungültige Zieladresse: " + flow.primary().ip;
            return false;
        }
        ops.udp_port[0] = flow.primary().udpPort;
        ops.type = ST20_TYPE_FRAME_LEVEL;
        ops.pacing = ST21_PACING_NARROW;
        ops.packing = toMtlPacking(v.packing);
        ops.width = v.format.width;
        ops.height = v.format.height;
        ops.fps = toMtlFps(v.format.rate);
        ops.interlaced = v.format.interlaced;
        ops.fmt = toMtlFmt(v.format.pixel);
        ops.payload_type = v.payloadType;
        ops.framebuff_cnt = kFramedBuffers;
        ops.start_vrx = v.startVrx;
        ops.get_next_frame = &TxSession::onFramedNext;
        ops.notify_frame_done = &TxSession::onFramedDone;
        pixelPattern = std::make_unique<PixelPatternGenerator>(v.format.pixel, v.format.width,
                                                               v.format.height, v.format.interlaced);
        framed = st20_tx_create(mtl, &ops);
        if (framed == nullptr) {
            error =
                "st20_tx_create fehlgeschlagen (Format, Packmodus, Adresse, Sendeport; Details im MTL-Log).";
            return false;
        }
        const size_t bufferBytes = st20_tx_get_framebuffer_size(framed);
        if (bufferBytes != pixelPattern->frameBytes()) {
            error = "MTL erwartet " + std::to_string(bufferBytes) + " Byte je Bild, das Testbild hat " +
                    std::to_string(pixelPattern->frameBytes()) + " Byte (Pixelformat " +
                    v.format.pixel.name() + ").";
            return false;
        }
        thread = std::thread([this] { framedLoop(); });
        return true;
    }

    // --- ST 2110-22 (JPEG XS) ---
    static int onJxsNext(void* priv, uint16_t* next, struct st22_tx_frame_meta* meta) {
        auto* self = static_cast<TxSession*>(priv);
        const uint16_t i = self->framedNext.load();
        if (self->slots[i].state.load() != 1) {
            return -EBUSY;
        }
        self->slots[i].state = 2;
        *next = i;
        meta->codestream_size = self->jxsBytes[i];
        meta->second_field = self->slots[i].secondField;
        self->framedNext = static_cast<uint16_t>((i + 1) % kFramedBuffers);
        return 0;
    }

    static int onJxsDone(void* priv, uint16_t idx, struct st22_tx_frame_meta*) {
        auto* self = static_cast<TxSession*>(priv);
        self->slots[idx].state = 0;
        self->framedCv.notify_all();
        return 0;
    }

    bool openJxs(mtl_handle mtl, const std::string& txPort, std::string& error) {
#ifndef ST2110_WITH_SVT_JPEGXS
        (void)mtl;
        (void)txPort;
        error =
            "Dieses Programm wurde ohne SVT-JPEG-XS gebaut (scripts/install-svt-jpegxs.sh, dann neu bauen).";
        return false;
#else
        const auto& j = *flow.jxs;
        const auto& f = j.format;
        JxsEncoderConfig cfg;
        cfg.width = f.width;
        cfg.height = f.interlaced ? f.height / 2 : f.height;
        cfg.depth = f.pixel.depth;
        cfg.bppNumerator = j.bppNumerator;
        cfg.bppDenominator = j.bppDenominator;
        frameRateFraction(f.rate, cfg.fpsNumerator, cfg.fpsDenominator);
        jxsEncoder = JxsEncoder::create(cfg, error);
        if (!jxsEncoder) {
            return false;
        }
        planar = std::make_unique<PlanarPatternGenerator>(f.width, f.height, f.interlaced, f.pixel.depth);

        struct st22_tx_ops ops {};
        ops.name = flow.label.c_str();
        ops.priv = this;
        ops.num_port = 1;
        std::snprintf(ops.port[0], MTL_PORT_MAX_LEN, "%s", txPort.c_str());
        if (!toIpv4(flow.primary().ip, ops.dip_addr[0])) {
            error = "Ungültige Zieladresse: " + flow.primary().ip;
            return false;
        }
        ops.udp_port[0] = flow.primary().udpPort;
        ops.pacing = ST21_PACING_NARROW;
        ops.type = ST22_TYPE_FRAME_LEVEL;
        ops.pack_type = ST22_PACK_CODESTREAM;
        ops.width = f.width;
        ops.height = f.height;
        ops.fps = toMtlFps(f.rate);
        ops.interlaced = f.interlaced;
        ops.fmt = ST20_FMT_YUV_422_10BIT; // Platzhalter: bei Codestream-Paketierung ohne Bedeutung
        ops.payload_type = j.payloadType;
        ops.flags = ST22_TX_FLAG_DISABLE_BOXES;
        ops.framebuff_cnt = kFramedBuffers;
        ops.framebuff_max_size = jxsEncoder->maxCodestreamBytes();
        ops.get_next_frame = &TxSession::onJxsNext;
        ops.notify_frame_done = &TxSession::onJxsDone;
        jxsTx = st22_tx_create(mtl, &ops);
        if (jxsTx == nullptr) {
            error = "st22_tx_create fehlgeschlagen (Auflösung, Adresse, Sendeport, keine freie Sende-Queue; "
                    "Details im MTL-Log).";
            return false;
        }
        thread = std::thread([this] { jxsLoop(); });
        return true;
#endif
    }

    void jxsLoop() {
#ifdef ST2110_WITH_SVT_JPEGXS
        const auto& format = flow.jxs->format;
        const double rate = 1e9 / framePeriodNs(format.rate);
        std::vector<uint16_t> y(planar->lumaSamples());
        std::vector<uint16_t> cb(planar->chromaSamples());
        std::vector<uint16_t> cr(planar->chromaSamples());
        uint64_t index = 0;
        uint16_t producer = 0;
        std::string error;
        while (!stopping) {
            {
                std::unique_lock lock(framedMutex);
                framedCv.wait_for(lock, std::chrono::milliseconds(20),
                                  [&] { return stopping.load() || slots[producer].state.load() == 0; });
            }
            if (stopping) {
                break;
            }
            if (slots[producer].state.load() != 0) {
                continue;
            }
            const bool secondField = format.interlaced && (index % 2 == 1);
            planar->render(y.data(), cb.data(), cr.data(), static_cast<double>(index) / rate, secondField);
            auto* out = static_cast<uint8_t*>(st22_tx_get_fb_addr(jxsTx, producer));
            size_t size = 0;
            if (out == nullptr || !jxsEncoder->encode(y.data(), cb.data(), cr.data(), out,
                                                      jxsEncoder->maxCodestreamBytes(), size, error)) {
                std::fprintf(stderr, "JPEG-XS-Testsender %s: %s\n", flow.label.c_str(), error.c_str());
                break;
            }
            jxsBytes[producer] = size;
            slots[producer].secondField = secondField;
            slots[producer].state = 1;
            producer = static_cast<uint16_t>((producer + 1) % kFramedBuffers);
            ++index;
        }
#endif
    }

    void framedLoop() {
        const auto& format = flow.video->format;
        const double rate = 1e9 / framePeriodNs(format.rate);
        uint64_t index = 0;
        uint16_t producer = 0;
        while (!stopping) {
            {
                std::unique_lock lock(framedMutex);
                framedCv.wait_for(lock, std::chrono::milliseconds(20),
                                  [&] { return stopping.load() || slots[producer].state.load() == 0; });
            }
            if (stopping) {
                break;
            }
            if (slots[producer].state.load() != 0) {
                continue;
            }
            const bool secondField = format.interlaced && (index % 2 == 1);
            auto* buffer = static_cast<uint8_t*>(st20_tx_get_framebuffer(framed, producer));
            pixelPattern->render(buffer, static_cast<double>(index) / rate, secondField);
            slots[producer].secondField = secondField;
            slots[producer].state = 1;
            producer = static_cast<uint16_t>((producer + 1) % kFramedBuffers);
            ++index;
        }
    }

    void videoLoop() {
        const auto& format = flow.video->format;
        // Bilder bzw. Halbbilder je Sekunde (bei Zeilensprung nennt format.rate wie bei MTL die Halbbilder):
        // der Inhalt läuft gleichmäßig, unabhängig von der Uhrzeit.
        const double rate = 1e9 / framePeriodNs(format.rate);
        uint64_t index = 0;
        while (!stopping) {
            struct st_frame* frame = st20p_tx_get_frame(video);
            if (frame == nullptr) {
                continue; // Zeitüberschreitung (1 s), z. B. solange der Link fehlt
            }
            const bool secondField = format.interlaced && (index % 2 == 1);
            frame->second_field = secondField;
            pattern->render(static_cast<uint8_t*>(frame->addr[0]), frame->linesize[0],
                            static_cast<double>(index) / rate, secondField);
            st20p_tx_put_frame(video, frame);
            ++index;
        }
    }

    void audioLoop() {
        const auto& format = flow.audio->format;
        const size_t bytesPerFrame = static_cast<size_t>(format.channels) * (format.bitDepth / 8u);
        uint64_t sampleIndex = 0;
        while (!stopping) {
            struct st30_frame* frame = st30p_tx_get_frame(audio);
            if (frame == nullptr) {
                continue;
            }
            const size_t frames = frame->buffer_size / bytesPerFrame;
            renderTestTonePcm(static_cast<uint8_t*>(frame->addr), sampleIndex, frames, format.channels,
                              format.sampleRate, format.bitDepth);
            frame->data_size = frames * bytesPerFrame;
            st30p_tx_put_frame(audio, frame);
            sampleIndex += frames;
        }
    }
};

struct FlowSession;

// Wandelt Vorschaubilder außerhalb des Datenpfads: der Rückruf von MTL reicht den Rahmen nur weiter,
// der Thread rechnet ihn um und gibt ihn danach an MTL zurück.
class PreviewWorker {
  public:
    struct Job {
        FlowSession* session;
        void* frame;
        size_t bytes;
        uint32_t width;
        uint32_t height;
        bool jxs = false; // Codestream von st22_rx (sonst RFC-4175-Bild von st20_rx)
    };
    PreviewWorker() : thread_([this] { run(); }) {}
    ~PreviewWorker() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        cv_.notify_all();
        thread_.join();
    }
    void push(const Job& job) {
        {
            std::lock_guard lock(mutex_);
            jobs_.push_back(job);
        }
        cv_.notify_one();
    }

  private:
    void run();
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Job> jobs_;
    bool stop_ = false;
    std::thread thread_;
};

// Rahmenpuffer je Videositzung und davon höchstens im Prüfpool gehaltene (ADR 0013, Schritt 6).
constexpr uint16_t kVideoFrameBuffers = 6;
constexpr unsigned kCheckHeldFrames = 3;

// Eine MTL-Sitzung je Flow; priv der Rückrufe zeigt auf diese Struktur.
struct FlowSession {
    std::shared_ptr<FlowMonitor> monitor;
    st20_rx_handle video = nullptr;
    st40_rx_handle anc = nullptr;
    // ST 2110-22 (JPEG XS): st22_rx auf Frame-Ebene im Codestream-Modus; die Pakete mit Ankunftszeit kommen
    // über den Rückruf notify_rtp_packet (MTL-Patch 0004), die Bilder gibt der Rückruf sofort zurück.
    st22_rx_handle jxs = nullptr;
    // ST 2022-6: RTP-Passthrough über eine st20-Sitzung auf RTP-Ebene; ein Thread holt die Pakete ab.
    st20_rx_handle hbrmt = nullptr;
    std::atomic<bool> hbrmtStop{false};
    std::thread hbrmtThread;
    st30_rx_handle audio = nullptr;
    bool passKnown = false;
    PreviewWorker* previewWorker = nullptr;
    std::atomic<bool> previewBusy{false}; // ein Rahmen liegt beim PreviewWorker
    // Messbilder und Dauerprüfung (ADR 0013): Pool des Hubs; das Gate begrenzt die Rahmen, die eine Aufgabe
    // noch nicht zurückgegeben hat, und lässt free() warten, bis keine Aufgabe mehr einen Rahmen hält.
    LevelCheckPool* checkPool = nullptr;
    std::shared_ptr<FrameCheckGate> checkGate;
#ifdef ST2110_WITH_SVT_JPEGXS
    // Nur vom PreviewWorker benutzt: Decoder und Kopie des Codestreams (MTL bekommt den Puffer sofort
    // zurück).
    std::unique_ptr<JxsDecoder> jxsDecoder;
    std::vector<uint8_t> jxsCopy;
#endif

    // --- Rückrufe aus dem Datenpfad von MTL (kurz halten) ---

    static int onVideoFrame(void* priv, void* frame, struct st20_rx_frame_meta* meta) {
        auto* self = static_cast<FlowSession*>(priv);
        VideoFrameReport report;
        switch (meta->status) {
        case ST_FRAME_STATUS_COMPLETE:
            report.status = FrameStatus::Complete;
            break;
        case ST_FRAME_STATUS_RECONSTRUCTED:
            report.status = FrameStatus::Reconstructed;
            break;
        case ST_FRAME_STATUS_CORRUPTED:
            report.status = FrameStatus::Corrupted;
            break;
        default:
            report.status = FrameStatus::Dropped;
            break;
        }
        report.rtpTimestamp = meta->rtp_timestamp;
        report.packetsTotal = meta->pkts_total;
        for (size_t i = 0; i < kPathCount; ++i) {
            report.packetsPerPath[i] = meta->pkts_recv[i];
            if (meta->tp[i] != nullptr && meta->tp[i]->pkts_cnt > 0) {
                report.timing[i] = toFrameTiming(*meta->tp[i]);
            }
        }
        self->monitor->onVideoFrame(report);
        // Vorschau angefordert: Rahmen an den PreviewWorker, der ihn danach zurückgibt.
        auto& preview = self->monitor->videoPreview();
        // Die Vorschau rechnet nur YCbCr 4:2:2 mit 10 Bit um.
        if (self->previewWorker != nullptr && self->monitor->config().video->format.pixel.isDefault() &&
            preview.due(self->monitor->clockNow()) && meta->status != ST_FRAME_STATUS_CORRUPTED &&
            !self->previewBusy.exchange(true)) {
            self->previewWorker->push({self, frame, meta->frame_total_size, meta->width, meta->height});
            return 0;
        }
        // Messbild oder Dauerprüfung fällig: Die Aufgabe im Pool kopiert den Rahmen, gibt ihn sofort zurück
        // und wertet die Kopie aus. Hier wird nur entschieden (kurze Sperren, kein Warten). Beschädigte
        // Bilder werden nicht geprüft: fehlende Pakete erschienen sonst als Pegelfehler.
        if (self->checkPool != nullptr && meta->status != ST_FRAME_STATUS_CORRUPTED) {
            FrameCheckSource source;
            const size_t bytes = meta->frame_total_size;
            const uint32_t width = meta->width;
            const uint32_t height = meta->height;
            source.copy = [frame, bytes, width, height](std::vector<uint8_t>& buffer, ScopeFrame& copy) {
                return copyRfc4175Frame(frame, bytes, width, height, buffer, copy);
            };
            st20_rx_handle handle = self->video;
            source.release = [handle, frame] { st20_rx_put_framebuff(handle, frame); };
            if (submitFrameCheck(*self->checkPool, self->checkGate, self->monitor, self->monitor->clockNow(),
                                 self->monitor->config().video->format.color,
                                 std::move(source)) == FrameCheckResult::Submitted) {
                return 0;
            }
        }
        // Bildinhalt wird nicht gebraucht: sofort zurückgeben.
        st20_rx_put_framebuff(self->video, frame);
        return 0;
    }

    static int onAudioFrame(void* priv, void* frame, struct st30_rx_frame_meta* meta) {
        auto* self = static_cast<FlowSession*>(priv);
        auto& preview = self->monitor->audioPreview();
        if (preview.wanted(self->monitor->clockNow())) {
            preview.pushPcm(static_cast<const uint8_t*>(frame), meta->frame_recv_size,
                            self->monitor->config().audio->format.bitDepth);
        }
        st30_rx_put_framebuff(self->audio, frame);
        return 0;
    }

    static int onAudioTiming(void* priv, enum mtl_session_port port, struct st30_rx_tp_meta* tp) {
        auto* self = static_cast<FlowSession*>(priv);
        self->monitor->onAudioPeriod(port == MTL_SESSION_PORT_R ? Path::Redundant : Path::Primary,
                                     toAudioTiming(*tp));
        return 0;
    }

    // ST 2110-40: ein Bild mit den von MTL entpackten ANC-Paketen (Parität und Prüfsumme hat MTL geprüft).
    static int onAncFrame(void* priv, void* frame, struct st40_rx_frame_meta* meta) {
        auto* self = static_cast<FlowSession*>(priv);
        AncFrameReport report;
        report.rtpTimestamp = meta->rtp_timestamp;
        report.firstPacketNs = meta->timestamp_first_pkt;
        report.packets = meta->pkts_total;
        report.seqLost = meta->seq_lost;
        report.seqDiscont = meta->seq_discont;
        report.marker = meta->rtp_marker;
        report.interlaced = meta->interlaced;
        report.secondField = meta->second_field;
        report.corrupted = meta->status == ST_FRAME_STATUS_CORRUPTED;
        for (uint32_t i = 0; i < meta->meta_num && meta->meta != nullptr; ++i) {
            const struct st40_meta& m = meta->meta[i];
            AncPacket p;
            p.line = m.line_number;
            p.horiOffset = m.hori_offset;
            p.did = static_cast<uint8_t>(m.did & 0xFF);
            p.sdid = static_cast<uint8_t>(m.sdid & 0xFF);
            p.udwSize = m.udw_size;
            p.luma = m.c != 0;
            p.streamNum = static_cast<uint8_t>(m.stream_num);
            report.anc.push_back(p);
        }
        self->monitor->onAncFrame(report);
        st40_rx_put_framebuff(self->anc, frame);
        return 0;
    }

    // ST 2110-22: vollständige Bilder interessieren nicht (die Messung läuft über die Pakete), Puffer
    // zurückgeben.
    static int onJxsFrame(void* priv, void* frame, struct st22_rx_frame_meta* meta) {
        auto* self = static_cast<FlowSession*>(priv);
#ifdef ST2110_WITH_SVT_JPEGXS
        // Vorschau angefordert: den Codestream an den PreviewWorker geben (dekodiert dort).
        if (self->previewWorker != nullptr && meta->status == ST_FRAME_STATUS_COMPLETE &&
            meta->frame_total_size > 0 && self->monitor->videoPreview().due(self->monitor->clockNow()) &&
            !self->previewBusy.exchange(true)) {
            self->previewWorker->push({self, frame, meta->frame_total_size, 0, 0, true});
            return 0;
        }
#else
        (void)meta;
#endif
        st22_rx_put_framebuff(self->jxs, frame);
        return 0;
    }

#ifdef ST22_RX_PACKET_HOOK
    static void onJxsPacket(void* priv, enum mtl_session_port, const void* rtp, uint16_t len, uint64_t ns,
                            bool hw) {
        auto* self = static_cast<FlowSession*>(priv);
        self->monitor->onJxsPacket(static_cast<const uint8_t*>(rtp), len, ns, hw);
    }
#endif

    // ST 2022-6: Der Rückruf läuft im Datenpfad von MTL; die Pakete holt hbrmtLoop() ab.
    static int onHbrmtReady(void*) { return 0; }

    void hbrmtLoop() {
        while (!hbrmtStop) {
            int handled = 0;
            while (handled < 512) {
                void* usrptr = nullptr;
                uint16_t len = 0;
                void* mbuf = st20_rx_get_mbuf(hbrmt, &usrptr, &len);
                if (mbuf == nullptr) {
                    break;
                }
                monitor->onHbrmtPacket(static_cast<const uint8_t*>(usrptr), len);
                st20_rx_put_mbuf(hbrmt, mbuf);
                ++handled;
            }
            if (handled == 0) {
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
        }
    }

#ifdef ST20_RX_TP_PACKET_HOOK
    static void onVideoPacket(void* priv, enum mtl_session_port port, uint32_t rtp, uint64_t ns, int idx,
                              bool hw) {
        auto* self = static_cast<FlowSession*>(priv);
        self->monitor->onVideoPacket(port == MTL_SESSION_PORT_R ? Path::Redundant : Path::Primary, rtp, ns,
                                     idx, hw);
    }
#endif
#ifdef ST30_RX_TP_PACKET_HOOK
    static void onAudioPacket(void* priv, enum mtl_session_port port, uint32_t rtp, uint64_t ns, bool hw) {
        auto* self = static_cast<FlowSession*>(priv);
        self->monitor->onAudioPacket(port == MTL_SESSION_PORT_R ? Path::Redundant : Path::Primary, rtp, ns,
                                     hw);
    }
#endif

    void free() {
        // Liegt noch ein Rahmen beim PreviewWorker oder im Prüfpool, erst dessen Rückgabe abwarten.
        while (previewBusy.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (checkGate) {
            checkGate->close();
            checkGate->drain();
        }
        if (hbrmt != nullptr) {
            hbrmtStop = true;
            if (hbrmtThread.joinable()) {
                hbrmtThread.join();
            }
            st20_rx_free(hbrmt);
            hbrmt = nullptr;
        }
        if (video != nullptr) {
            st20_rx_free(video);
            video = nullptr;
        }
        if (anc != nullptr) {
            st40_rx_free(anc);
            anc = nullptr;
        }
        if (jxs != nullptr) {
            st22_rx_free(jxs);
            jxs = nullptr;
        }
        if (audio != nullptr) {
            st30_rx_free(audio);
            audio = nullptr;
        }
    }
};

void PreviewWorker::run() {
    while (true) {
        Job job{};
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [&] { return stop_ || !jobs_.empty(); });
            if (jobs_.empty()) {
                return;
            }
            job = jobs_.front();
            jobs_.pop_front();
        }
        FlowSession& s = *job.session;
        if (job.jxs) {
#ifdef ST2110_WITH_SVT_JPEGXS
            const PreviewSettings settings = s.monitor->videoPreview().settings();
            s.jxsCopy.assign(static_cast<const uint8_t*>(job.frame),
                             static_cast<const uint8_t*>(job.frame) + job.bytes);
            st22_rx_put_framebuff(s.jxs, job.frame);
            if (!s.jxsDecoder) {
                s.jxsDecoder = std::make_unique<JxsDecoder>();
            }
            JxsPicture picture;
            std::string error;
            PreviewImage image;
            const bool interlaced = s.monitor->config().jxs->format.interlaced;
            if (s.jxsDecoder->decode(s.jxsCopy.data(), s.jxsCopy.size(), settings.maxWidth, picture, error) &&
                convertPlanarToRgb(picture.plane[0].data(), picture.plane[1].data(), picture.plane[2].data(),
                                   picture.width, picture.height,
                                   picture.format == JxsPicture::Format::Yuv422,
                                   picture.format == JxsPicture::Format::Rgb, picture.depth, interlaced,
                                   settings.maxWidth, image) &&
                encodeJpeg(image, settings.quality)) {
                image.rgb = {};
                s.monitor->videoPreview().put(std::move(image), s.monitor->clockNow());
            }
            s.previewBusy = false;
#endif
            continue;
        }
        const auto& format = s.monitor->config().video->format;
        const size_t lineBytes = static_cast<size_t>(job.width) / 2 * 5;
        const auto lines =
            static_cast<uint32_t>(std::min<size_t>(lineBytes > 0 ? job.bytes / lineBytes : 0, job.height));
        const PreviewSettings settings = s.monitor->videoPreview().settings();
        PreviewImage image;
        const bool converted =
            convertRfc4175ToRgb(static_cast<const uint8_t*>(job.frame), job.bytes, job.width, lines,
                                format.interlaced, settings.maxWidth, image);
        // Rahmen sofort zurückgeben; die JPEG-Kodierung braucht ihn nicht mehr.
        st20_rx_put_framebuff(s.video, job.frame);
        s.previewBusy = false;
        if (converted && encodeJpeg(image, settings.quality)) {
            image.rgb = {};
            s.monitor->videoPreview().put(std::move(image), s.monitor->clockNow());
        }
    }
}

struct MtlSource::Impl {
    Options options;
    MonitorHub& hub;
    std::string lcores;
    mtl_handle mtl = nullptr;
    std::mutex mutex; // schützt sessions
    std::vector<std::unique_ptr<FlowSession>> sessions;
    std::atomic<bool> stopping{false};
    std::thread statsThread;
    std::unique_ptr<PreviewWorker> previewWorker = std::make_unique<PreviewWorker>();

    // Öffnet die Sendesitzungen des Testsenders (TestSender ruft open() aus einem Hintergrundthread: MTL
    // wartet beim Anlegen bis zu 3 min, bis PTP eingerastet ist).
    class TxOpener : public TxBackend {
      public:
        explicit TxOpener(Impl& impl) : impl_(impl) {}
        std::unique_ptr<Session> open(const FlowConfig& flow, std::string& error) override {
            if (impl_.stopping) {
                error = "Programm wird beendet.";
                return nullptr;
            }
            if (flow.ndi) { // NDI braucht weder MTL noch PTP
                if (!impl_.ndi) {
                    error =
                        "NDI ist nicht verfügbar (Programm ohne NDI SDK, --no-ndi oder SDK nicht lauffähig).";
                    impl_.hub.addEvent("error", "Testsender " + flow.label + ": " + error);
                    return nullptr;
                }
                auto session = impl_.ndi->openSender(flow, error);
                if (!session) {
                    impl_.hub.addEvent("error", "Testsender " + flow.label + ": " + error);
                    return nullptr;
                }
                impl_.hub.addEvent("info", "Testsender " + flow.label + " sendet als NDI-Quelle „" +
                                               flow.ndi->source + "“ (" + flow.formatName() + ")");
                return session;
            }
            if (impl_.options.ptp) {
                impl_.hub.addEvent("info",
                                   "Testsender " + flow.label +
                                       " startet (MTL wartet, bis PTP eingerastet ist, höchstens 3 min).");
            }
            auto tx = std::make_unique<TxSession>();
            tx->flow = flow;
            if (!tx->open(impl_.mtl, impl_.options.txPort->port, error)) {
                impl_.hub.addEvent("error", "Testsender " + flow.label + ": " + error);
                return nullptr;
            }
            impl_.hub.addEvent("info", "Testsender " + flow.label + " sendet " + flow.formatName() + " an " +
                                           flow.primary().ip + ":" + std::to_string(flow.primary().udpPort));
            return tx;
        }

      private:
        Impl& impl_;
    };
    std::unique_ptr<TxOpener> txOpener;
    std::unique_ptr<TestSender> testSender;
    // NDI (SDK): nach den Sendern deklariert, damit es nach ihnen zerstört wird (Sender brauchen das SDK)
    std::unique_ptr<NdiSystem> ndi;

    Impl(const Options& o, MonitorHub& h) : options(o), hub(h) {}

    ~Impl() {
        stopping = true;
        if (statsThread.joinable()) {
            statsThread.join();
        }
        testSender.reset();    // Sendethreads beenden, Sitzungen freigeben (wartet auf laufende Starts)
        previewWorker.reset(); // offene Rahmen werden noch zurückgegeben
        for (auto& s : sessions) {
            s->free();
        }
        sessions.clear();
        if (mtl != nullptr) {
            mtl_uninit(mtl);
        }
    }

    static void onPtpSync(void* priv, struct mtl_ptp_sync_notify_meta* meta) {
        auto* self = static_cast<Impl*>(priv);
        self->hub.onPtpSync(meta->delta, meta->master_utc_offset);
    }

    // --- Statistik (eigener Thread) ---

    void statsLoop() {
        while (!stopping) {
            for (int i = 0; i < 10 && !stopping; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            std::lock_guard lock(mutex);
            for (auto& s : sessions) {
                if (s->video != nullptr) {
                    struct st20_rx_user_stats stats {};
                    if (st20_rx_get_session_stats(s->video, &stats) >= 0) {
                        s->monitor->setCounters(toCounters(stats.common, stats.stat_frames_incomplete));
                    }
                    if (!s->passKnown) {
                        struct st20_rx_tp_pass pass {};
                        if (st20_rx_timing_parser_critical(s->video, &pass) >= 0) {
                            s->monitor->setVideoPassCriteria(toPassCriteria(pass));
                            s->passKnown = true;
                        }
                    }
                }
                if (s->anc != nullptr) {
                    struct st40_rx_user_stats stats {};
                    if (st40_rx_get_session_stats(s->anc, &stats) >= 0) {
                        s->monitor->setCounters(toCounters(stats.common, 0));
                    }
                }
                if (s->audio != nullptr) {
                    struct st30_rx_user_stats stats {};
                    if (st30_rx_get_session_stats(s->audio, &stats) >= 0) {
                        s->monitor->setCounters(toCounters(stats.common, stats.stat_frames_incomplete));
                    }
                }
            }
        }
    }

    // Port-Namen und Adressen einer Sitzung; liefert false bei ungültigen Adressen.
    template <typename Ops>
    bool fillPorts(Ops& ops, const FlowAddress& primary, const std::optional<FlowAddress>& redundant,
                   std::string& error) {
        if (redundant && !options.redundantPort) {
            error = "Redundanter Flow ohne Port R (--red-port).";
            return false;
        }
        const FlowAddress* flows[2] = {&primary, redundant ? &*redundant : nullptr};
        ops.num_port = redundant ? 2 : 1;
        for (int i = 0; i < ops.num_port; ++i) {
            const std::string& port = i == 0 ? options.primaryPort.port : options.redundantPort->port;
            std::snprintf(ops.port[i], MTL_PORT_MAX_LEN, "%s", port.c_str());
            if (!toIpv4(flows[i]->ip, ops.ip_addr[i])) {
                error = "Ungültige Adresse: " + flows[i]->ip;
                return false;
            }
            if (!flows[i]->sourceIp.empty() && !toIpv4(flows[i]->sourceIp, ops.mcast_sip_addr[i])) {
                error = "Ungültige Quelladresse: " + flows[i]->sourceIp;
                return false;
            }
            ops.udp_port[i] = flows[i]->udpPort;
        }
        return true;
    }

    // Startet die MTL-Sitzung für einen Flow des Hubs.
    bool openSession(FlowSession& session, std::string& error) {
        const FlowConfig& c = session.monitor->config();
        if (c.video) {
            const auto& v = *c.video;
            struct st20_rx_ops ops {};
            ops.name = c.id.c_str();
            ops.priv = &session;
            if (!fillPorts(ops, v.primary, v.redundant, error)) {
                return false;
            }
            ops.type = ST20_TYPE_FRAME_LEVEL;
            ops.width = v.format.width;
            ops.height = v.format.height;
            ops.fps = toMtlFps(v.format.rate);
            ops.interlaced = v.format.interlaced;
            ops.fmt = toMtlFmt(v.format.pixel);
            ops.packing = toMtlPacking(v.packing);
            ops.payload_type = v.payloadType;
            // Puffer: einer im Empfang, einer kann beim PreviewWorker liegen, bis zu kCheckHeldFrames im
            // Prüfpool (nur für die Dauer der Kopie, UHD rund 3 ms), der Rest als Reserve.
            ops.framebuff_cnt = kVideoFrameBuffers;
            ops.notify_frame_ready = &FlowSession::onVideoFrame;
            ops.flags = ST20_RX_FLAG_TIMING_PARSER_META | ST20_RX_FLAG_RECEIVE_INCOMPLETE_FRAME;
#ifdef ST20_RX_TP_PACKET_HOOK
            ops.notify_tp_packet = &FlowSession::onVideoPacket;
#endif
            session.video = st20_rx_create(mtl, &ops);
            if (session.video == nullptr) {
                error =
                    "st20_rx_create fehlgeschlagen (Format, Adresse oder Queues prüfen; Details im MTL-Log).";
                return false;
            }
            // Messbilder und Dauerprüfung lesen bisher nur RFC 4175 YCbCr 4:2:2 10 Bit (weitere: Schritt 7).
            session.monitor->scope().setSupported(v.format.pixel.isDefault());
            return true;
        }
        if (c.anc) {
            const auto& d = *c.anc;
            struct st40_rx_ops ops {};
            ops.name = c.id.c_str();
            ops.priv = &session;
            if (!fillPorts(ops, d.primary, d.redundant, error)) {
                return false;
            }
            ops.type = ST40_TYPE_FRAME_LEVEL;
            ops.payload_type = d.payloadType;
            ops.interlaced = d.format.interlaced;
            ops.framebuff_cnt = 4;
            ops.framebuff_size = 64 * 1024; // Nutzdatenwörter eines Bildes
            ops.notify_frame_ready = &FlowSession::onAncFrame;
            session.anc = st40_rx_create(mtl, &ops);
            if (session.anc == nullptr) {
                error = "st40_rx_create fehlgeschlagen (Adresse oder Queues prüfen; Details im MTL-Log).";
                return false;
            }
            return true;
        }
        if (c.jxs) {
#ifdef ST22_RX_PACKET_HOOK
            const auto& j = *c.jxs;
            struct st22_rx_ops ops {};
            ops.name = c.id.c_str();
            ops.priv = &session;
            if (!fillPorts(ops, j.primary, j.redundant, error)) {
                return false;
            }
            ops.type = ST22_TYPE_FRAME_LEVEL;
            ops.pack_type = ST22_PACK_CODESTREAM;
            ops.pacing = ST21_PACING_NARROW;
            ops.width = j.format.width;
            ops.height = j.format.height;
            ops.fps = toMtlFps(j.format.rate);
            ops.interlaced = j.format.interlaced;
            ops.fmt = ST20_FMT_YUV_422_10BIT; // Platzhalter, MTL wertet den Codestream nicht aus
            ops.payload_type = j.payloadType;
            ops.framebuff_cnt = 3;
            // höchstens 12 Bit je Pixel (Sublevel 12bpp) plus Reserve
            ops.framebuff_max_size = static_cast<size_t>(j.format.width) * j.format.height * 3 / 2 + 65536;
            ops.flags = ST22_RX_FLAG_DISABLE_BOXES | ST22_RX_FLAG_RECEIVE_INCOMPLETE_FRAME;
            ops.notify_frame_ready = &FlowSession::onJxsFrame;
            ops.notify_rtp_packet = &FlowSession::onJxsPacket;
#ifdef ST2110_WITH_SVT_JPEGXS
            session.monitor->setPreviewSupported(true);
#endif
            session.jxs = st22_rx_create(mtl, &ops);
            if (session.jxs == nullptr) {
                error = "st22_rx_create fehlgeschlagen (Auflösung, Adresse oder Queues prüfen; Details im "
                        "MTL-Log).";
                return false;
            }
            return true;
#else
            error = "MTL ohne ST22-Paket-Rückruf gebaut: JPEG XS lässt sich nicht messen (patches/mtl, Patch "
                    "0004).";
            return false;
#endif
        }
        if (c.hbrmt) {
            // ST 2022-6 kennt MTL nicht; RTP-Passthrough: MTL prüft Payload-Typ, reiht die RTP-Pakete in
            // einen Ring, die Auswertung macht HbrmtAnalyzer. Die Bild- und Formatangaben der st20-Sitzung
            // sind Platzhalter, die MTL beim Anlegen verlangt. Noch nicht auf Hardware geprüft.
            const auto& h = *c.hbrmt;
            struct st20_rx_ops ops {};
            ops.name = c.id.c_str();
            ops.priv = &session;
            if (!fillPorts(ops, h.primary, h.redundant, error)) {
                return false;
            }
            ops.type = ST20_TYPE_RTP_LEVEL;
            ops.width = 1920;
            ops.height = 1080;
            ops.fps = ST_FPS_P50;
            ops.interlaced = false;
            ops.fmt = ST20_FMT_YUV_422_10BIT;
            ops.payload_type = h.payloadType;
            ops.rtp_ring_size = 16384;
            ops.notify_rtp_ready = &FlowSession::onHbrmtReady;
            session.hbrmt = st20_rx_create(mtl, &ops);
            if (session.hbrmt == nullptr) {
                error = "st20_rx_create (RTP-Passthrough für ST 2022-6) fehlgeschlagen (Adresse oder Queues "
                        "prüfen; Details im MTL-Log).";
                return false;
            }
            session.hbrmtStop = false;
            session.hbrmtThread = std::thread([&session] { session.hbrmtLoop(); });
            return true;
        }
        const auto& a = *c.audio;
        struct st30_rx_ops ops {};
        ops.name = c.id.c_str();
        ops.priv = &session;
        if (!fillPorts(ops, a.primary, a.redundant, error)) {
            return false;
        }
        ops.type = ST30_TYPE_FRAME_LEVEL;
        ops.fmt = a.format.bitDepth == 16 ? ST30_FMT_PCM16 : ST30_FMT_PCM24;
        ops.channel = a.format.channels;
        ops.sampling = a.format.sampleRate == 96000 ? ST30_SAMPLING_96K : ST30_SAMPLING_48K;
        ops.ptime = toMtlPtime(a.format.ptime);
        ops.payload_type = a.payloadType;
        double fps = 0;
        const int size = st30_calculate_framebuff_size(ops.fmt, ops.ptime, ops.sampling, ops.channel,
                                                       10ULL * 1000 * 1000, &fps);
        if (size <= 0) {
            error = "Tonformat wird von MTL nicht unterstützt (st30_calculate_framebuff_size).";
            return false;
        }
        ops.framebuff_size = static_cast<uint32_t>(size);
        ops.framebuff_cnt = 4;
        ops.notify_frame_ready = &FlowSession::onAudioFrame;
        ops.notify_timing_parser_result = &FlowSession::onAudioTiming;
        ops.flags = ST30_RX_FLAG_TIMING_PARSER_META;
#ifdef ST30_RX_TP_PACKET_HOOK
        ops.notify_tp_packet = &FlowSession::onAudioPacket;
#endif
        session.audio = st30_rx_create(mtl, &ops);
        if (session.audio == nullptr) {
            error = "st30_rx_create fehlgeschlagen (Format, Adresse oder Queues prüfen; Details im MTL-Log).";
            return false;
        }
        return true;
    }
};

bool MtlSource::hasPacketHook() {
#if defined(ST20_RX_TP_PACKET_HOOK) && defined(ST30_RX_TP_PACKET_HOOK)
    return true;
#else
    return false;
#endif
}

std::unique_ptr<MtlSource> MtlSource::create(const Options& options, MonitorHub& hub, std::string& error) {
    auto impl = std::make_unique<Impl>(options, hub);

    struct mtl_init_params params {};
    // Ports: P, dann R (ST 2022-7), dann der Sendeport des Testsenders.
    std::vector<const PortOptions*> ports{&options.primaryPort};
    if (options.redundantPort) {
        ports.push_back(&*options.redundantPort);
    }
    const int txIndex = options.txPort ? static_cast<int>(ports.size()) : -1;
    if (options.txPort) {
        ports.push_back(&*options.txPort);
    }
    params.num_ports = static_cast<uint8_t>(ports.size());
    for (int i = 0; i < params.num_ports; ++i) {
        std::snprintf(params.port[i], MTL_PORT_MAX_LEN, "%s", ports[i]->port.c_str());
        params.pmd[i] = mtl_pmd_by_port_name(params.port[i]);
        if (!isKernelPort(ports[i]->port) && !toIpv4(ports[i]->localIp, params.sip_addr[i])) {
            error = "Ungültige eigene Adresse: " + ports[i]->localIp;
            return nullptr;
        }
        // Je Flow eine Empfangs-Queue; auch für Flows, die erst zur Laufzeit dazukommen.
        params.rx_queues_cnt[i] = static_cast<uint16_t>(options.maxFlows);
        params.tx_queues_cnt[i] = 0; // nur Empfang
    }
    if (txIndex >= 0) {
        // Reserviert wird für die Höchstzahl, weil Sender auch zur Laufzeit dazukommen: ein Videosender
        // braucht eine Queue, Ton mit Paketzeit unter 0,5 ms (125, 250, 333 µs) taktet MTL per
        // Ratenbegrenzung und belegt zwei (ST30_TX_RL_QUEUES_USED), Ton ab 1 ms teilt sich eine.
        // st_tx_sessions_queue_cnt() rechnet nur mit einer Queue für allen Ton (gemessen: "init rl fail -5"
        // bei der dritten Tonsitzung mit 125 µs). Mehr als kAutoTxQueueLimit startete die E830 nicht (siehe
        // Options.h), deshalb die Begrenzung.
        params.rx_queues_cnt[txIndex] = 0; // PTP und ARP laufen über die Systemqueue
        params.tx_queues_cnt[txIndex] =
            static_cast<uint16_t>(txQueueCount(options.maxTxFlows, options.txQueues));
    }
    params.flags |= MTL_FLAG_BIND_NUMA | MTL_FLAG_DEV_AUTO_START_STOP;
    if (options.hwTimestamp) {
        params.flags |= MTL_FLAG_ENABLE_HW_TIMESTAMP;
    }
    if (options.ptp) {
        params.flags |= MTL_FLAG_PTP_ENABLE;
        params.ptp_sync_notify = &Impl::onPtpSync;
    }
    switch (options.txPacing) {
    case TxPacing::Auto:
        params.pacing = ST21_TX_PACING_WAY_AUTO;
        break;
    case TxPacing::RateLimit:
        params.pacing = ST21_TX_PACING_WAY_RL;
        break;
    case TxPacing::Tsc:
        params.pacing = ST21_TX_PACING_WAY_TSC;
        break;
    case TxPacing::Tsn:
        params.pacing = ST21_TX_PACING_WAY_TSN;
        break;
    }
    params.priv = impl.get();
    params.log_level = toMtlLogLevel(options.logLevel);
    if (!options.lcores.empty()) {
        impl->lcores = options.lcores;
        params.lcores = impl->lcores.data();
    }

    impl->mtl = mtl_init(&params);
    if (impl->mtl == nullptr) {
        error = "mtl_init fehlgeschlagen (Port an DPDK gebunden? Hugepages? Rechte? Meldet das MTL-Log "
                "\"Failed to "
                "add lan txq\", dann zu viele Sende-Queues: --tx-queues bzw. --max-tx-flows verringern; "
                "bei \"not support tsn launch time\" geht --tx-pacing tsn auf dieser Karte nicht).";
        return nullptr;
    }
    if (!hasPacketHook()) {
        hub.addEvent("warn", "MTL ohne Paket-Rückruf gebaut: Histogramme und Paketprofile fehlen "
                             "(patches/mtl anwenden, siehe README).");
    }
    std::unique_ptr<MtlSource> source(new MtlSource(std::move(impl)));
    // NDI (SDK 6): vor den Flows aus der Kommandozeile, damit auch NDI-Flows sofort laufen
    if (options.ndi) {
        std::string ndiError;
        source->impl_->ndi = NdiSystem::create(hub, options.ndiExtraIps, ndiError);
        if (!source->impl_->ndi) {
            hub.addEvent("info", "NDI nicht verfügbar: " + ndiError);
        }
    } else {
        hub.setNdiSources({}, false, "NDI ausgeschaltet (--no-ndi)");
    }
    for (const auto& flow : options.flows) {
        std::string flowError;
        if (source->addFlow(flow, flowError).empty()) {
            error = (flow.label.empty() ? flow.primary().ip : flow.label) + ": " + flowError;
            return nullptr;
        }
    }
    Impl* raw = source->impl_.get();
    source->impl_->statsThread = std::thread([raw] { raw->statsLoop(); });
    if (options.txPort) {
        raw->txOpener = std::make_unique<Impl::TxOpener>(*raw);
        raw->testSender = std::make_unique<TestSender>(*raw->txOpener, options.maxTxFlows,
                                                       options.txPort->port, options.txPort->localIp);
        // Die Sender aus der Kommandozeile starten im Hintergrund, damit Empfang und Web-Oberfläche
        // sofort laufen.
        for (const auto& flow : options.txFlows) {
            std::string id;
            std::string txError;
            if (!raw->testSender->add(flow, true, id, txError)) {
                hub.addEvent("error", "Testsender " + flow.label + ": " + txError);
            }
        }
    }
    return source;
}

TestSender* MtlSource::testSender() {
    return impl_->testSender.get();
}

std::string MtlSource::addFlow(const FlowConfig& flow, std::string& error) {
    auto monitor = impl_->hub.addFlow(flow, error);
    if (!monitor) {
        return {};
    }
    if (flow.ndi) { // NDI: Empfänger des SDK, keine MTL-Sitzung
        if (!impl_->ndi) {
            error = "NDI ist nicht verfügbar (Programm ohne NDI SDK, --no-ndi oder SDK nicht lauffähig).";
            impl_->hub.removeFlow(monitor->id());
            return {};
        }
        if (!impl_->ndi->addReceiver(monitor, error)) {
            impl_->hub.removeFlow(monitor->id());
            return {};
        }
        return monitor->id();
    }
    auto session = std::make_unique<FlowSession>();
    session->monitor = monitor;
    session->previewWorker = impl_->previewWorker.get();
    session->checkPool = &impl_->hub.levelPool();
    session->checkGate = std::make_shared<FrameCheckGate>(kCheckHeldFrames);
    std::lock_guard lock(impl_->mutex);
    if (!impl_->openSession(*session, error)) {
        session->free();
        impl_->hub.removeFlow(monitor->id());
        return {};
    }
    impl_->sessions.push_back(std::move(session));
    return monitor->id();
}

bool MtlSource::removeFlow(const std::string& id, std::string& error) {
    if (auto monitor = impl_->hub.flow(id); monitor && monitor->config().ndi) {
        if (impl_->ndi) {
            impl_->ndi->removeReceiver(id);
        }
        impl_->hub.removeFlow(id);
        return true;
    }
    {
        std::lock_guard lock(impl_->mutex);
        auto& list = impl_->sessions;
        auto it =
            std::find_if(list.begin(), list.end(), [&](const auto& s) { return s->monitor->id() == id; });
        if (it == list.end()) {
            error = "Flow " + id + " nicht gefunden.";
            return false;
        }
        // Erst die Sitzung beenden (keine Rückrufe mehr), dann den Flow entfernen.
        (*it)->free();
        list.erase(it);
    }
    impl_->hub.removeFlow(id);
    return true;
}

MtlSource::MtlSource(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

MtlSource::~MtlSource() = default;

} // namespace st2110

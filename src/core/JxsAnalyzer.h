#pragma once

#include "core/Histogram.h"
#include "core/JpegXs.h"
#include "core/Sdp.h"
#include "core/TimeSeries.h"

#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace st2110 {

// Wertet einen JPEG-XS-Strom nach ST 2110-22 / RFC 9134 Paket für Paket aus (MTL liefert für ST 2110-22
// keinen Timing-Parser; die Pakete kommen über notify_rtp_packet mit Ankunftszeit, siehe MTL-Patch 0004):
//   • RTP- und Nutzdaten-Kopf (Version, Payload-Typ, T/K/L/I, F-, SEP- und P-Zähler), Folge der
//   Sequenznummern • Bildaufbau: Pakete und Bytes je Bild, Marker, Konstanz der Bildgröße (CBR/VBR),
//   Datenrate, Bits je Pixel • Kopf des Codestreams im ersten Paket (Profil, Level, Größe, Komponenten,
//   Bittiefe, Abtastung) • Zeit: RTP-Zeitstempelschritt gegen die Bildrate, erstes Paket gegen die Sollzeit
//   (PTP), Paketabstände,
//     Sendedauer je Bild im Verhältnis zur Bildperiode
// ST 2110-22 verweist für den Netzverkehr auf ST 2110-21 (Modelle TPN, TPNL, TPW); ein Urteil wie dort
// (narrow/wide) gibt der Messplatz hier nicht ab: das Urteil beruht auf beobachteten Fehlern, die Zeitwerte
// sind Richtwerte.
class JxsAnalyzer {
  public:
    enum class Level { Ok, Warn, Fail };
    struct Note {
        Level level = Level::Ok;
        std::string text;
    };

    // format: Bildrate und Zeilensprung des Flows (bei Zeilensprung die Halbbildrate wie bei Video)
    explicit JxsAnalyzer(const VideoFormat& format);

    std::optional<Note> addPacket(const uint8_t* rtp, size_t size, uint64_t arrivalNs, bool hwTimestamp,
                                  double nowSec);
    void reset();
    Level verdict(double nowSec) const;
    bool hasPackets() const { return packets_ > 0; }
    uint64_t packets() const { return packets_; }
    uint64_t frames() const { return frames_; }
    uint64_t swTimestampPackets() const { return swPackets_; }

    nlohmann::json toJson(double nowSec, double windowSec, size_t maxPoints) const;
    nlohmann::json system10Checks() const;

  private:
    void finishFrame(double nowSec);

    VideoFormat format_;
    double periodNs_;
    int stepMin_;
    int stepMax_;

    uint64_t packets_ = 0;
    uint64_t bytes_ = 0;
    uint64_t swPackets_ = 0;
    uint64_t frames_ = 0;
    uint64_t lost_ = 0;
    uint64_t reordered_ = 0;
    uint64_t badRtp_ = 0;
    uint64_t badHeader_ = 0;
    uint64_t counterErrors_ = 0;
    uint64_t fCounterErrors_ = 0;
    uint64_t noMarker_ = 0;
    uint64_t formatChanges_ = 0;
    uint64_t stepErrors_ = 0;
    uint64_t latencyWarnings_ = 0;
    uint64_t ssrcChanges_ = 0;

    bool haveSeq_ = false;
    uint16_t nextSeq_ = 0;
    bool haveSsrc_ = false;
    uint32_t ssrc_ = 0;
    uint8_t payloadType_ = 0;
    bool haveHeader_ = false;
    JxsPacketHeader lastHeader_;
    bool lastSlice_ = false;
    bool lastSequential_ = true;
    uint8_t lastInterlace_ = 0;

    // laufendes Bild
    bool inFrame_ = false;
    uint32_t frameTs_ = 0;
    uint64_t framePackets_ = 0;
    uint64_t frameBytes_ = 0;
    uint64_t frameFirstNs_ = 0;
    uint64_t frameLastNs_ = 0;
    bool frameMarker_ = false;
    uint16_t expectedCounter_ = 0;
    bool haveFrameCounter_ = false;
    uint8_t prevFrameCounter_ = 0;
    bool havePrevTs_ = false;
    uint32_t prevTs_ = 0;
    int32_t lastStep_ = 0;
    int32_t minStep_ = 0;
    int32_t maxStep_ = 0;
    bool haveStep_ = false;

    // abgeschlossene Bilder
    uint64_t lastFramePackets_ = 0;
    uint64_t minFramePackets_ = ~0ULL;
    uint64_t maxFramePackets_ = 0;
    uint64_t lastFrameBytes_ = 0;
    uint64_t minFrameBytes_ = ~0ULL;
    uint64_t maxFrameBytes_ = 0;
    double sumFrameBytes_ = 0;
    double lastSendPct_ = 0;
    double minSendPct_ = 0;
    double maxSendPct_ = 0;
    bool haveSend_ = false;
    int64_t lastLatencyNs_ = 0;
    double latencyMinUs_ = 0;
    double latencyMaxUs_ = 0;
    double latencySumUs_ = 0;
    uint64_t latencyCount_ = 0;
    bool havePrevArrival_ = false;
    uint64_t prevArrivalNs_ = 0;
    Histogram iptHist_;
    Histogram latencyHist_;

    std::optional<JxsCodestreamInfo> info_;

    // Rate
    double secondStart_ = -1;
    uint64_t secondPackets_ = 0;
    uint64_t secondBytes_ = 0;
    double lastMbit_ = 0;
    double lastPps_ = 0;

    Level lastNotified_ = Level::Ok;
    double lastFailSec_ = -1e9;
    double lastWarnSec_ = -1e9;
    std::string lastCause_;
    TimeSeries mbitSeries_;
    TimeSeries frameBytesSeries_;
    TimeSeries sendSeries_;
    TimeSeries latencySeries_;
};

} // namespace st2110

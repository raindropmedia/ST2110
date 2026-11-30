#include "core/JxsAnalyzer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace st2110 {

using nlohmann::json;

namespace {

constexpr double kRtpClockHz = 90000.0;
constexpr double kVerdictWindowSec = 10.0;
constexpr size_t kSeriesCapacity = 6000;

json check(const char* id, const char* label, const std::string& value, const std::string& limit,
           const char* verdict, const std::string& note = {}) {
    return json{{"id", id},       {"label", label},     {"value", value},
                {"limit", limit}, {"verdict", verdict}, {"note", note}};
}

std::string fixed(double v, int digits) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*f", digits, v);
    return buf;
}

const char* levelName(JxsAnalyzer::Level level) {
    switch (level) {
    case JxsAnalyzer::Level::Ok:
        return "ok";
    case JxsAnalyzer::Level::Warn:
        return "warn";
    case JxsAnalyzer::Level::Fail:
        break;
    }
    return "failed";
}

bool sameFormat(const JxsCodestreamInfo& a, const JxsCodestreamInfo& b) {
    return a.ppih == b.ppih && a.plev == b.plev && a.width == b.width && a.height == b.height &&
           a.components == b.components && a.bitDepth == b.bitDepth && a.cpih == b.cpih;
}

} // namespace

JxsAnalyzer::JxsAnalyzer(const VideoFormat& format)
    : format_(format), periodNs_(framePeriodNs(format.rate)), mbitSeries_(kSeriesCapacity),
      frameBytesSeries_(kSeriesCapacity), sendSeries_(kSeriesCapacity), latencySeries_(kSeriesCapacity) {
    const double ticks = periodNs_ * kRtpClockHz / 1e9;
    stepMin_ = static_cast<int>(std::floor(ticks));
    stepMax_ = static_cast<int>(std::ceil(ticks));
    iptHist_ = Histogram(0.0, 1000.0, 500);          // µs
    latencyHist_ = Histogram(-1000.0, 40000.0, 410); // µs, 100-µs-Klassen
}

void JxsAnalyzer::reset() {
    *this = JxsAnalyzer(format_);
}

JxsAnalyzer::Level JxsAnalyzer::verdict(double nowSec) const {
    if (nowSec - lastFailSec_ < kVerdictWindowSec) {
        return Level::Fail;
    }
    if (nowSec - lastWarnSec_ < kVerdictWindowSec) {
        return Level::Warn;
    }
    return Level::Ok;
}

void JxsAnalyzer::finishFrame(double nowSec) {
    if (!inFrame_) {
        return;
    }
    inFrame_ = false;
    ++frames_;
    lastFramePackets_ = framePackets_;
    minFramePackets_ = std::min(minFramePackets_, framePackets_);
    maxFramePackets_ = std::max(maxFramePackets_, framePackets_);
    lastFrameBytes_ = frameBytes_;
    minFrameBytes_ = std::min(minFrameBytes_, frameBytes_);
    maxFrameBytes_ = std::max(maxFrameBytes_, frameBytes_);
    sumFrameBytes_ += static_cast<double>(frameBytes_);
    frameBytesSeries_.add(nowSec, static_cast<double>(frameBytes_));
    if (!frameMarker_) {
        ++noMarker_;
        lastWarnSec_ = nowSec;
        lastCause_ = "kein RTP-Marker am Bildende";
    }
    // Sendedauer: erstes bis letztes Paket im Verhältnis zur Bildperiode
    const double pct = static_cast<double>(frameLastNs_ - frameFirstNs_) / periodNs_ * 100.0;
    lastSendPct_ = pct;
    if (!haveSend_) {
        minSendPct_ = maxSendPct_ = pct;
        haveSend_ = true;
    } else {
        minSendPct_ = std::min(minSendPct_, pct);
        maxSendPct_ = std::max(maxSendPct_, pct);
    }
    sendSeries_.add(nowSec, pct);
}

std::optional<JxsAnalyzer::Note> JxsAnalyzer::addPacket(const uint8_t* rtp, size_t size, uint64_t arrivalNs,
                                                        bool hwTimestamp, double nowSec) {
    ++packets_;
    bytes_ += size;
    ++secondPackets_;
    secondBytes_ += size;
    if (!hwTimestamp) {
        ++swPackets_;
    }
    if (secondStart_ < 0) {
        secondStart_ = nowSec;
    }
    std::string fail;
    std::string warn;

    JxsPacket p;
    if (!parseJxsPacket(rtp, size, p)) {
        ++badRtp_;
        fail = "RTP-Paket zu kurz für Kopf und Nutzdaten-Kopf";
    } else {
        if (p.version != 2 || p.padding || p.extension || p.csrcCount != 0) {
            ++badRtp_;
            warn = "RTP-Kopf: V=2, P=0, X=0, CC=0 erwartet";
        }
        if (haveSsrc_ && p.ssrc != ssrc_) {
            ++ssrcChanges_;
            warn = "SSRC gewechselt";
        }
        haveSsrc_ = true;
        ssrc_ = p.ssrc;
        payloadType_ = p.payloadType;

        // Sequenznummern
        if (haveSeq_) {
            const int16_t delta = static_cast<int16_t>(p.sequence - nextSeq_);
            if (delta > 0) {
                lost_ += static_cast<uint64_t>(delta);
                fail = std::to_string(delta) + " Pakete fehlen (Sequenznummer)";
                nextSeq_ = static_cast<uint16_t>(p.sequence + 1);
            } else if (delta < 0) {
                ++reordered_;
                if (lost_ > 0) {
                    --lost_;
                }
                warn = "Paket außer der Reihe";
            } else {
                nextSeq_ = static_cast<uint16_t>(p.sequence + 1);
            }
        } else {
            haveSeq_ = true;
            nextSeq_ = static_cast<uint16_t>(p.sequence + 1);
        }

        // Nutzdaten-Kopf
        const JxsPacketHeader& h = p.header;
        if (h.interlace == 1) {
            ++badHeader_;
            fail = "I-Feld 01 ist ungültig";
        }
        const bool interlaceMismatch = format_.interlaced ? h.interlace < 2 : h.interlace != 0;
        if (interlaceMismatch && h.interlace != 1) {
            ++badHeader_;
            warn = "Halbbildkennung (I) passt nicht zum Flow";
        }
        if (haveHeader_ && (h.sliceMode != lastSlice_ || h.sequential != lastSequential_)) {
            ++formatChanges_;
            warn = "Paketierungs- oder Übertragungsmodus (K, T) geändert";
        }
        lastSlice_ = h.sliceMode;
        lastSequential_ = h.sequential;
        lastInterlace_ = h.interlace;
        lastHeader_ = h;
        haveHeader_ = true;

        // Bildwechsel: neuer RTP-Zeitstempel
        if (!inFrame_ || p.timestamp != frameTs_) {
            finishFrame(nowSec);
            if (havePrevTs_) {
                const int32_t step = static_cast<int32_t>(p.timestamp - prevTs_);
                lastStep_ = step;
                if (!haveStep_) {
                    minStep_ = maxStep_ = step;
                    haveStep_ = true;
                } else {
                    minStep_ = std::min(minStep_, step);
                    maxStep_ = std::max(maxStep_, step);
                }
                if (step < stepMin_ || step > stepMax_) {
                    ++stepErrors_;
                    warn = "RTP-Zeitstempelschritt " + std::to_string(step) + " statt " +
                           std::to_string(stepMin_) +
                           (stepMax_ != stepMin_ ? "/" + std::to_string(stepMax_) : "");
                }
            }
            if (haveFrameCounter_ && h.frameCounter != static_cast<uint8_t>((prevFrameCounter_ + 1) & 0x1F)) {
                ++fCounterErrors_;
                warn = "F-Zähler springt von " + std::to_string(prevFrameCounter_) + " auf " +
                       std::to_string(h.frameCounter);
            }
            haveFrameCounter_ = true;
            prevFrameCounter_ = h.frameCounter;
            prevTs_ = p.timestamp;
            havePrevTs_ = true;
            inFrame_ = true;
            frameTs_ = p.timestamp;
            framePackets_ = 0;
            frameBytes_ = 0;
            frameFirstNs_ = arrivalNs;
            frameMarker_ = false;
            expectedCounter_ = 0;
            // Zeitbezug: erstes Paket gegen die Sollzeit aus dem RTP-Zeitstempel
            const uint64_t seconds = arrivalNs / 1000000000ULL;
            const uint64_t rest = arrivalNs % 1000000000ULL;
            const auto ticks = static_cast<uint32_t>(seconds * 90000ULL + rest * 90000ULL / 1000000000ULL);
            const auto delta = static_cast<int32_t>(ticks - p.timestamp);
            const auto latencyNs = static_cast<int64_t>(std::llround(delta * 1e9 / kRtpClockHz));
            lastLatencyNs_ = latencyNs;
            const double us = static_cast<double>(latencyNs) / 1000.0;
            if (latencyCount_ == 0) {
                latencyMinUs_ = latencyMaxUs_ = us;
            } else {
                latencyMinUs_ = std::min(latencyMinUs_, us);
                latencyMaxUs_ = std::max(latencyMaxUs_, us);
            }
            latencySumUs_ += us;
            ++latencyCount_;
            latencyHist_.add(us);
            latencySeries_.add(nowSec, us);
            if (std::abs(static_cast<double>(latencyNs)) > periodNs_) {
                ++latencyWarnings_;
                warn = "Zeitbezug: erstes Paket " + fixed(us / 1000.0, 1) + " ms neben der Sollzeit";
            }
        }
        // Paketzähler im Bild: P zählt je Paket von 0, SEP zählt jeweils nach 2048 Paketen hoch
        const uint32_t counter = static_cast<uint32_t>(h.sepCounter) * 2048u + h.packetCounter;
        if (!h.sliceMode && counter != expectedCounter_) {
            ++counterErrors_;
            fail = "Paketzähler (P/SEP) springt im Bild von " + std::to_string(expectedCounter_) + " auf " +
                   std::to_string(counter);
        }
        expectedCounter_ = static_cast<uint16_t>(counter + 1);
        ++framePackets_;
        frameBytes_ += p.payloadBytes;
        frameLastNs_ = arrivalNs;
        if (p.marker) {
            frameMarker_ = true;
        }
        // Kopf des Codestreams: erstes Paket des Bildes beginnt mit SOC
        if (framePackets_ == 1 && p.payloadBytes >= 2) {
            if (auto parsed = parseJxsCodestreamHeader(p.payload, p.payloadBytes)) {
                if (info_ && !sameFormat(*info_, *parsed)) {
                    ++formatChanges_;
                    warn = "Codestream-Kopf (Profil, Level, Größe oder Format) geändert";
                }
                info_ = parsed;
            }
        }
    }

    // Paketabstand
    if (havePrevArrival_ && arrivalNs >= prevArrivalNs_) {
        iptHist_.add(static_cast<double>(arrivalNs - prevArrivalNs_) / 1000.0);
    }
    havePrevArrival_ = true;
    prevArrivalNs_ = arrivalNs;

    if (!fail.empty()) {
        lastFailSec_ = nowSec;
        lastCause_ = fail;
    } else if (!warn.empty()) {
        lastWarnSec_ = nowSec;
        lastCause_ = warn;
    }

    std::optional<Note> note;
    if (nowSec - secondStart_ >= 1.0) {
        const double dt = nowSec - secondStart_;
        lastPps_ = static_cast<double>(secondPackets_) / dt;
        lastMbit_ = static_cast<double>(secondBytes_) * 8.0 / dt / 1e6;
        mbitSeries_.add(nowSec, lastMbit_);
        secondStart_ = nowSec;
        secondPackets_ = 0;
        secondBytes_ = 0;
        const Level now = verdict(nowSec);
        if (now != lastNotified_) {
            note = Note{now, now == Level::Ok ? std::string("wieder in Ordnung") : lastCause_};
            lastNotified_ = now;
        }
    }
    return note;
}

nlohmann::json JxsAnalyzer::system10Checks() const {
    json checks = json::array();
    if (latencyCount_ > 0) {
        const double limit = periodNs_ / 1000.0;
        const bool inside = latencyMinUs_ >= -limit && latencyMaxUs_ <= limit;
        checks.push_back(check("rtp-ptp", "RTP-Zeitstempel gegen PTP-Zeit (erstes Paket des Bildes)",
                               fixed(latencyMinUs_, 0) + " … " + fixed(latencyMaxUs_, 0) + " µs",
                               fixed(-limit, 0) + " … " + fixed(limit, 0) + " µs (eine Bildperiode)",
                               inside ? "ok" : "warn",
                               "Richtwert: ST 2110-22 verweist auf das Modell von ST 2110-21, ein Grenzwert "
                               "steht dort nicht für diesen Wert."));
    }
    if (haveStep_) {
        const bool ok = minStep_ >= stepMin_ && maxStep_ <= stepMax_;
        checks.push_back(check(
            "rtp-step", "RTP-Zeitstempelschritt je Bild (90 kHz)",
            std::to_string(minStep_) + " … " + std::to_string(maxStep_),
            std::to_string(stepMin_) + (stepMax_ != stepMin_ ? " … " + std::to_string(stepMax_) : ""),
            ok ? "ok" : "fail", "Takt 90 kHz: Schritt = 90000 / Bildrate (bei Zeilensprung je Halbbild)."));
    }
    checks.push_back(check("loss", "Paketverlust (Sequenznummern)", std::to_string(lost_), "0",
                           lost_ == 0 ? "ok" : "fail"));
    checks.push_back(check("reorder", "Vertauschte Pakete", std::to_string(reordered_), "0",
                           reordered_ == 0 ? "ok" : "warn", "Paketreihenfolge im Netz geändert."));
    return checks;
}

json JxsAnalyzer::toJson(double nowSec, double windowSec, size_t maxPoints) const {
    json format = nullptr;
    if (info_) {
        const auto& i = *info_;
        const std::string profile = jxsProfileName(i.ppih);
        const std::string level = jxsLevelName(i.plev);
        const std::string sub = jxsSublevelName(i.plev);
        char ppih[8], plev[8];
        std::snprintf(ppih, sizeof ppih, "0x%04X", i.ppih);
        std::snprintf(plev, sizeof plev, "0x%04X", i.plev);
        format = json{{"profile", profile.empty() ? json(nullptr) : json(profile)},
                      {"ppih", ppih},
                      {"level", level.empty() ? json(nullptr) : json(level)},
                      {"sublevel", sub.empty() ? json(nullptr) : json(sub)},
                      {"plev", plev},
                      {"width", i.width},
                      {"height", i.height},
                      {"components", i.components},
                      {"bitDepth", i.hasComponentTable ? json(i.bitDepth) : json(nullptr)},
                      {"sampling", i.hasComponentTable ? json(jxsSamplingName(i)) : json(nullptr)},
                      {"colourTransform", i.cpih},
                      {"decompositionH", i.nlx},
                      {"decompositionV", i.nly},
                      {"lossless", i.fq == 0},
                      {"rawMode", i.rawMode},
                      {"longHeader", i.longHeader},
                      {"codestreamBytes", i.codestreamBytes ? json(i.codestreamBytes) : json(nullptr)}};
    }
    const double avgBytes = frames_ ? sumFrameBytes_ / static_cast<double>(frames_) : 0.0;
    const double pixels = info_ ? static_cast<double>(info_->width) * info_->height : 0.0;
    // Konstante Bildgröße: Abweichung höchstens 1 % zwischen kleinstem und größtem Bild (CBR-Encoder)
    const bool cbr = frames_ > 2 && maxFrameBytes_ <= minFrameBytes_ + minFrameBytes_ / 100;
    return json{
        {"verdict", packets_ ? json(levelName(verdict(nowSec))) : json(nullptr)},
        {"cause", lastCause_},
        {"packets", packets_},
        {"bytes", bytes_},
        {"frames", frames_},
        {"lost", lost_},
        {"reordered", reordered_},
        {"badRtp", badRtp_},
        {"badHeader", badHeader_},
        {"counterErrors", counterErrors_},
        {"frameCounterErrors", fCounterErrors_},
        {"noMarker", noMarker_},
        {"formatChanges", formatChanges_},
        {"stepErrors", stepErrors_},
        {"ssrcChanges", ssrcChanges_},
        {"payloadType", payloadType_},
        {"mode", haveHeader_
                     ? json{{"sliceMode", lastHeader_.sliceMode},
                            {"packetization", lastHeader_.sliceMode ? "Slice (K=1)" : "Codestream (K=0)"},
                            {"sequential", lastHeader_.sequential},
                            {"interlace", lastHeader_.interlace}}
                     : json(nullptr)},
        {"format", format},
        {"frameSize", frames_
                          ? json{{"lastBytes", lastFrameBytes_},
                                 {"minBytes", minFrameBytes_},
                                 {"maxBytes", maxFrameBytes_},
                                 {"avgBytes", avgBytes},
                                 {"lastPackets", lastFramePackets_},
                                 {"minPackets", minFramePackets_},
                                 {"maxPackets", maxFramePackets_},
                                 {"cbr", cbr},
                                 {"bitsPerPixel", pixels > 0 ? json(avgBytes * 8.0 / pixels) : json(nullptr)}}
                          : json(nullptr)},
        {"sendDuration",
         haveSend_ ? json{{"lastPct", lastSendPct_}, {"minPct", minSendPct_}, {"maxPct", maxSendPct_}}
                   : json(nullptr)},
        {"rtpStep", json{{"last", haveStep_ ? json(lastStep_) : json(nullptr)},
                         {"min", haveStep_ ? json(minStep_) : json(nullptr)},
                         {"max", haveStep_ ? json(maxStep_) : json(nullptr)},
                         {"expectedMin", stepMin_},
                         {"expectedMax", stepMax_},
                         {"errors", stepErrors_}}},
        {"latency", latencyCount_ ? json{{"lastUs", static_cast<double>(lastLatencyNs_) / 1000.0},
                                         {"minUs", latencyMinUs_},
                                         {"maxUs", latencyMaxUs_},
                                         {"avgUs", latencySumUs_ / static_cast<double>(latencyCount_)},
                                         {"warnings", latencyWarnings_},
                                         {"histogram", histogramToJson(latencyHist_)}}
                                  : json(nullptr)},
        {"iptHistogram", histogramToJson(iptHist_)},
        {"periodUs", periodNs_ / 1000.0},
        {"rate", json{{"mbit", lastMbit_}, {"pps", lastPps_}}},
        {"swTimestampPackets", swPackets_},
        {"series", json{{"mbit", mbitSeries_.toJson(windowSec, maxPoints)},
                        {"frameBytes", frameBytesSeries_.toJson(windowSec, maxPoints)},
                        {"sendPct", sendSeries_.toJson(windowSec, maxPoints)},
                        {"latencyUs", latencySeries_.toJson(windowSec, maxPoints)}}},
        {"system10", system10Checks()},
    };
}

} // namespace st2110

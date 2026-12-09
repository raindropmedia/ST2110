#include "core/NdiAnalyzer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace st2110 {

using json = nlohmann::json;

namespace {

const char* levelName(NdiAnalyzer::Level level) {
    switch (level) {
    case NdiAnalyzer::Level::Ok:
        return "ok";
    case NdiAnalyzer::Level::Warn:
        return "warn";
    case NdiAnalyzer::Level::Fail:
        break;
    }
    return "failed";
}

} // namespace

NdiAnalyzer::NdiAnalyzer(std::string sourceName) : sourceName_(std::move(sourceName)) {}

void NdiAnalyzer::reset() {
    *this = NdiAnalyzer(sourceName_);
}

void NdiAnalyzer::closeSecond(double nowSec) {
    const double span = nowSec - secondStart_;
    if (span <= 0) {
        return;
    }
    lastFps_ = static_cast<double>(secondFrames_) / span;
    lastMbit_ = static_cast<double>(secondBytes_) * 8.0 / span / 1e6;
    fpsSeries_.add(nowSec, lastFps_);
    if (secondMaxIntervalUs_ > 0) {
        intervalSeries_.add(nowSec, secondMaxIntervalUs_);
    }
    if (offsetSecondCount_ > 0) {
        offsetSeries_.add(nowSec, offsetSecondSum_ / static_cast<double>(offsetSecondCount_));
    }
    queueSeries_.add(nowSec, perf_.videoQueued);
    secondStart_ = nowSec;
    secondFrames_ = 0;
    secondBytes_ = 0;
    secondMaxIntervalUs_ = 0;
    offsetSecondSum_ = 0;
    offsetSecondCount_ = 0;
}

std::optional<NdiAnalyzer::Note> NdiAnalyzer::addVideo(const NdiVideoReport& r, double nowSec,
                                                       int64_t wallNs) {
    std::optional<Note> note;
    if (secondStart_ < 0) {
        secondStart_ = nowSec;
    }
    // Format
    const bool sameFormat = haveFormat_ && r.width == format_.width && r.height == format_.height &&
                            r.rateNumerator == format_.rateNumerator &&
                            r.rateDenominator == format_.rateDenominator &&
                            r.interlaced == format_.interlaced && std::strcmp(r.fourcc, format_.fourcc) == 0;
    if (!sameFormat) {
        if (haveFormat_) {
            ++formatChanges_;
            note = Note{Level::Warn, "Format geändert"};
            lastCause_ = "Formatwechsel";
        }
        format_ = r;
        haveFormat_ = true;
        const double fps = r.rateDenominator > 0 && r.rateNumerator > 0
                               ? static_cast<double>(r.rateNumerator) / r.rateDenominator
                               : 0.0;
        periodUs_ = fps > 0 ? 1e6 / fps : 0.0;
        // Einteilung: 0 … vier Bildperioden
        intervalHist_ = Histogram(0, std::max(4 * periodUs_, 1000.0), 80);
        haveLastVideo_ = false; // der Abstand über den Wechsel zählt nicht
        haveTimecode_ = false;
    }
    ++videoFrames_;
    videoBytes_ += r.bytes;
    ++secondFrames_;
    secondBytes_ += r.bytes;

    // Abstand der Bilder
    if (haveLastVideo_ && periodUs_ > 0) {
        const double dt = (nowSec - lastVideoAt_) * 1e6;
        lastIntervalUs_ = dt;
        if (intervalCount_ == 0) {
            intervalMinUs_ = intervalMaxUs_ = dt;
        }
        intervalMinUs_ = std::min(intervalMinUs_, dt);
        intervalMaxUs_ = std::max(intervalMaxUs_, dt);
        ++intervalCount_;
        intervalHist_.add(dt);
        secondMaxIntervalUs_ = std::max(secondMaxIntervalUs_, dt);
        if (dt > 1.5 * periodUs_) {
            ++lateFrames_;
            lastLateAt_ = nowSec;
            lastCause_ = "Bild kam zu spät";
            if (!note) {
                char text[96];
                std::snprintf(text, sizeof text, "Bildabstand %.1f ms (Soll %.1f ms)", dt / 1000.0,
                              periodUs_ / 1000.0);
                note = Note{Level::Warn, text};
            }
        } else if (dt < 0.5 * periodUs_) {
            ++burstFrames_;
            lastLateAt_ = nowSec;
            lastCause_ = "Bilder gestaut";
        }
    }
    haveLastVideo_ = true;
    lastVideoAt_ = nowSec;

    // Zeitcode: Schritt gegen die Bildperiode (100-ns-Einheiten)
    if (periodUs_ > 0) {
        if (haveTimecode_) {
            const double step = static_cast<double>(r.timecode - lastTimecode_) / 10.0; // µs
            if (std::fabs(step - periodUs_) > 0.5 * periodUs_) {
                ++timecodeJumps_;
                lastTimecodeJumpAt_ = nowSec;
                lastCause_ = "Zeitcode springt";
                if (!note) {
                    char text[96];
                    std::snprintf(text, sizeof text, "Zeitcode-Schritt %.1f ms (Soll %.1f ms)", step / 1000.0,
                                  periodUs_ / 1000.0);
                    note = Note{Level::Warn, text};
                }
            }
        }
        haveTimecode_ = true;
        lastTimecode_ = r.timecode;
    }
    haveLastVideoTc_ = true;
    lastVideoTc_ = r.timecode;

    // Sendezeitstempel gegen lokale Uhr
    if (r.timestamp > 0 && wallNs > 0) {
        const double offsetUs =
            (static_cast<double>(wallNs) / 1000.0) - static_cast<double>(r.timestamp) / 10.0;
        lastOffsetUs_ = offsetUs;
        if (offsetCount_ == 0) {
            offsetMinUs_ = offsetMaxUs_ = offsetUs;
            jitterHist_ = Histogram(0, 50000.0, 100); // 0 … 50 ms über dem Minimum
        }
        offsetMinUs_ = std::min(offsetMinUs_, offsetUs);
        offsetMaxUs_ = std::max(offsetMaxUs_, offsetUs);
        ++offsetCount_;
        offsetSumUs_ += offsetUs;
        jitterHist_.add(offsetUs - offsetMinUs_);
        offsetSecondSum_ += offsetUs;
        ++offsetSecondCount_;
    }

    if (nowSec - secondStart_ >= 1.0) {
        closeSecond(nowSec);
    }
    return note;
}

std::optional<NdiAnalyzer::Note> NdiAnalyzer::addAudio(const NdiAudioReport& r, double nowSec, int64_t) {
    std::optional<Note> note;
    if (r.sampleRate == 0 || r.channels == 0) {
        return note;
    }
    ++audioBlocks_;
    audioSamples_ += r.samples;
    audioRate_ = r.sampleRate;
    audioChannels_ = r.channels;
    // Lückenlosigkeit: erwarteter Zeitcode = letzter + Länge des Blocks
    if (haveAudioTc_) {
        const double gapMs = static_cast<double>(r.timecode - nextAudioTc_) / 10000.0;
        if (std::fabs(gapMs) > 2.0) {
            ++audioGaps_;
            lastAudioGapAt_ = nowSec;
            lastCause_ = "Lücke im Ton";
            char text[96];
            std::snprintf(text, sizeof text, "Ton: Zeitcode weicht um %.1f ms ab", gapMs);
            note = Note{Level::Warn, text};
        }
    }
    haveAudioTc_ = true;
    nextAudioTc_ = r.timecode + static_cast<int64_t>(static_cast<double>(r.samples) * 1e7 / r.sampleRate);
    // Versatz Bild/Ton: Zeitcode des Tonblocks gegen den des letzten Bildes (positiv: Ton später)
    if (haveLastVideoTc_) {
        const double ms = static_cast<double>(r.timecode - lastVideoTc_) / 10000.0;
        avLastMs_ = ms;
        if (avCount_ == 0) {
            avMinMs_ = avMaxMs_ = ms;
        }
        avMinMs_ = std::min(avMinMs_, ms);
        avMaxMs_ = std::max(avMaxMs_, ms);
        avSumMs_ += ms;
        ++avCount_;
    }
    return note;
}

std::optional<NdiAnalyzer::Note> NdiAnalyzer::addPerformance(const NdiPerformance& p, double nowSec) {
    std::optional<Note> note;
    if (havePerf_) {
        const uint64_t dv = p.videoDropped >= prevVideoDropped_ ? p.videoDropped - prevVideoDropped_ : 0;
        const uint64_t da = p.audioDropped >= prevAudioDropped_ ? p.audioDropped - prevAudioDropped_ : 0;
        if (dv > 0 || da > 0) {
            lastDropAt_ = nowSec;
            lastCause_ = dv > 0 ? "Bilder verworfen" : "Ton verworfen";
            note = Note{Level::Fail, "Empfänger verwirft " + std::to_string(dv) + " Bilder, " +
                                         std::to_string(da) + " Tonblöcke (zu langsam oder Netz überlastet)"};
        }
    }
    prevVideoDropped_ = p.videoDropped;
    prevAudioDropped_ = p.audioDropped;
    havePerf_ = true;
    const bool none = p.connections == 0;
    if (none && !noConnection_) {
        note = Note{Level::Warn, "keine Verbindung zur Quelle"};
        lastCause_ = "keine Verbindung";
    } else if (!none && noConnection_) {
        note = Note{Level::Ok, "Verbindung zur Quelle steht"};
    }
    noConnection_ = none;
    perf_ = p;
    maxVideoQueue_ = std::max(maxVideoQueue_, p.videoQueued);
    return note;
}

void NdiAnalyzer::addInterfaceBytes(uint64_t rx, uint64_t tx, double nowSec) {
    if (haveInterface_ && nowSec > lastInterfaceAt_) {
        const double span = nowSec - lastInterfaceAt_;
        rxMbit_ = static_cast<double>(rx >= lastRx_ ? rx - lastRx_ : 0) * 8.0 / span / 1e6;
        txMbit_ = static_cast<double>(tx >= lastTx_ ? tx - lastTx_ : 0) * 8.0 / span / 1e6;
        rxSeries_.add(nowSec, rxMbit_);
        txSeries_.add(nowSec, txMbit_);
    }
    haveInterface_ = true;
    lastRx_ = rx;
    lastTx_ = tx;
    lastInterfaceAt_ = nowSec;
}

NdiAnalyzer::Level NdiAnalyzer::verdict(double nowSec) const {
    if (videoFrames_ == 0) {
        return Level::Ok;
    }
    // Stillstand: kein Bild seit mehr als kStallSec (bzw. zehn Bildperioden)
    const double stall = std::max(kStallSec, 10.0 * periodUs_ / 1e6);
    if (nowSec - lastVideoAt_ > stall) {
        return Level::Fail;
    }
    if (recent(lastDropAt_, nowSec)) {
        return Level::Fail;
    }
    if (noConnection_) {
        return Level::Warn;
    }
    if (recent(lastLateAt_, nowSec) || recent(lastTimecodeJumpAt_, nowSec) ||
        recent(lastAudioGapAt_, nowSec)) {
        return Level::Warn;
    }
    // Warteschlange füllt sich: der Empfänger holt die Bilder nicht schnell genug ab
    if (perf_.videoQueued > 3) {
        return Level::Warn;
    }
    return Level::Ok;
}

json NdiAnalyzer::toJson(double nowSec, double windowSec, size_t maxPoints) const {
    json format = nullptr;
    if (haveFormat_) {
        const double fps = periodUs_ > 0 ? 1e6 / periodUs_ : 0.0;
        format = json{{"width", format_.width},
                      {"height", format_.height},
                      {"fourcc", std::string(format_.fourcc)},
                      {"rateNumerator", format_.rateNumerator},
                      {"rateDenominator", format_.rateDenominator},
                      {"fps", fps},
                      {"interlaced", format_.interlaced}};
    }
    const bool stalled =
        videoFrames_ > 0 && nowSec - lastVideoAt_ > std::max(kStallSec, 10.0 * periodUs_ / 1e6);
    json interval = nullptr;
    if (intervalCount_ > 0) {
        interval = json{{"lastUs", lastIntervalUs_}, {"minUs", intervalMinUs_},
                        {"maxUs", intervalMaxUs_},   {"late", lateFrames_},
                        {"burst", burstFrames_},     {"histogram", histogramToJson(intervalHist_)}};
    }
    json offset = nullptr;
    if (offsetCount_ > 0) {
        // Drift: Steigung des Versatzes über die Zeit (µs je s = ppm), nur mit genug Messdauer
        double driftPpm = 0;
        bool haveDrift = false;
        const auto& pts = offsetSeries_.points();
        if (pts.size() >= 10 && pts.back().t - pts.front().t >= 10.0) {
            double st = 0, sv = 0, stt = 0, stv = 0;
            const double n = static_cast<double>(pts.size());
            for (const auto& p : pts) {
                st += p.t;
                sv += p.v;
                stt += p.t * p.t;
                stv += p.t * p.v;
            }
            const double denom = n * stt - st * st;
            if (denom > 0) {
                driftPpm = (n * stv - st * sv) / denom;
                haveDrift = true;
            }
        }
        offset = json{{"lastUs", lastOffsetUs_},
                      {"minUs", offsetMinUs_},
                      {"maxUs", offsetMaxUs_},
                      {"avgUs", offsetSumUs_ / static_cast<double>(offsetCount_)},
                      {"jitterUs", lastOffsetUs_ - offsetMinUs_},
                      {"jitterMaxUs", offsetMaxUs_ - offsetMinUs_},
                      {"driftPpm", haveDrift ? json(driftPpm) : json(nullptr)},
                      {"histogram", histogramToJson(jitterHist_)}};
    }
    json audio = nullptr;
    if (audioBlocks_ > 0) {
        audio = json{{"sampleRate", audioRate_},
                     {"channels", audioChannels_},
                     {"blocks", audioBlocks_},
                     {"samples", audioSamples_},
                     {"gaps", audioGaps_}};
    }
    json av = nullptr;
    if (avCount_ > 0) {
        av = json{{"lastMs", avLastMs_},
                  {"minMs", avMinMs_},
                  {"maxMs", avMaxMs_},
                  {"avgMs", avSumMs_ / static_cast<double>(avCount_)}};
    }
    json sdk = nullptr;
    if (havePerf_) {
        sdk = json{{"videoFrames", perf_.videoFrames}, {"videoDropped", perf_.videoDropped},
                   {"audioFrames", perf_.audioFrames}, {"audioDropped", perf_.audioDropped},
                   {"videoQueued", perf_.videoQueued}, {"audioQueued", perf_.audioQueued},
                   {"videoQueuedMax", maxVideoQueue_}, {"connections", perf_.connections}};
    }
    return json{
        {"verdict", videoFrames_ ? json(levelName(verdict(nowSec))) : json(nullptr)},
        {"cause", lastCause_},
        {"source", sourceName_},
        {"frames", videoFrames_},
        {"stalled", stalled},
        {"formatChanges", formatChanges_},
        {"timecodeJumps", timecodeJumps_},
        {"format", format},
        {"interval", interval},
        {"periodUs", periodUs_},
        {"offset", offset},
        {"audio", audio},
        {"avOffset", av},
        {"sdk", sdk},
        {"rate", json{{"fps", lastFps_},
                      {"decodedMbit", lastMbit_},
                      {"interfaceRxMbit", haveInterface_ ? json(rxMbit_) : json(nullptr)},
                      {"interfaceTxMbit", haveInterface_ ? json(txMbit_) : json(nullptr)}}},
        {"series", json{{"fps", fpsSeries_.toJson(windowSec, maxPoints)},
                        {"intervalUs", intervalSeries_.toJson(windowSec, maxPoints)},
                        {"offsetUs", offsetSeries_.toJson(windowSec, maxPoints)},
                        {"rxMbit", rxSeries_.toJson(windowSec, maxPoints)},
                        {"txMbit", txSeries_.toJson(windowSec, maxPoints)},
                        {"queue", queueSeries_.toJson(windowSec, maxPoints)}}},
    };
}

} // namespace st2110

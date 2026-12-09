#include "core/LevelCheck.h"

#include <algorithm>
#include <cstdio>

namespace st2110 {

using nlohmann::json;

namespace {

constexpr double kRateWindowSec = 2.0;

// Zahl mit deutschem Dezimalkomma für Ereignistexte.
std::string decimal(double v, int digits) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*f", digits, v);
    std::string s = buf;
    std::replace(s.begin(), s.end(), '.', ',');
    return s;
}

std::string percent(double v) {
    return decimal(v, v < 10 ? 1 : 0) + " %";
}

double areaPct(uint64_t count, uint64_t pixels) {
    return pixels == 0 ? 0.0 : 100.0 * static_cast<double>(count) / static_cast<double>(pixels);
}

const char* kindKey(size_t kind) {
    static const char* kKeys[kLevelCheckKinds] = {"gamut", "luma", "reserved"};
    return kKeys[kind];
}

} // namespace

LevelFrameVerdict judgeLevels(const LevelStats& stats, const LevelLimits& limits) {
    LevelFrameVerdict v;
    v.gamutAreaPct = areaPct(stats.gamutErrors, stats.pixels);
    v.lumaAreaPct = areaPct(stats.lumaR103Errors, stats.pixels);
    v.reservedCodes = stats.reservedCodes;
    v.violated[static_cast<size_t>(LevelCheckKind::Gamut)] = v.gamutAreaPct > limits.areaPct;
    v.violated[static_cast<size_t>(LevelCheckKind::Luma)] = v.lumaAreaPct > limits.areaPct;
    v.violated[static_cast<size_t>(LevelCheckKind::Reserved)] = v.reservedCodes > 0;
    return v;
}

LevelTracker::LevelTracker(LevelLimits limits) : limits_(limits) {}

bool LevelTracker::start(double now) {
    if (!limits_.enabled) {
        return false;
    }
    if (limits_.fps > 0) {
        // Kleine Toleranz: Bilder kommen nicht auf die Mikrosekunde genau.
        const double period = 1.0 / limits_.fps;
        if (now - lastStart_ < period * 0.9) {
            return false;
        }
    }
    lastStart_ = now;
    return true;
}

void LevelTracker::skipped() {
    ++total_.skipped;
    ++interval_.skipped;
}

void LevelTracker::count(Counters& c, const LevelFrameVerdict& v) const {
    ++c.checked;
    for (size_t k = 0; k < kLevelCheckKinds; ++k) {
        c.frames[k] += v.violated[k] ? 1 : 0;
    }
    c.maxGamutAreaPct = std::max(c.maxGamutAreaPct, v.gamutAreaPct);
    c.maxLumaAreaPct = std::max(c.maxLumaAreaPct, v.lumaAreaPct);
    c.maxReservedCodes = std::max(c.maxReservedCodes, v.reservedCodes);
}

std::vector<LevelEvent> LevelTracker::add(const LevelStats& stats, double now) {
    const LevelFrameVerdict v = judgeLevels(stats, limits_);
    count(total_, v);
    count(interval_, v);
    if (!hasLast_) {
        firstTime_ = now;
    }
    hasLast_ = true;
    lastStats_ = stats;
    last_ = v;
    lastTime_ = now;
    recent_.push_back(now);
    while (!recent_.empty() && now - recent_.front() > kRateWindowSec) {
        recent_.pop_front();
    }

    std::vector<LevelEvent> events;
    const std::string limit = " (Grenze " + percent(limits_.areaPct) + " der Bildfläche, EBU R 103)";
    for (size_t k = 0; k < kLevelCheckKinds; ++k) {
        State& s = states_[k];
        const bool reserved = k == static_cast<size_t>(LevelCheckKind::Reserved);
        const double value = k == 0   ? v.gamutAreaPct
                             : k == 1 ? v.lumaAreaPct
                                      : static_cast<double>(v.reservedCodes);
        if (v.violated[k]) {
            s.lastViolation = now;
        }
        if (!s.active) {
            if (!v.violated[k]) {
                s.since = -1;
                continue;
            }
            if (s.since < 0) {
                s.since = now;
                s.episodeMax = 0;
            }
            s.episodeMax = std::max(s.episodeMax, value);
            // Sperrwerte beginnen sofort, Gamut und Y' erst nach der Mindestdauer.
            if (!reserved && now - s.since < limits_.minDurationSec) {
                continue;
            }
            s.active = true;
            s.since = -1;
            if (k == static_cast<size_t>(LevelCheckKind::Gamut)) {
                events.push_back({"warn", "Pegel: R'G'B' außerhalb des Gamuts auf " + percent(value) +
                                              " der Bildfläche" + limit});
            } else if (k == static_cast<size_t>(LevelCheckKind::Luma)) {
                events.push_back({"warn", "Pegel: Y' außerhalb des zulässigen Bereichs auf " +
                                              percent(value) + " der Bildfläche" + limit});
            } else {
                events.push_back({"error", "Pegel: Sperrwerte im Bild (" + std::to_string(v.reservedCodes) +
                                               " Bildpunkte); nicht nach SDI wandelbar"});
            }
        } else {
            if (v.violated[k]) {
                s.since = -1;
                s.episodeMax = std::max(s.episodeMax, value);
                continue;
            }
            if (s.since < 0) {
                s.since = now;
            }
            if (now - s.since < limits_.minDurationSec) {
                continue;
            }
            s.active = false;
            s.since = -1;
            if (reserved) {
                events.push_back({"info", "Pegel: keine Sperrwerte mehr (zuletzt bis zu " +
                                              std::to_string(static_cast<uint64_t>(s.episodeMax)) +
                                              " Bildpunkte)"});
            } else {
                events.push_back({"info", std::string("Pegel: ") + (k == 0 ? "Gamut" : "Y'") +
                                              " wieder innerhalb EBU R 103 (größte Fläche " +
                                              percent(s.episodeMax) + ")"});
            }
            s.episodeMax = 0;
        }
    }
    return events;
}

void LevelTracker::reset() {
    total_ = Counters{};
    interval_ = Counters{};
}

json LevelTracker::countersJson(const Counters& c) const {
    return json{{"checkedFrames", c.checked},         {"skippedFrames", c.skipped},
                {"gamutFrames", c.frames[0]},         {"lumaFrames", c.frames[1]},
                {"reservedFrames", c.frames[2]},      {"maxGamutAreaPct", c.maxGamutAreaPct},
                {"maxLumaAreaPct", c.maxLumaAreaPct}, {"maxReservedCodes", c.maxReservedCodes}};
}

json LevelTracker::verdict() const {
    if (!hasLast_) {
        return nullptr;
    }
    const bool anyActive =
        std::any_of(states_.begin(), states_.end(), [](const State& s) { return s.active; });
    return anyActive ? "failed" : "passed";
}

json LevelTracker::toJson(double now) const {
    // Prüfungen der letzten 2 s je Sekunde (in den ersten 2 s über die bisherige Laufzeit)
    double fps = 0;
    const double span = std::min(kRateWindowSec, now - firstTime_);
    if (hasLast_ && span > 0) {
        const auto n = std::count_if(recent_.begin(), recent_.end(),
                                     [&](double t) { return now - t <= kRateWindowSec; });
        fps = static_cast<double>(n) / span;
    }
    json out{
        {"enabled", limits_.enabled},
        {"limits",
         {{"areaPct", limits_.areaPct},
          {"minDurationSec", limits_.minDurationSec},
          {"fps", limits_.fps > 0 ? json(limits_.fps) : json(nullptr)},
          {"threads", limits_.threads}}},
        {"verdict", verdict()},
        {"checkedFps", fps},
        {"total", countersJson(total_)},
        {"last", nullptr},
    };
    if (hasLast_) {
        out["last"] = json{{"ageSec", now - lastTime_},
                           {"pixels", lastStats_.pixels},
                           {"gamutAreaPct", last_.gamutAreaPct},
                           {"lumaAreaPct", last_.lumaAreaPct},
                           {"reservedCodes", last_.reservedCodes},
                           {"lumaMinPct", lastStats_.lumaMinPct},
                           {"lumaMaxPct", lastStats_.lumaMaxPct}};
    }
    for (size_t k = 0; k < kLevelCheckKinds; ++k) {
        const State& s = states_[k];
        out[kindKey(k)] =
            json{{"active", s.active},
                 {"violatingFrames", total_.frames[k]},
                 {"lastViolationAgoSec", s.lastViolation < 0 ? json(nullptr) : json(now - s.lastViolation)}};
    }
    return out;
}

json LevelTracker::takeInterval() {
    json out = countersJson(interval_);
    out["active"] =
        json{{"gamut", states_[0].active}, {"luma", states_[1].active}, {"reserved", states_[2].active}};
    interval_ = Counters{};
    return out;
}

} // namespace st2110

#include "core/ScopeMonitor.h"

#include <algorithm>
#include <chrono>

namespace st2110 {

using nlohmann::json;

namespace {

constexpr std::pair<ScopeView, const char*> kViews[] = {
    {ScopeView::Luma, "luma"},           {ScopeView::YcbcrParade, "ycbcrParade"},
    {ScopeView::RgbParade, "rgbParade"}, {ScopeView::RgbOverlay, "rgbOverlay"},
    {ScopeView::Vector, "vector"},
};

double ppm(uint64_t count, uint64_t total) {
    return total == 0 ? 0.0 : static_cast<double>(count) * 1e6 / static_cast<double>(total);
}

} // namespace

const char* scopeViewName(ScopeView view) {
    for (const auto& [v, name] : kViews) {
        if (v == view) {
            return name;
        }
    }
    return "";
}

std::optional<ScopeView> parseScopeView(const std::string& text) {
    for (const auto& [v, name] : kViews) {
        if (text == name) {
            return v;
        }
    }
    return std::nullopt;
}

json scopeInfoJson(const ScopeSnapshot& s) {
    json images = json::array();
    size_t offset = 0;
    for (const auto& v : s.views) {
        images.push_back({{"view", scopeViewName(v.view)},
                          {"width", v.image.width},
                          {"height", v.image.height},
                          {"channels", v.image.channels},
                          {"offset", offset},
                          {"bytes", v.image.data.size()}});
        offset += v.image.data.size();
    }
    const LevelStats& l = s.levels;
    return json{
        {"sequence", s.sequence},
        {"frameWidth", s.frameWidth},
        {"frameHeight", s.frameHeight},
        {"line", s.line},
        {"gain", s.gain},
        {"matrix", colorimetryName(s.matrix)},
        {"matrixFallback", s.matrixFallback},
        {"colorimetry", colorimetryName(s.color.effectiveColorimetry())},
        {"colorimetryGiven", s.color.colorimetryGiven()},
        {"tcs", transferName(s.color.effectiveTransfer())},
        {"range", rangeName(s.color.effectiveRange())},
        {"images", images},
        {"levels",
         {{"pixels", l.pixels},
          {"lumaOutside", l.lumaOutside},
          {"chromaOutside", l.chromaOutside},
          {"rgbOutside", l.rgbOutside},
          {"reservedCodes", l.reservedCodes},
          {"gamutErrors", l.gamutErrors},
          {"lumaR103Errors", l.lumaR103Errors},
          {"lumaOutsidePpm", ppm(l.lumaOutside, l.pixels)},
          {"chromaOutsidePpm", ppm(l.chromaOutside, l.pixels)},
          {"rgbOutsidePpm", ppm(l.rgbOutside, l.pixels)},
          {"reservedCodesPpm", ppm(l.reservedCodes, l.pixels)},
          {"gamutErrorPpm", ppm(l.gamutErrors, l.pixels)},
          {"lumaR103ErrorPpm", ppm(l.lumaR103Errors, l.pixels)},
          {"lumaMinPct", l.lumaMinPct},
          {"lumaMaxPct", l.lumaMaxPct}}},
    };
}

void ScopeMonitor::request(double now, const ScopeSettings& settings) {
    std::lock_guard lock(mutex_);
    requestedAt_ = now;
    settings_ = settings;
    settings_.fps = std::clamp(settings_.fps, 0.2, kMaxFps);
    settings_.gain = settings_.gain == 5 ? 5 : 1;
    settings_.columns = std::clamp<uint32_t>(settings_.columns, 64, 4096);
    settings_.rows = std::clamp<uint32_t>(settings_.rows, 64, ScopeResult::kLevels);
    std::vector<ScopeView> unique;
    for (ScopeView v : settings_.views) {
        if (std::find(unique.begin(), unique.end(), v) == unique.end()) {
            unique.push_back(v);
        }
    }
    settings_.views = unique.empty() ? std::vector<ScopeView>{ScopeView::Luma} : unique;
}

ScopeSettings ScopeMonitor::settings() const {
    std::lock_guard lock(mutex_);
    return settings_;
}

bool ScopeMonitor::dueLocked(double now) const {
    if (claimed_ && now - claimedAt_ < kClaimTimeoutSec) {
        return false;
    }
    return now - requestedAt_ < kKeepAliveSec && now >= lastPut_ + 1.0 / settings_.fps - 1e-6;
}

bool ScopeMonitor::due(double now) const {
    std::lock_guard lock(mutex_);
    return dueLocked(now);
}

bool ScopeMonitor::claim(double now) {
    std::lock_guard lock(mutex_);
    if (!dueLocked(now)) {
        return false;
    }
    claimed_ = true;
    claimedAt_ = now;
    return true;
}

void ScopeMonitor::cancelClaim() {
    std::lock_guard lock(mutex_);
    claimed_ = false;
}

bool ScopeMonitor::process(const ScopeFrame& frame, const ColorInfo& color, double now, LevelStats* levels) {
    const ScopeSettings settings = this->settings();
    ScopeRequest request;
    request.components = 0;
    for (ScopeView v : settings.views) {
        request.components |= scopeComponents(v);
    }
    request.columns = settings.columns;
    request.line =
        settings.line >= 0 && static_cast<uint32_t>(settings.line) < frame.height ? settings.line : -1;
    request.vectorGain = settings.gain;
    ScopeResult result;
    if (!analyzeScope(frame, color, request, result)) {
        cancelClaim();
        return false;
    }
    if (levels != nullptr) {
        *levels = result.levels;
    }
    ScopeSnapshot s;
    for (ScopeView v : settings.views) {
        s.views.push_back({v, renderScope(result, v, settings.rows)});
    }
    s.levels = result.levels;
    s.color = color;
    s.matrix = result.matrix;
    s.matrixFallback = result.matrixFallback;
    s.frameWidth = frame.width;
    s.frameHeight = frame.height;
    s.line = request.line;
    s.gain = result.vectorGain;
    s.timeSec = now;
    {
        std::lock_guard lock(mutex_);
        s.sequence = ++sequence_;
        snapshot_ = std::move(s);
        claimed_ = false;
        const double interval = 1.0 / settings_.fps;
        lastPut_ = now - lastPut_ < 2 * interval ? lastPut_ + interval : now;
    }
    newResult_.notify_all();
    return true;
}

ScopeSnapshot ScopeMonitor::latest() const {
    std::lock_guard lock(mutex_);
    return snapshot_;
}

ScopeSnapshot ScopeMonitor::waitNewer(uint64_t afterSequence, double timeoutSec) const {
    std::unique_lock lock(mutex_);
    newResult_.wait_for(lock, std::chrono::duration<double>(timeoutSec),
                        [&] { return sequence_ > afterSequence; });
    return snapshot_;
}

} // namespace st2110

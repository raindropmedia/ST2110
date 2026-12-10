#include "core/FrameCheck.h"

#include <algorithm>
#include <cstring>
#include <string>

namespace st2110 {

bool FrameCheckGate::enter(bool hold) {
    std::lock_guard lock(mutex_);
    if (closed_ || (hold && maxHeld_ > 0 && held_ >= maxHeld_)) {
        return false;
    }
    ++running_;
    if (hold) {
        ++held_;
    }
    return true;
}

void FrameCheckGate::released() {
    std::lock_guard lock(mutex_);
    if (held_ > 0) {
        --held_;
    }
}

void FrameCheckGate::leave() {
    std::lock_guard lock(mutex_);
    if (running_ > 0) {
        --running_;
    }
    if (running_ == 0) {
        idle_.notify_all(); // unter der Sperre: drain() kehrt erst danach zurück
    }
}

void FrameCheckGate::close() {
    std::lock_guard lock(mutex_);
    closed_ = true;
}

void FrameCheckGate::drain() {
    std::unique_lock lock(mutex_);
    idle_.wait(lock, [this] { return running_ == 0; });
}

unsigned FrameCheckGate::running() const {
    std::lock_guard lock(mutex_);
    return running_;
}

unsigned FrameCheckGate::held() const {
    std::lock_guard lock(mutex_);
    return held_;
}

namespace {

// Ein im Aufrufer kopiertes Bild (copyInCaller).
struct Prepared {
    std::vector<uint8_t> buffer;
    ScopeFrame frame;
    bool ok = false;
};

// Ruft beim Verlassen des Bereichs eine Funktion auf (auch bei Ausnahmen).
struct OnExit {
    std::function<void()> fn;
    ~OnExit() {
        if (fn) {
            fn();
        }
    }
};

} // namespace

FrameCheckResult submitFrameCheck(LevelCheckPool& pool, const std::shared_ptr<FrameCheckGate>& gate,
                                  const std::shared_ptr<FlowMonitor>& monitor, double now,
                                  const ColorInfo& color, FrameCheckSource source) {
    ScopeMonitor& scopeMonitor = monitor->scope();
    if (!scopeMonitor.supported()) {
        return FrameCheckResult::NotNeeded;
    }
    const bool scope = scopeMonitor.claim(now);
    const bool level = monitor->levelCheckStart(now);
    if (!scope && !level) {
        return FrameCheckResult::NotNeeded;
    }
    const auto skipped = [&] {
        if (scope) {
            scopeMonitor.cancelClaim();
        }
        if (level) {
            monitor->levelCheckSkipped();
        }
        return FrameCheckResult::Skipped;
    };
    const bool hold = !source.copyInCaller;
    if (gate && !gate->enter(hold)) {
        return skipped();
    }
    const auto leaveGate = [&] {
        if (gate) {
            if (hold) {
                gate->released();
            }
            gate->leave();
        }
    };
    std::shared_ptr<Prepared> prepared;
    if (source.copyInCaller) {
        if (!pool.wouldAccept(monitor->id())) {
            leaveGate();
            return skipped();
        }
        prepared = std::make_shared<Prepared>();
        prepared->ok = source.copy(prepared->buffer, prepared->frame);
    }
    auto task = [monitor, gate, hold, prepared, scope, level, color, now, src = std::move(source)] {
        OnExit leave{[&] {
            if (gate) {
                gate->leave();
            }
        }};
        thread_local std::vector<uint8_t> local;
        ScopeFrame frame;
        bool ok = false;
        if (prepared) {
            frame = prepared->frame;
            ok = prepared->ok;
        } else {
            OnExit release{[&] {
                if (src.release) {
                    src.release();
                }
                if (gate && hold) {
                    gate->released();
                }
            }};
            ok = src.copy(local, frame);
        }
        LevelStats stats;
        bool counted = false;
        if (ok && scope) {
            counted = monitor->scope().process(frame, color, now, &stats);
        } else if (scope) {
            monitor->scope().cancelClaim();
        }
        if (level) {
            if (!counted && ok) {
                counted = countLevels(frame, color, stats);
            }
            if (counted) {
                monitor->addLevelCheck(stats, now);
            } else {
                monitor->levelCheckSkipped();
            }
        }
    };
    if (!pool.tryRun(monitor->id(), std::move(task))) {
        leaveGate();
        return skipped();
    }
    return FrameCheckResult::Submitted;
}

bool countLevels(const ScopeFrame& frame, const ColorInfo& color, LevelStats& stats) {
    ScopeRequest request;
    request.components = 0;
    ScopeResult result;
    if (!analyzeScope(frame, color, request, result)) {
        return false;
    }
    stats = result.levels;
    return true;
}

bool copyRfc4175Frame(const void* data, size_t bytes, uint32_t width, uint32_t height,
                      std::vector<uint8_t>& buffer, ScopeFrame& frame) {
    const size_t lineBytes = static_cast<size_t>(width / 2) * 5;
    if (data == nullptr || width < 2 || width % 2 != 0 || lineBytes == 0) {
        return false;
    }
    const auto lines = static_cast<uint32_t>(std::min<size_t>(bytes / lineBytes, height));
    if (lines == 0) {
        return false;
    }
    buffer.resize(lineBytes * lines);
    std::memcpy(buffer.data(), data, buffer.size());
    frame = ScopeFrame{};
    frame.layout = ScopeLayout::Rfc4175Ycbcr422_10;
    frame.width = width;
    frame.height = lines;
    frame.data = buffer.data();
    return true;
}

bool copyNdiFrame(const char* fourcc, const void* data, size_t stride, uint32_t width, uint32_t height,
                  std::vector<uint8_t>& buffer, ScopeFrame& frame) {
    const std::string f = fourcc != nullptr ? fourcc : "";
    ScopeLayout layout;
    size_t lineBytes = 0;
    if (f == "UYVY" || f == "UYVA") {
        layout = ScopeLayout::Uyvy8;
        lineBytes = static_cast<size_t>(width) * 2;
    } else if (f == "BGRA" || f == "BGRX") {
        layout = ScopeLayout::Bgra8;
        lineBytes = static_cast<size_t>(width) * 4;
    } else {
        return false;
    }
    if (data == nullptr || width == 0 || height == 0 || stride < lineBytes) {
        return false;
    }
    buffer.resize(lineBytes * height);
    const auto* src = static_cast<const uint8_t*>(data);
    if (stride == lineBytes) {
        std::memcpy(buffer.data(), src, buffer.size());
    } else {
        for (uint32_t row = 0; row < height; ++row) {
            std::memcpy(buffer.data() + row * lineBytes, src + row * stride, lineBytes);
        }
    }
    frame = ScopeFrame{};
    frame.layout = layout;
    frame.width = width;
    frame.height = height;
    frame.data = buffer.data();
    return true;
}

} // namespace st2110

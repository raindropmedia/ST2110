#include "ndi/NdiSource.h"

#ifndef ST2110_WITH_NDI

namespace st2110 {

struct NdiSystem::Impl {};

NdiSystem::NdiSystem() = default;
NdiSystem::~NdiSystem() = default;

bool NdiSystem::compiledIn() {
    return false;
}

std::unique_ptr<NdiSystem> NdiSystem::create(MonitorHub& hub, const std::string&, std::string& error) {
    error =
        "Das Programm wurde ohne NDI SDK gebaut (SDK 6 von ndi.video installieren, NDI_SDK_DIR setzen, neu "
        "konfigurieren; siehe README).";
    hub.setNdiSources({}, false, error);
    return nullptr;
}

bool NdiSystem::addReceiver(const std::shared_ptr<FlowMonitor>&, std::string& error) {
    error = "Das Programm wurde ohne NDI SDK gebaut.";
    return false;
}

void NdiSystem::removeReceiver(const std::string&) {}

std::unique_ptr<TxBackend::Session> NdiSystem::openSender(const FlowConfig&, std::string& error) {
    error = "Das Programm wurde ohne NDI SDK gebaut.";
    return nullptr;
}

} // namespace st2110

#else // ST2110_WITH_NDI

#include "core/FrameCheck.h"
#include "core/FrameRate.h"
#include "core/NetworkInfo.h"
#include "core/Preview.h"
#include "core/TestSignal.h"

#include <Processing.NDI.Lib.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>

namespace st2110 {

namespace {

int64_t wallClockNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

uint64_t readCounter(const std::string& path) {
    std::ifstream in(path);
    uint64_t v = 0;
    in >> v;
    return v;
}

// Byte-Zähler der Schnittstelle mit der Standardroute (Verwaltungsnetz)
bool interfaceBytes(const std::string& name, uint64_t& rx, uint64_t& tx) {
    if (name.empty()) {
        return false;
    }
    rx = readCounter("/sys/class/net/" + name + "/statistics/rx_bytes");
    tx = readCounter("/sys/class/net/" + name + "/statistics/tx_bytes");
    return true;
}

void fourccText(uint32_t fourcc, char out[5]) {
    for (int i = 0; i < 4; ++i) {
        out[i] = static_cast<char>((fourcc >> (8 * i)) & 0xFF);
    }
    out[4] = 0;
}

} // namespace

// --- Empfänger ---

namespace {

class Receiver {
  public:
    Receiver(std::shared_ptr<FlowMonitor> monitor, LevelCheckPool& pool)
        : monitor_(std::move(monitor)), pool_(pool) {}
    ~Receiver() { stop(); }

    bool start(std::string& error) {
        const auto& cfg = *monitor_->config().ndi;
        NDIlib_recv_create_v3_t create;
        create.source_to_connect_to.p_ndi_name = cfg.source.c_str();
        create.source_to_connect_to.p_url_address = cfg.url.empty() ? nullptr : cfg.url.c_str();
        create.color_format = NDIlib_recv_color_format_UYVY_BGRA; // immer 8 Bit, von der Vorschau lesbar
        create.bandwidth = NDIlib_recv_bandwidth_highest;
        create.allow_video_fields = false;
        create.p_ndi_recv_name = "st2110-monitor";
        recv_ = NDIlib_recv_create_v3(&create);
        if (recv_ == nullptr) {
            error = "NDIlib_recv_create_v3 fehlgeschlagen.";
            return false;
        }
        monitor_->setPreviewSupported(true);
        monitor_->scope().setSupported(true); // UYVY und BGRA liest der Kern (ADR 0013)
        interface_ = defaultRouteInterface();
        thread_ = std::thread([this] { run(); });
        return true;
    }

    void stop() {
        stopping_ = true;
        if (thread_.joinable()) {
            thread_.join();
        }
        if (recv_ != nullptr) {
            NDIlib_recv_destroy(recv_);
            recv_ = nullptr;
        }
    }

  private:
    void run() {
        using Clock = std::chrono::steady_clock;
        auto nextStats = Clock::now();
        uint32_t audioRate = 0;
        uint32_t audioChannels = 0;
        std::vector<float> interleaved;
        while (!stopping_) {
            NDIlib_video_frame_v2_t video;
            NDIlib_audio_frame_v3_t audio;
            NDIlib_metadata_frame_t metadata;
            const auto type = NDIlib_recv_capture_v3(recv_, &video, &audio, &metadata, 100);
            switch (type) {
            case NDIlib_frame_type_video: {
                NdiVideoReport report;
                report.width = static_cast<uint32_t>(video.xres);
                report.height = static_cast<uint32_t>(video.yres);
                fourccText(static_cast<uint32_t>(video.FourCC), report.fourcc);
                report.rateNumerator = static_cast<uint32_t>(video.frame_rate_N);
                report.rateDenominator =
                    static_cast<uint32_t>(video.frame_rate_D > 0 ? video.frame_rate_D : 1);
                report.interlaced = video.frame_format_type != NDIlib_frame_format_type_progressive;
                report.timecode = video.timecode;
                report.timestamp = video.timestamp == NDIlib_recv_timestamp_undefined ? 0 : video.timestamp;
                report.bytes =
                    static_cast<uint64_t>(video.line_stride_in_bytes) * static_cast<uint64_t>(video.yres);
                monitor_->onNdiVideo(report, wallClockNs());
                auto& preview = monitor_->videoPreview();
                if (preview.due(monitor_->clockNow())) {
                    const PreviewSettings settings = preview.settings();
                    PreviewImage image;
                    if (convertNdiToRgb(report.fourcc, video.p_data,
                                        static_cast<size_t>(video.line_stride_in_bytes), report.width,
                                        report.height, settings.maxWidth, image) &&
                        encodeJpeg(image, settings.quality)) {
                        image.rgb = {};
                        preview.put(std::move(image), monitor_->clockNow());
                    }
                }
                checkFrame(report, video);
                NDIlib_recv_free_video_v2(recv_, &video);
                break;
            }
            case NDIlib_frame_type_audio: {
                NdiAudioReport report;
                report.sampleRate = static_cast<uint32_t>(audio.sample_rate);
                report.channels = static_cast<uint32_t>(audio.no_channels);
                report.samples = static_cast<uint32_t>(audio.no_samples);
                report.timecode = audio.timecode;
                report.timestamp = audio.timestamp == NDIlib_recv_timestamp_undefined ? 0 : audio.timestamp;
                monitor_->onNdiAudio(report, wallClockNs());
                auto& preview = monitor_->audioPreview();
                if (preview.wanted(monitor_->clockNow()) && audio.FourCC == NDIlib_FourCC_audio_type_FLTP &&
                    audio.no_channels > 0 && audio.no_samples > 0) {
                    if (report.sampleRate != audioRate || report.channels != audioChannels) {
                        audioRate = report.sampleRate;
                        audioChannels = report.channels;
                        preview.configure(audioRate,
                                          static_cast<uint16_t>(std::min<uint32_t>(audioChannels, 64)));
                    }
                    const uint32_t channels = std::min<uint32_t>(audioChannels, 64);
                    interleaved.resize(static_cast<size_t>(report.samples) * channels);
                    for (uint32_t c = 0; c < channels; ++c) {
                        const auto* plane = reinterpret_cast<const float*>(
                            audio.p_data + static_cast<size_t>(c) * audio.channel_stride_in_bytes);
                        for (uint32_t i = 0; i < report.samples; ++i) {
                            interleaved[static_cast<size_t>(i) * channels + c] = plane[i];
                        }
                    }
                    preview.pushFloat(interleaved.data(), report.samples);
                }
                NDIlib_recv_free_audio_v3(recv_, &audio);
                break;
            }
            case NDIlib_frame_type_metadata:
                NDIlib_recv_free_metadata(recv_, &metadata);
                break;
            default:
                break; // Zeitüberschreitung, Statuswechsel, Fehler: die Zähler unten zeigen den Zustand
            }

            const auto now = Clock::now();
            if (now >= nextStats) {
                nextStats = now + std::chrono::seconds(1);
                NDIlib_recv_performance_t total;
                NDIlib_recv_performance_t dropped;
                NDIlib_recv_get_performance(recv_, &total, &dropped);
                NDIlib_recv_queue_t queue;
                NDIlib_recv_get_queue(recv_, &queue);
                NdiPerformance p;
                p.videoFrames = static_cast<uint64_t>(total.video_frames);
                p.videoDropped = static_cast<uint64_t>(dropped.video_frames);
                p.audioFrames = static_cast<uint64_t>(total.audio_frames);
                p.audioDropped = static_cast<uint64_t>(dropped.audio_frames);
                p.videoQueued = queue.video_frames;
                p.audioQueued = queue.audio_frames;
                p.connections = NDIlib_recv_get_no_connections(recv_);
                monitor_->onNdiPerformance(p);
                uint64_t rx = 0;
                uint64_t tx = 0;
                if (interfaceBytes(interface_, rx, tx)) {
                    monitor_->onNdiInterfaceBytes(rx, tx);
                }
            }
        }
    }

    // Messbild und Dauerprüfung (ADR 0013): Das SDK sagt nicht, ob ein Bild auf einem anderen Thread
    // freigegeben werden darf. Deshalb kopiert dieser Thread das Bild (nur wenn der Pool die Aufgabe
    // annimmt; 1080p UYVY rund 4 MB) und gibt es danach wie gewohnt selbst frei.
    void checkFrame(const NdiVideoReport& report, const NDIlib_video_frame_v2_t& video) {
        if (video.p_data == nullptr || video.line_stride_in_bytes <= 0) {
            return;
        }
        const bool bgra = std::strncmp(report.fourcc, "BGR", 3) == 0;
        FrameCheckSource source;
        source.copyInCaller = true;
        source.copy = [&](std::vector<uint8_t>& buffer, ScopeFrame& frame) {
            return copyNdiFrame(report.fourcc, video.p_data, static_cast<size_t>(video.line_stride_in_bytes),
                                report.width, report.height, buffer, frame);
        };
        submitFrameCheck(pool_, nullptr, monitor_, monitor_->clockNow(),
                         ndiColorInfo(report.width, report.height, bgra), std::move(source));
    }

    std::shared_ptr<FlowMonitor> monitor_;
    LevelCheckPool& pool_;
    NDIlib_recv_instance_t recv_ = nullptr;
    std::string interface_;
    std::atomic<bool> stopping_{false};
    std::thread thread_;
};

// --- Testsender ---

class SenderSession : public TxBackend::Session {
  public:
    explicit SenderSession(FlowConfig flow) : flow_(std::move(flow)) {}
    ~SenderSession() override {
        stopping_ = true;
        if (thread_.joinable()) {
            thread_.join();
        }
        if (send_ != nullptr) {
            NDIlib_send_destroy(send_);
        }
    }

    bool start(std::string& error) {
        const auto& n = *flow_.ndi;
        NDIlib_send_create_t create;
        create.p_ndi_name = n.source.c_str();
        create.p_groups = nullptr;
        create.clock_video = true; // das SDK taktet die Bilder auf die Bildrate
        create.clock_audio = false;
        send_ = NDIlib_send_create(&create);
        if (send_ == nullptr) {
            error = "NDIlib_send_create fehlgeschlagen (Name bereits vergeben?).";
            return false;
        }
        thread_ = std::thread([this] { run(); });
        return true;
    }

  private:
    void run() {
        const auto& n = *flow_.ndi;
        const auto& f = n.format;
        uint32_t rateN = 50;
        uint32_t rateD = 1;
        frameRateFraction(f.rate, rateN, rateD);
        PlanarPatternGenerator gen(f.width, f.height, false, 10);
        std::vector<uint16_t> y(gen.lumaSamples());
        std::vector<uint16_t> cb(gen.chromaSamples());
        std::vector<uint16_t> cr(gen.chromaSamples());
        std::vector<uint8_t> uyvy(static_cast<size_t>(f.width) * 2 * f.height);
        std::vector<float> tone;

        NDIlib_video_frame_v2_t video;
        video.xres = static_cast<int>(f.width);
        video.yres = static_cast<int>(f.height);
        video.FourCC = NDIlib_FourCC_video_type_UYVY;
        video.frame_rate_N = static_cast<int>(rateN);
        video.frame_rate_D = static_cast<int>(rateD);
        video.picture_aspect_ratio = static_cast<float>(f.width) / static_cast<float>(f.height);
        video.frame_format_type = NDIlib_frame_format_type_progressive;
        video.p_data = uyvy.data();
        video.line_stride_in_bytes = static_cast<int>(f.width * 2);

        NDIlib_audio_frame_v3_t audio;
        audio.sample_rate = static_cast<int>(n.audioSampleRate);
        audio.no_channels = static_cast<int>(n.audioChannels);
        audio.FourCC = NDIlib_FourCC_audio_type_FLTP;

        const double fps = static_cast<double>(rateN) / rateD;
        uint64_t frame = 0;
        uint64_t samplesSent = 0;
        while (!stopping_) {
            const double t = static_cast<double>(frame) / fps;
            gen.render(y.data(), cb.data(), cr.data(), t);
            planarToUyvy8(y.data(), cb.data(), cr.data(), f.width, f.height, 10, uyvy.data(),
                          static_cast<size_t>(f.width) * 2);
            const int64_t timecode =
                n.wallClockTimecode ? wallClockNs() / 100 : NDIlib_send_timecode_synthesize;
            video.timecode = timecode;
            NDIlib_send_send_video_v2(send_, &video); // blockiert bis zum nächsten Bildtakt (clock_video)

            // Ton: Abtastwerte bis zum Ende dieses Bildes (Rest der Division wird mitgeführt)
            const auto target =
                static_cast<uint64_t>(std::llround(static_cast<double>(frame + 1) * n.audioSampleRate / fps));
            const uint32_t samples = static_cast<uint32_t>(target - samplesSent);
            if (samples > 0) {
                tone.resize(static_cast<size_t>(samples) * n.audioChannels);
                renderTestToneFloatPlanar(tone.data(), samplesSent, samples, n.audioChannels,
                                          n.audioSampleRate);
                audio.no_samples = static_cast<int>(samples);
                audio.channel_stride_in_bytes = static_cast<int>(samples * sizeof(float));
                audio.p_data = reinterpret_cast<uint8_t*>(tone.data());
                audio.timecode = timecode;
                NDIlib_send_send_audio_v3(send_, &audio);
                samplesSent = target;
            }
            ++frame;
        }
    }

    FlowConfig flow_;
    NDIlib_send_instance_t send_ = nullptr;
    std::atomic<bool> stopping_{false};
    std::thread thread_;
};

} // namespace

struct NdiSystem::Impl {
    MonitorHub* hub = nullptr;
    NDIlib_find_instance_t find = nullptr;
    std::string extraIps;
    std::atomic<bool> stopping{false};
    std::thread findThread;
    std::mutex mutex;
    std::map<std::string, std::unique_ptr<Receiver>> receivers;

    void findLoop() {
        while (!stopping) {
            NDIlib_find_wait_for_sources(find, 1000);
            uint32_t count = 0;
            const NDIlib_source_t* sources = NDIlib_find_get_current_sources(find, &count);
            std::vector<MonitorHub::NdiSourceInfo> list;
            for (uint32_t i = 0; i < count; ++i) {
                MonitorHub::NdiSourceInfo info;
                info.name = sources[i].p_ndi_name != nullptr ? sources[i].p_ndi_name : "";
                info.url = sources[i].p_url_address != nullptr ? sources[i].p_url_address : "";
                list.push_back(std::move(info));
            }
            hub->setNdiSources(std::move(list), true);
        }
    }
};

NdiSystem::NdiSystem() : impl_(std::make_unique<Impl>()) {}

NdiSystem::~NdiSystem() {
    if (!impl_) {
        return;
    }
    impl_->stopping = true;
    if (impl_->findThread.joinable()) {
        impl_->findThread.join();
    }
    {
        std::lock_guard lock(impl_->mutex);
        impl_->receivers.clear();
    }
    if (impl_->find != nullptr) {
        NDIlib_find_destroy(impl_->find);
    }
    NDIlib_destroy();
}

bool NdiSystem::compiledIn() {
    return true;
}

std::unique_ptr<NdiSystem> NdiSystem::create(MonitorHub& hub, const std::string& extraIps,
                                             std::string& error) {
    if (!NDIlib_initialize()) {
        error =
            "NDIlib_initialize schlägt fehl (CPU ohne die nötigen Befehlssätze oder SDK nicht lauffähig).";
        hub.setNdiSources({}, false, error);
        return nullptr;
    }
    std::unique_ptr<NdiSystem> system(new NdiSystem());
    system->impl_->hub = &hub;
    system->impl_->extraIps = extraIps;
    NDIlib_find_create_t create;
    create.show_local_sources = true;
    create.p_groups = nullptr;
    create.p_extra_ips = extraIps.empty() ? nullptr : system->impl_->extraIps.c_str();
    system->impl_->find = NDIlib_find_create_v2(&create);
    if (system->impl_->find == nullptr) {
        error = "NDIlib_find_create_v2 fehlgeschlagen.";
        hub.setNdiSources({}, false, error);
        return nullptr; // NDIlib_destroy übernimmt das Zerstören der Instanz nicht; die Instanz ist leer
    }
    hub.setNdiSources({}, true, "Suche läuft");
    Impl* impl = system->impl_.get();
    impl->findThread = std::thread([impl] { impl->findLoop(); });
    return system;
}

bool NdiSystem::addReceiver(const std::shared_ptr<FlowMonitor>& monitor, std::string& error) {
    auto receiver = std::make_unique<Receiver>(monitor, impl_->hub->levelPool());
    if (!receiver->start(error)) {
        return false;
    }
    std::lock_guard lock(impl_->mutex);
    impl_->receivers[monitor->id()] = std::move(receiver);
    return true;
}

void NdiSystem::removeReceiver(const std::string& flowId) {
    std::unique_ptr<Receiver> victim;
    {
        std::lock_guard lock(impl_->mutex);
        auto it = impl_->receivers.find(flowId);
        if (it == impl_->receivers.end()) {
            return;
        }
        victim = std::move(it->second);
        impl_->receivers.erase(it);
    }
    victim.reset(); // stoppt den Thread außerhalb der Sperre
}

std::unique_ptr<TxBackend::Session> NdiSystem::openSender(const FlowConfig& flow, std::string& error) {
    auto session = std::make_unique<SenderSession>(flow);
    if (!session->start(error)) {
        return nullptr;
    }
    return session;
}

} // namespace st2110

#endif // ST2110_WITH_NDI

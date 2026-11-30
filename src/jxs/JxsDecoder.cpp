#include "jxs/JxsDecoder.h"

#include <SvtJpegxsDec.h>
#include <cstring>

namespace st2110 {

struct JxsDecoder::Impl {
    svt_jpeg_xs_decoder_api_t api{};
    svt_jpeg_xs_image_config_t config{};
    bool open = false;
    proxy_mode_t proxy = proxy_mode_full;
    uint32_t sourceWidth = 0;
    uint32_t sourceHeight = 0;
    uint32_t maxWidth = 0;

    void close() {
        if (open) {
            svt_jpeg_xs_decoder_close(&api);
            open = false;
        }
    }
    ~Impl() { close(); }
};

JxsDecoder::JxsDecoder() : impl_(std::make_unique<Impl>()) {}
JxsDecoder::~JxsDecoder() = default;

bool JxsDecoder::decode(const uint8_t* data, size_t size, uint32_t maxWidth, JxsPicture& out,
                        std::string& error) {
    auto& im = *impl_;
    // Größe und Format aus den Kopfdaten; ändern sie sich (oder die gewünschte Breite), neu aufbauen.
    svt_jpeg_xs_image_config_t probe{};
    uint32_t frameSize = 0;
    if (svt_jpeg_xs_decoder_get_single_frame_size_with_proxy(data, size, &probe, &frameSize, 1,
                                                             proxy_mode_full) != SvtJxsErrorNone) {
        error = "Codestream-Kopf nicht lesbar.";
        return false;
    }
    if (!im.open || probe.width != im.sourceWidth || probe.height != im.sourceHeight ||
        maxWidth != im.maxWidth) {
        im.close();
        proxy_mode_t proxy = proxy_mode_full;
        if (maxWidth > 0 && static_cast<uint64_t>(maxWidth) * 4 <= probe.width) {
            proxy = proxy_mode_quarter;
        } else if (maxWidth > 0 && static_cast<uint64_t>(maxWidth) * 2 <= probe.width) {
            proxy = proxy_mode_half;
        }
        for (;;) {
            im.api = svt_jpeg_xs_decoder_api_t{};
            im.api.verbose = 0;
            im.api.threads_num = 0;
            im.api.packetization_mode = 0;
            im.api.use_cpu_flags = CPU_FLAGS_ALL;
            im.api.proxy_mode = proxy;
            const auto rc = svt_jpeg_xs_decoder_init(SVT_JPEGXS_API_VER_MAJOR, SVT_JPEGXS_API_VER_MINOR,
                                                     &im.api, data, size, &im.config);
            if (rc == SvtJxsErrorNone) {
                break;
            }
            if (proxy != proxy_mode_full) { // Stream erlaubt die Verkleinerung nicht: volle Auflösung
                proxy = static_cast<proxy_mode_t>(proxy - 1);
                continue;
            }
            error = "Decoder lässt sich nicht initialisieren (Code " +
                    std::to_string(static_cast<int32_t>(rc)) + ").";
            return false;
        }
        im.open = true;
        im.proxy = proxy;
        im.sourceWidth = probe.width;
        im.sourceHeight = probe.height;
        im.maxWidth = maxWidth;
    }

    const auto& c = im.config;
    JxsPicture::Format format;
    if (c.format == COLOUR_FORMAT_PLANAR_YUV422 && c.components_num == 3) {
        format = JxsPicture::Format::Yuv422;
    } else if (c.format == COLOUR_FORMAT_PLANAR_YUV444 && c.components_num == 3) {
        format = JxsPicture::Format::Yuv444;
    } else if (c.format == COLOUR_FORMAT_PLANAR_RGB && c.components_num == 3) {
        format = JxsPicture::Format::Rgb;
    } else {
        error = "Dieses Format (Abtastung bzw. Komponentenzahl) lässt sich nicht darstellen.";
        return false;
    }
    const size_t bytesPerSample = c.bit_depth > 8 ? 2 : 1;
    std::vector<uint8_t> buffer[3];
    svt_jpeg_xs_frame_t in{};
    for (int i = 0; i < 3; ++i) {
        buffer[i].assign(static_cast<size_t>(c.components[i].width) * c.components[i].height * bytesPerSample,
                         0);
        in.image.data_yuv[i] = buffer[i].data();
        in.image.stride[i] = c.components[i].width;
        in.image.alloc_size[i] = static_cast<uint32_t>(buffer[i].size());
    }
    in.bitstream.buffer = const_cast<uint8_t*>(data);
    in.bitstream.used_size = static_cast<uint32_t>(size);
    in.bitstream.allocation_size = static_cast<uint32_t>(size);
    if (svt_jpeg_xs_decoder_send_frame(&im.api, &in, 1) != SvtJxsErrorNone) {
        error = "svt_jpeg_xs_decoder_send_frame fehlgeschlagen.";
        im.close(); // Zustand unklar: beim nächsten Bild neu aufbauen
        return false;
    }
    svt_jpeg_xs_frame_t res{};
    const auto rc = svt_jpeg_xs_decoder_get_frame(&im.api, &res, 1);
    if (rc != SvtJxsErrorNone) {
        error = "Bild nicht dekodierbar (Code " + std::to_string(static_cast<int32_t>(rc)) + ").";
        if (rc == SvtJxsErrorDecoderConfigChange) {
            im.close();
        }
        return false;
    }
    out.format = format;
    out.width = c.width;
    out.height = c.height;
    out.depth = c.bit_depth;
    for (int i = 0; i < 3; ++i) {
        const size_t n = static_cast<size_t>(c.components[i].width) * c.components[i].height;
        out.plane[i].resize(n);
        if (bytesPerSample == 2) {
            std::memcpy(out.plane[i].data(), buffer[i].data(), n * 2);
        } else {
            for (size_t k = 0; k < n; ++k) {
                out.plane[i][k] = buffer[i][k];
            }
        }
    }
    return true;
}

} // namespace st2110

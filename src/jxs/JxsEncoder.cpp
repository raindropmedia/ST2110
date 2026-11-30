#include "jxs/JxsEncoder.h"

#include <SvtJpegxsEnc.h>
#include <cstring>

namespace st2110 {

struct JxsEncoder::Impl {
    svt_jpeg_xs_encoder_api_t api{};
    uint32_t width = 0;
    uint32_t height = 0;
    bool open = false;
    ~Impl() {
        if (open) {
            svt_jpeg_xs_encoder_close(&api);
        }
    }
};

JxsEncoder::~JxsEncoder() = default;

std::unique_ptr<JxsEncoder> JxsEncoder::create(const JxsEncoderConfig& c, std::string& error) {
    std::unique_ptr<JxsEncoder> enc(new JxsEncoder());
    enc->impl_ = std::make_unique<Impl>();
    auto& api = enc->impl_->api;
    if (svt_jpeg_xs_encoder_load_default_parameters(SVT_JPEGXS_API_VER_MAJOR, SVT_JPEGXS_API_VER_MINOR,
                                                    &api) != SvtJxsErrorNone) {
        error = "SVT-JPEG-XS: Standardwerte nicht ladbar (Version der Bibliothek passt nicht).";
        return nullptr;
    }
    api.source_width = c.width;
    api.source_height = c.height;
    api.input_bit_depth = static_cast<uint8_t>(c.depth);
    api.colour_format = COLOUR_FORMAT_PLANAR_YUV422;
    api.bpp_numerator = c.bppNumerator;
    api.bpp_denominator = c.bppDenominator;
    api.fps_numerator = c.fpsNumerator;
    api.fps_denominator = c.fpsDenominator;
    api.threads_num = c.threads;
    api.slice_packetization_mode = 0; // Codestream-Paketierung (MTL: K = 0)
    api.verbose = 0;

    svt_jpeg_xs_image_config_t image{};
    uint32_t bytesPerFrame = 0;
    if (svt_jpeg_xs_encoder_get_image_config(SVT_JPEGXS_API_VER_MAJOR, SVT_JPEGXS_API_VER_MINOR, &api, &image,
                                             &bytesPerFrame) != SvtJxsErrorNone ||
        bytesPerFrame == 0) {
        error = "SVT-JPEG-XS lehnt die Konfiguration ab (Größe, Tiefe oder Bitrate).";
        return nullptr;
    }
    const auto rc = svt_jpeg_xs_encoder_init(SVT_JPEGXS_API_VER_MAJOR, SVT_JPEGXS_API_VER_MINOR, &api);
    if (rc != SvtJxsErrorNone) {
        error = "svt_jpeg_xs_encoder_init fehlgeschlagen (Code " + std::to_string(static_cast<int32_t>(rc)) +
                ").";
        return nullptr;
    }
    enc->impl_->open = true;
    enc->impl_->width = c.width;
    enc->impl_->height = c.height;
    enc->maxBytes_ = bytesPerFrame;
    return enc;
}

bool JxsEncoder::encode(const uint16_t* y, const uint16_t* cb, const uint16_t* cr, uint8_t* out,
                        size_t capacity, size_t& codestreamBytes, std::string& error) {
    auto& im = *impl_;
    if (capacity < maxBytes_) {
        error = "Ausgabepuffer zu klein für den Encoder.";
        return false;
    }
    svt_jpeg_xs_frame_t in{};
    const uint32_t cw = im.width / 2;
    in.image.data_yuv[0] = const_cast<uint16_t*>(y);
    in.image.data_yuv[1] = const_cast<uint16_t*>(cb);
    in.image.data_yuv[2] = const_cast<uint16_t*>(cr);
    in.image.stride[0] = im.width;
    in.image.stride[1] = cw;
    in.image.stride[2] = cw;
    in.image.alloc_size[0] = im.width * im.height * 2;
    in.image.alloc_size[1] = cw * im.height * 2;
    in.image.alloc_size[2] = cw * im.height * 2;
    in.bitstream.buffer = out;
    in.bitstream.allocation_size = static_cast<uint32_t>(capacity);
    in.bitstream.used_size = 0;
    if (svt_jpeg_xs_encoder_send_picture(&im.api, &in, 1) != SvtJxsErrorNone) {
        error = "svt_jpeg_xs_encoder_send_picture fehlgeschlagen.";
        return false;
    }
    svt_jpeg_xs_frame_t res{};
    const auto rc = svt_jpeg_xs_encoder_get_packet(&im.api, &res, 1);
    if (rc != SvtJxsErrorNone) {
        error = "svt_jpeg_xs_encoder_get_packet fehlgeschlagen (Code " +
                std::to_string(static_cast<int32_t>(rc)) + ").";
        return false;
    }
    // Der Encoder kann den Zeiger ändern (Pufferverwaltung): Inhalt in unseren Puffer holen.
    if (res.bitstream.buffer != out && res.bitstream.used_size <= capacity) {
        std::memcpy(out, res.bitstream.buffer, res.bitstream.used_size);
    }
    codestreamBytes = res.bitstream.used_size;
    return codestreamBytes > 0;
}

} // namespace st2110

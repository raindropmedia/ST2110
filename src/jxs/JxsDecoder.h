#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace st2110 {

// Dekodierter JPEG-XS-Codestream als planare 16-Bit-Ebenen (Wert in den unteren Bits, auch bei 8 Bit).
struct JxsPicture {
    enum class Format { Yuv422, Yuv444, Rgb };
    Format format = Format::Yuv422;
    uint32_t width = 0; // Luma bzw. alle Ebenen bei 4:4:4 und RGB (nach Proxy-Verkleinerung)
    uint32_t height = 0;
    int depth = 10;
    std::vector<uint16_t> plane[3]; // Y/Cb/Cr bzw. R/G/B; Cb und Cr bei 4:2:2 mit width/2 Spalten
    uint32_t chromaWidth() const { return format == Format::Yuv422 ? width / 2 : width; }
};

// Dünner Rahmen um den SVT-JPEG-XS-Decoder (nur gebaut, wenn pkg-config SvtJpegxs gefunden wird); dient der
// Vorschau. Nicht threadsicher: ein Decoder je Flow bzw. Arbeitsthread.
class JxsDecoder {
  public:
    JxsDecoder();
    ~JxsDecoder();
    JxsDecoder(const JxsDecoder&) = delete;
    JxsDecoder& operator=(const JxsDecoder&) = delete;

    // Dekodiert einen vollständigen Codestream (SOC … EOC). maxWidth: gewünschte Breite der Vorschau; der
    // Decoder liefert bei passendem Stream auch die halbe oder viertel Auflösung (schneller). Der Decoder
    // wird bei geänderter Größe oder geändertem Format neu aufgebaut.
    bool decode(const uint8_t* codestream, size_t size, uint32_t maxWidth, JxsPicture& out,
                std::string& error);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace st2110

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace st2110 {

// Dünner Rahmen um den SVT-JPEG-XS-Encoder (nur gebaut, wenn pkg-config SvtJpegxs findet,
// ST2110_WITH_SVT_JPEGXS). Der Testsender kodiert damit das Testbild (planar YCbCr 4:2:2, 16-Bit-Wörter) zu
// einem Codestream, den MTL (st22_tx, Codestream-Paketierung) in RTP-Pakete nach RFC 9134 zerlegt.
struct JxsEncoderConfig {
    uint32_t width = 1920;
    uint32_t height = 1080; // Höhe des kodierten Bildes (bei Zeilensprung eines Halbbildes)
    int depth = 10;         // 8, 10 oder 12
    uint32_t bppNumerator = 3;
    uint32_t bppDenominator = 1;
    uint32_t fpsNumerator = 25; // Bildrate bzw. Halbbildrate; nur zur Bestimmung des Levels
    uint32_t fpsDenominator = 1;
    unsigned threads = 0; // 0 = Encoder wählt
};

class JxsEncoder {
  public:
    ~JxsEncoder();
    JxsEncoder(const JxsEncoder&) = delete;
    JxsEncoder& operator=(const JxsEncoder&) = delete;

    // Liefert nullptr und eine Meldung, wenn der Encoder die Konfiguration ablehnt.
    static std::unique_ptr<JxsEncoder> create(const JxsEncoderConfig& config, std::string& error);

    // Obergrenze der Codestream-Größe (Puffer für encode()).
    size_t maxCodestreamBytes() const { return maxBytes_; }

    // Kodiert ein Bild (Ebenen mit Zeilenabstand = Breite der Ebene) in out (mindestens
    // maxCodestreamBytes()). Blockiert, bis der Codestream fertig ist. Liefert false bei Fehlern.
    bool encode(const uint16_t* y, const uint16_t* cb, const uint16_t* cr, uint8_t* out, size_t capacity,
                size_t& codestreamBytes, std::string& error);

  private:
    JxsEncoder() = default;
    struct Impl;
    std::unique_ptr<Impl> impl_;
    size_t maxBytes_ = 0;
};

} // namespace st2110

#pragma once

#include <optional>
#include <string>

namespace st2110 {

// Farbraum nach ST 2110-20 (SDP-Parameter colorimetry): BT601, BT709, BT2020, BT2100, ST2065-1, ST2065-3,
// UNSPECIFIED, XYZ, ALPHA.
enum class Colorimetry { Bt601, Bt709, Bt2020, Bt2100, St2065_1, St2065_3, Unspecified, Xyz, Alpha };

// Übertragungskennlinie nach ST 2110-20 (SDP-Parameter TCS).
enum class TransferCharacteristic {
    Sdr,
    Pq,
    Hlg,
    Linear,
    Bt2100LinPq,
    Bt2100LinHlg,
    St2065_1,
    St428_1,
    Density,
    St2115LogS3,
    Unspecified
};

// Wertebereich nach ST 2110-20 (SDP-Parameter RANGE): begrenzt, voll mit geschützten Werten, voll.
enum class SignalRange { Narrow, FullProtect, Full };

// Schreibweise wie im SDP ("BT709", "ST2065-1", "PQ", "NARROW" …).
const char* colorimetryName(Colorimetry c);
const char* transferName(TransferCharacteristic t);
const char* rangeName(SignalRange r);

// Liest die SDP-Schreibweise ohne Beachtung der Groß-/Kleinschreibung; unbekannte Werte ergeben nichts.
std::optional<Colorimetry> parseColorimetry(const std::string& text);
std::optional<TransferCharacteristic> parseTransfer(const std::string& text);
std::optional<SignalRange> parseRange(const std::string& text);

// Farbangaben eines Videoflows, wie sie im SDP stehen (leer = nicht angegeben). ST 2110-20 schreibt
// colorimetry vor; fehlen TCS oder RANGE, gelten SDR bzw. NARROW. Fehlt colorimetry, nimmt der Messplatz
// BT.709 an und kennzeichnet das als Annahme (colorimetryGiven).
struct ColorInfo {
    std::optional<Colorimetry> colorimetry;
    std::optional<TransferCharacteristic> transfer;
    std::optional<SignalRange> range;

    Colorimetry effectiveColorimetry() const { return colorimetry.value_or(Colorimetry::Bt709); }
    TransferCharacteristic effectiveTransfer() const {
        return transfer.value_or(TransferCharacteristic::Sdr);
    }
    SignalRange effectiveRange() const { return range.value_or(SignalRange::Narrow); }
    bool colorimetryGiven() const { return colorimetry.has_value(); }

    // "BT709 SDR NARROW" aus den geltenden Werten.
    std::string name() const;

    bool operator==(const ColorInfo& o) const {
        return colorimetry == o.colorimetry && transfer == o.transfer && range == o.range;
    }
    bool operator!=(const ColorInfo& o) const { return !(*this == o); }
};

} // namespace st2110

#include "core/Colorimetry.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <utility>

namespace st2110 {

namespace {

std::string upper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::toupper(c); });
    return s;
}

constexpr std::array<std::pair<Colorimetry, const char*>, 9> kColorimetry{{
    {Colorimetry::Bt601, "BT601"},
    {Colorimetry::Bt709, "BT709"},
    {Colorimetry::Bt2020, "BT2020"},
    {Colorimetry::Bt2100, "BT2100"},
    {Colorimetry::St2065_1, "ST2065-1"},
    {Colorimetry::St2065_3, "ST2065-3"},
    {Colorimetry::Unspecified, "UNSPECIFIED"},
    {Colorimetry::Xyz, "XYZ"},
    {Colorimetry::Alpha, "ALPHA"},
}};

constexpr std::array<std::pair<TransferCharacteristic, const char*>, 11> kTransfer{{
    {TransferCharacteristic::Sdr, "SDR"},
    {TransferCharacteristic::Pq, "PQ"},
    {TransferCharacteristic::Hlg, "HLG"},
    {TransferCharacteristic::Linear, "LINEAR"},
    {TransferCharacteristic::Bt2100LinPq, "BT2100LINPQ"},
    {TransferCharacteristic::Bt2100LinHlg, "BT2100LINHLG"},
    {TransferCharacteristic::St2065_1, "ST2065-1"},
    {TransferCharacteristic::St428_1, "ST428-1"},
    {TransferCharacteristic::Density, "DENSITY"},
    {TransferCharacteristic::St2115LogS3, "ST2115LOGS3"},
    {TransferCharacteristic::Unspecified, "UNSPECIFIED"},
}};

constexpr std::array<std::pair<SignalRange, const char*>, 3> kRange{{
    {SignalRange::Narrow, "NARROW"},
    {SignalRange::FullProtect, "FULLPROTECT"},
    {SignalRange::Full, "FULL"},
}};

template <typename T, size_t N>
const char* nameOf(const std::array<std::pair<T, const char*>, N>& table, T value) {
    for (const auto& [v, name] : table) {
        if (v == value) {
            return name;
        }
    }
    return "";
}

template <typename T, size_t N>
std::optional<T> parseOf(const std::array<std::pair<T, const char*>, N>& table, const std::string& text) {
    const std::string u = upper(text);
    for (const auto& [v, name] : table) {
        if (u == name) {
            return v;
        }
    }
    return std::nullopt;
}

} // namespace

const char* colorimetryName(Colorimetry c) {
    return nameOf(kColorimetry, c);
}

const char* transferName(TransferCharacteristic t) {
    return nameOf(kTransfer, t);
}

const char* rangeName(SignalRange r) {
    return nameOf(kRange, r);
}

std::optional<Colorimetry> parseColorimetry(const std::string& text) {
    return parseOf(kColorimetry, text);
}

std::optional<TransferCharacteristic> parseTransfer(const std::string& text) {
    return parseOf(kTransfer, text);
}

std::optional<SignalRange> parseRange(const std::string& text) {
    return parseOf(kRange, text);
}

std::string ColorInfo::name() const {
    return std::string(colorimetryName(effectiveColorimetry())) + " " + transferName(effectiveTransfer()) +
           " " + rangeName(effectiveRange());
}

} // namespace st2110

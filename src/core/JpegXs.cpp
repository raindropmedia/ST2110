#include "core/JpegXs.h"

namespace st2110 {

namespace {

uint16_t be16(const uint8_t* p) {
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}
uint32_t be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

constexpr uint16_t kSoc = 0xFF10;
constexpr uint16_t kEoc = 0xFF11;
constexpr uint16_t kPih = 0xFF12;
constexpr uint16_t kCdt = 0xFF13;
constexpr uint16_t kSlh = 0xFF20;
constexpr uint16_t kCap = 0xFF50;
constexpr size_t kPihBytes = 26; // Lpih = 26 (Längenfeld eingeschlossen)

void put16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(static_cast<uint8_t>(x >> 8));
    v.push_back(static_cast<uint8_t>(x));
}
void put32(std::vector<uint8_t>& v, uint32_t x) {
    for (int i = 3; i >= 0; --i) {
        v.push_back(static_cast<uint8_t>(x >> (8 * i)));
    }
}

} // namespace

bool parseJxsPacket(const uint8_t* rtp, size_t size, JxsPacket& out) {
    if (size < 16) {
        return false;
    }
    out.version = rtp[0] >> 6;
    out.padding = ((rtp[0] >> 5) & 1) != 0;
    out.extension = ((rtp[0] >> 4) & 1) != 0;
    out.csrcCount = rtp[0] & 0x0F;
    out.marker = (rtp[1] & 0x80) != 0;
    out.payloadType = rtp[1] & 0x7F;
    out.sequence = be16(rtp + 2);
    out.timestamp = be32(rtp + 4);
    out.ssrc = be32(rtp + 8);
    const size_t offset = 12 + static_cast<size_t>(out.csrcCount) * 4;
    if (size < offset + 4) {
        return false;
    }
    const uint8_t* h = rtp + offset;
    out.header.sequential = (h[0] & 0x80) != 0;
    out.header.sliceMode = (h[0] & 0x40) != 0;
    out.header.last = (h[0] & 0x20) != 0;
    out.header.interlace = static_cast<uint8_t>((h[0] >> 3) & 0x3);
    out.header.frameCounter = static_cast<uint8_t>(((h[0] & 0x7) << 2) | (h[1] >> 6));
    out.header.sepCounter = static_cast<uint16_t>(((h[1] & 0x3F) << 5) | (h[2] >> 3));
    out.header.packetCounter = static_cast<uint16_t>(((h[2] & 0x7) << 8) | h[3]);
    out.payload = h + 4;
    out.payloadBytes = size - offset - 4;
    return true;
}

std::optional<JxsCodestreamInfo> parseJxsCodestreamHeader(const uint8_t* data, size_t size) {
    if (size < 2 || be16(data) != kSoc) {
        return std::nullopt;
    }
    JxsCodestreamInfo info;
    bool havePih = false;
    size_t pos = 2;
    while (pos + 4 <= size) {
        const uint16_t marker = be16(data + pos);
        if (marker == kSlh || marker == kEoc || (marker & 0xFF00) != 0xFF00) {
            break;
        }
        const uint16_t length = be16(data + pos + 2); // Längenfeld eingeschlossen, Markerkennung nicht
        if (length < 2 || pos + 2 + length > size) {
            if (marker == kPih && size >= pos + 2 + kPihBytes && !havePih) {
                // PIH ist vollständig, nur das Folgende fehlt
            } else {
                break;
            }
        }
        const uint8_t* body = data + pos + 4;
        if (marker == kPih && length == kPihBytes && pos + 2 + kPihBytes <= size) {
            info.codestreamBytes = be32(body);
            info.ppih = be16(body + 4);
            info.plev = be16(body + 6);
            info.width = be16(body + 8);
            info.height = be16(body + 10);
            // Cw (body + 12) unbenutzt
            info.sliceHeightPrecincts = be16(body + 14);
            info.components = body[16];
            // Ng (17), Ss (18) unbenutzt
            info.bw = body[19];
            info.fq = body[20] >> 4;
            info.cpih = body[21] & 0x0F;
            info.nlx = body[22] >> 4;
            info.nly = body[22] & 0x0F;
            info.longHeader = (body[23] & 0x80) != 0;
            info.rawMode = (body[23] & 0x40) != 0;
            havePih = true;
        } else if (marker == kCdt && havePih && length >= 2u + 2u * info.components && info.components <= 4) {
            for (uint8_t c = 0; c < info.components; ++c) {
                const uint8_t bc = body[2 * c];
                const uint8_t sxy = body[2 * c + 1];
                if (c == 0) {
                    info.bitDepth = bc;
                }
                info.sx[c] = sxy >> 4;
                info.sy[c] = sxy & 0x0F;
            }
            info.hasComponentTable = true;
        } else if (marker == kCap) {
            // Fähigkeiten: nichts auszuwerten
        }
        if (length < 2) {
            break;
        }
        pos += 2 + length;
    }
    if (!havePih) {
        return std::nullopt;
    }
    return info;
}

std::string jxsProfileName(uint16_t ppih) {
    switch (ppih) {
    case 0x0000:
        return "Unrestricted";
    case 0x1500:
        return "Light 422.10";
    case 0x1A00:
        return "Light 444.12";
    case 0x2500:
        return "Light-Subline 422.10";
    case 0x3240:
        return "Main 420.12";
    case 0x3540:
        return "Main 422.10";
    case 0x3A40:
        return "Main 444.12";
    case 0x3E40:
        return "Main 4444.12";
    case 0x4240:
        return "High 420.12";
    case 0x4A40:
        return "High 444.12";
    case 0x4A44:
        return "CHigh 444.12";
    case 0x4E40:
        return "High 4444.12";
    case 0x6EC0:
        return "MLS.12";
    default:
        return {};
    }
}

std::string jxsLevelName(uint16_t plev) {
    switch (plev >> 10) {
    case 0x00:
        return "Unrestricted";
    case 0x01:
        return "1k-1";
    case 0x04:
        return "2k-1";
    case 0x08:
        return "4k-1";
    case 0x09:
        return "4k-2";
    case 0x0A:
        return "4k-3";
    case 0x0B:
        return "5k-1";
    case 0x0C:
        return "8k-1";
    case 0x0D:
        return "8k-2";
    case 0x0E:
        return "8k-3";
    case 0x10:
        return "10k-1";
    default:
        return {};
    }
}

std::string jxsSublevelName(uint16_t plev) {
    switch (plev & 0x03FF) {
    case 0x00:
        return "Sublevel Unrestricted";
    case 0x80:
        return "Sublevel Full";
    case 0x10:
        return "Sublev12bpp";
    case 0x0C:
        return "Sublev9bpp";
    case 0x08:
        return "Sublev6bpp";
    case 0x06:
        return "Sublev4bpp";
    case 0x04:
        return "Sublev3bpp";
    case 0x03:
        return "Sublev2bpp";
    default:
        return {};
    }
}

std::string jxsSamplingName(const JxsCodestreamInfo& i) {
    if (!i.hasComponentTable) {
        return {};
    }
    auto equalTo = [&](uint8_t c, uint8_t sx, uint8_t sy) { return i.sx[c] == sx && i.sy[c] == sy; };
    switch (i.components) {
    case 1:
        return "Graustufen";
    case 3:
        if (equalTo(1, 1, 1) && equalTo(2, 1, 1)) {
            return i.cpih == 1 ? "RGB" : "4:4:4 (YCbCr oder RGB)";
        }
        if (equalTo(1, 2, 1) && equalTo(2, 2, 1)) {
            return "YCbCr 4:2:2";
        }
        if (equalTo(1, 2, 2) && equalTo(2, 2, 2)) {
            return "YCbCr 4:2:0";
        }
        return "3 Komponenten";
    case 4:
        if (equalTo(1, 1, 1) && equalTo(2, 1, 1) && equalTo(3, 1, 1)) {
            return i.cpih == 1 ? "RGBA" : "4:4:4:4";
        }
        if (equalTo(1, 2, 1) && equalTo(2, 2, 1) && equalTo(3, 1, 1)) {
            return "YCbCr 4:2:2 mit Alpha";
        }
        return "4 Komponenten";
    default:
        return std::to_string(i.components) + " Komponenten";
    }
}

std::vector<uint8_t> buildJxsCodestreamHeader(const JxsCodestreamInfo& i) {
    std::vector<uint8_t> v;
    put16(v, kSoc);
    // CAP ohne Fähigkeitsbits: Lcap = 2
    put16(v, kCap);
    put16(v, 2);
    put16(v, kPih);
    put16(v, static_cast<uint16_t>(kPihBytes));
    put32(v, i.codestreamBytes);
    put16(v, i.ppih);
    put16(v, i.plev);
    put16(v, i.width);
    put16(v, i.height);
    put16(v, 0); // Cw
    put16(v, i.sliceHeightPrecincts ? i.sliceHeightPrecincts : 1);
    v.push_back(i.components);
    v.push_back(4); // Ng
    v.push_back(8); // Ss
    v.push_back(i.bw ? i.bw : 20);
    v.push_back(static_cast<uint8_t>((i.fq << 4) | 4)); // Fq | Br
    v.push_back(static_cast<uint8_t>(i.cpih & 0x0F));   // Fslc | Ppoc | Cpih
    v.push_back(static_cast<uint8_t>((i.nlx << 4) | (i.nly & 0x0F)));
    v.push_back(
        static_cast<uint8_t>(((i.longHeader ? 2 : 0) | (i.rawMode ? 1 : 0)) << 6)); // Lh Rl | Qpih Fs Rm = 0
    put16(v, kCdt);
    put16(v, static_cast<uint16_t>(2 + 2 * i.components));
    for (uint8_t c = 0; c < i.components; ++c) {
        v.push_back(i.bitDepth);
        v.push_back(static_cast<uint8_t>(((i.sx[c] ? i.sx[c] : 1) << 4) | (i.sy[c] ? i.sy[c] : 1)));
    }
    return v;
}

} // namespace st2110

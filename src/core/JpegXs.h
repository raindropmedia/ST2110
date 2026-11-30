#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace st2110 {

// Nutzdaten-Kopf nach RFC 9134 (RTP-Format für JPEG XS, ST 2110-22), 4 Byte hinter dem RTP-Header:
//   T(1) K(1) L(1) I(2) F-Zähler(5) | SEP-Zähler(11) | P-Zähler(11)
struct JxsPacketHeader {
    bool sequential = false; // T: 1 = Pakete in Reihenfolge der Codestream-Daten
    bool sliceMode = false;  // K: 0 = Codestream-Paketierung, 1 = Slice-Paketierung
    bool last = false;       // L: letztes Paket der Paketierungseinheit
    uint8_t interlace = 0;   // I: 0 progressiv, 2 erstes Halbbild, 3 zweites Halbbild, 1 ungültig
    uint8_t frameCounter = 0;
    uint16_t sepCounter = 0;
    uint16_t packetCounter = 0;
};

// RTP-Kopfdaten und Nutzdaten-Kopf eines Pakets (ab dem RTP-Header). false, wenn das Paket zu kurz ist.
struct JxsPacket {
    uint8_t version = 0;
    bool padding = false;
    bool extension = false;
    uint8_t csrcCount = 0;
    bool marker = false;
    uint8_t payloadType = 0;
    uint16_t sequence = 0;
    uint32_t timestamp = 0;
    uint32_t ssrc = 0;
    JxsPacketHeader header;
    const uint8_t* payload = nullptr; // hinter dem 4-Byte-Kopf
    size_t payloadBytes = 0;
};
bool parseJxsPacket(const uint8_t* rtp, size_t size, JxsPacket& out);

// Angaben aus dem Kopf des JPEG-XS-Codestreams (ISO/IEC 21122-1: SOC, CAP, PIH, CDT).
struct JxsCodestreamInfo {
    uint16_t ppih = 0; // Profil
    uint16_t plev = 0; // Level und Sublevel
    uint16_t width = 0;
    uint16_t height = 0;
    uint8_t components = 0;
    uint8_t bitDepth = 0;         // Bc der ersten Komponente (0, wenn die CDT fehlt)
    uint8_t sx[4] = {0, 0, 0, 0}; // Unterabtastung je Komponente
    uint8_t sy[4] = {0, 0, 0, 0};
    uint8_t cpih = 0;                  // Farbtransformation (1 = RGB mit RCT)
    uint8_t nlx = 0;                   // Zerlegungstiefe waagerecht
    uint8_t nly = 0;                   // senkrecht
    uint8_t fq = 0;                    // Fq: 0 verlustfrei
    uint8_t bw = 0;                    // Bw
    bool longHeader = false;           // Lh
    bool rawMode = false;              // Rl
    uint16_t sliceHeightPrecincts = 0; // Hsl
    bool hasComponentTable = false;
    uint32_t codestreamBytes = 0; // Lcod: Länge des Codestreams (SOC bis EOC), 0 = unbekannt
};

// Liest den Kopf, wenn die Daten mit SOC (0xFF10) beginnen und PIH enthalten (CDT ist optional für das
// Ergebnis). Dient dem ersten Paket eines Bildes im Codestream-Modus.
std::optional<JxsCodestreamInfo> parseJxsCodestreamHeader(const uint8_t* data, size_t size);

// Namen nach ISO/IEC 21122-2 Annex A (Tabellen A.7, A.8, A.9); leer bei unbekannten Codes.
std::string jxsProfileName(uint16_t ppih);  // "Main 422.10"
std::string jxsLevelName(uint16_t plev);    // "2k-1"
std::string jxsSublevelName(uint16_t plev); // "Sublev3bpp"
std::string
jxsSamplingName(const JxsCodestreamInfo& info); // "YCbCr 4:2:2" | "RGB" | "4:4:4 (YCbCr oder RGB)" …

// Baut einen Codestream-Kopf (SOC, CAP, PIH, CDT) mit den Angaben; für die Demo und die Tests.
std::vector<uint8_t> buildJxsCodestreamHeader(const JxsCodestreamInfo& info);

} // namespace st2110

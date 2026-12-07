#pragma once

#include "core/AudioFormat.h"
#include "core/Colorimetry.h"
#include "core/FrameRate.h"
#include "core/PixelFormat.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace st2110 {

// Ein Medienabschnitt (m=) einer SDP-Datei nach ST 2110-10/-20/-30.
struct SdpMedia {
    std::string type; // "video" | "audio" | ...
    uint16_t port = 0;
    int payloadType = -1;
    std::string connectionIp; // aus c= (Medium oder Sitzung), ohne /ttl
    std::string sourceIp;     // aus a=source-filter
    std::string encoding;     // aus a=rtpmap, z. B. "raw", "L24"
    uint32_t clockRate = 0;
    uint16_t channels = 0;
    std::map<std::string, std::string> fmtp; // Schlüssel klein geschrieben, Flags mit leerem Wert
    std::string ptime;
    std::string mid;
};

struct SdpSession {
    std::string name;
    std::vector<SdpMedia> media;
    std::vector<std::vector<std::string>> dupGroups; // a=group:DUP <mid> <mid>
};

// Liest eine SDP-Beschreibung; Fehler (deutsch) in error, dann leeres Ergebnis.
std::optional<SdpSession> parseSdp(const std::string& text, std::string& error);

// Videoformat aus fmtp und Bildrate ("50", "60000/1001").
struct VideoFormat {
    uint32_t width = 1920;
    uint32_t height = 1080;
    FrameRate rate = FrameRate::P50;
    bool interlaced = false;
    PixelFormat pixel;        // Abtastung und Tiefe; Vorgabe YCbCr 4:2:2, 10 Bit
    ColorInfo color;          // colorimetry, TCS, RANGE aus dem SDP (leer = nicht angegeben)
    std::string name() const; // "1920x1080p50", bei anderem Pixelformat mit Zusatz " RGB 12 Bit"
};

// "1920x1080p50", "1920x1080i50", "1280x720p59.94"
std::optional<VideoFormat> parseVideoFormat(const std::string& text);
std::optional<FrameRate> parseExactFrameRate(const std::string& text);

struct SdpFlow {
    std::string ip;
    uint16_t port = 0;
    std::string sourceIp;
};

struct SdpVideo {
    SdpFlow primary;
    std::optional<SdpFlow> redundant;
    VideoFormat format;
    Packing packing = Packing::Bpm;
    int payloadType = 96;
};

struct SdpAudio {
    SdpFlow primary;
    std::optional<SdpFlow> redundant;
    AudioFormat format;
    int payloadType = 97;
};

// Erstes Video bzw. erster Ton der Sitzung; zwei Medien in einer DUP-Gruppe werden zu P und R.
// Liefert nichts, wenn das Medium fehlt; Fehler im Medium landen in error.
std::optional<SdpVideo> sdpVideo(const SdpSession& session, std::string& error);
std::optional<SdpAudio> sdpAudio(const SdpSession& session, std::string& error);

// Farbangaben aus a=fmtp (colorimetry, TCS, RANGE). Unbekannte Werte gelten als nicht angegeben.
ColorInfo sdpColorInfo(const SdpMedia& media);

// Ziel eines Mediums (Adresse, Port, Quelle) für Medien ohne eigene Umwandlung (ANC, ST 2022-6).
SdpFlow sdpFlowOf(const SdpMedia& media);

// Ein Medium (und optional sein redundantes Gegenstück) umwandeln.
std::optional<SdpVideo> sdpVideoFrom(const SdpMedia& media, const SdpMedia* redundant, std::string& error);
std::optional<SdpAudio> sdpAudioFrom(const SdpMedia& media, const SdpMedia* redundant, std::string& error);
// Alle Medien der Sitzung; das zweite Medium einer DUP-Gruppe erscheint als Partner des ersten.
std::vector<std::pair<const SdpMedia*, const SdpMedia*>> sdpMediaPairs(const SdpSession& session);

} // namespace st2110

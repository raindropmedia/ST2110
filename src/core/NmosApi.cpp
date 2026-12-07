#include "core/NmosApi.h"

#include "core/FrameRate.h"
#include "core/SdpWriter.h"
#include "core/TestSignal.h"
#include "core/Uuid.h"

#include <algorithm>

namespace st2110 {

using json = nlohmann::json;

namespace {

constexpr const char* kNodeVersion = "v1.3";
constexpr const char* kConnVersion = "v1.1";
constexpr const char* kTransport = "urn:x-nmos:transport:rtp.mcast";

NmosResponse reply(int status, const json& body) {
    return {status, "application/json", body.dump()};
}

// Der Grund steht auch im Feld "error": Controller zeigen meist nur dieses Feld und den Statuscode.
NmosResponse error(int status, const std::string& text, const std::string& debug = {}) {
    return reply(status, json{{"code", status},
                              {"error", debug.empty() ? text : text + ": " + debug},
                              {"debug", debug.empty() ? json(nullptr) : json(debug)}});
}

std::vector<std::string> split(const std::string& path) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= path.size()) {
        size_t slash = path.find('/', start);
        if (slash == std::string::npos) {
            slash = path.size();
        }
        if (slash > start) {
            out.push_back(path.substr(start, slash - start));
        }
        start = slash + 1;
    }
    return out;
}

const char* formatUrn(const std::string& kind) {
    if (kind == "audio") {
        return "urn:x-nmos:format:audio";
    }
    if (kind == "anc") {
        return "urn:x-nmos:format:data";
    }
    if (kind == "hbrmt") {
        return "urn:x-nmos:format:mux";
    }
    return "urn:x-nmos:format:video";
}

json fraction(uint32_t num, uint32_t den) {
    return json{{"numerator", num}, {"denominator", den}};
}

// Bildrate eines Flows; bei Zeilensprung zählt die Vollbildrate (halbe Halbbildrate).
json gridRate(FrameRate rate, bool interlaced) {
    uint32_t n = 0;
    uint32_t d = 1;
    frameRateFraction(rate, n, d);
    if (interlaced) {
        if (n % 2 == 0) {
            n /= 2;
        } else {
            d *= 2;
        }
    }
    return fraction(n, d);
}

VideoFormat flowVideoFormat(const FlowConfig& f) {
    if (f.video) {
        return f.video->format;
    }
    if (f.jxs) {
        return f.jxs->format;
    }
    if (f.anc) {
        return f.anc->format;
    }
    return VideoFormat{};
}

const char* receiverMediaType(const std::string& kind) {
    if (kind == "audio") {
        return "audio/L24";
    }
    if (kind == "anc") {
        return "video/smpte291";
    }
    if (kind == "jxs") {
        return "video/jxsv";
    }
    if (kind == "hbrmt") {
        return "video/SMPTE2022-6";
    }
    return "video/raw";
}

Media mediaOf(const std::string& kind) {
    if (kind == "audio") {
        return Media::Audio;
    }
    if (kind == "anc") {
        return Media::Anc;
    }
    if (kind == "jxs") {
        return Media::Jxs;
    }
    if (kind == "hbrmt") {
        return Media::Hbrmt;
    }
    return Media::Video;
}

const char* kindLabel(const std::string& kind) {
    if (kind == "audio") {
        return "Ton";
    }
    if (kind == "anc") {
        return "Daten";
    }
    if (kind == "jxs") {
        return "JPEG XS";
    }
    if (kind == "hbrmt") {
        return "ST 2022-6";
    }
    return "Video";
}

json activationNulls() {
    return json{{"mode", nullptr}, {"requested_time", nullptr}, {"activation_time", nullptr}};
}

std::string text(const json& object, const char* key) {
    if (object.is_object() && object.contains(key) && object[key].is_string()) {
        return object[key].get<std::string>();
    }
    return {};
}

// Staged-Werte beginnen wie der aktive Zustand; rtp_enabled gilt dort als Freigabe des Gleises (Vorgabe
// true), unabhängig davon, ob gerade gesendet wird.
json stagedFrom(json active) {
    active["transport_params"][0]["rtp_enabled"] = true;
    return active;
}

bool isTxRunning(TxState s) {
    return s == TxState::Sending || s == TxState::Starting;
}

} // namespace

NmosApi::NmosApi(NmosConfig config, MonitorHub& hub, FlowController* controller, TestSender* testSender)
    : config_(std::move(config)), hub_(hub), controller_(controller), testSender_(testSender) {
    nodeId_ = makeUuid("node:" + config_.seed);
    txDeviceId_ = makeUuid("device-tx:" + config_.seed);
    rxDeviceId_ = makeUuid("device-rx:" + config_.seed);
    if (config_.interfaces.empty()) {
        config_.interfaces.push_back({"eth0", "00-00-00-00-00-00"});
    }
    if (controller_ != nullptr) {
        for (const char* kind : {"video", "audio", "anc", "jxs", "hbrmt"}) {
            for (unsigned i = 1; i <= config_.receiversPerKind; ++i) {
                Slot s;
                s.kind = kind;
                s.index = i;
                s.id = makeUuid("receiver:" + config_.seed + ":" + kind + ":" + std::to_string(i));
                s.label = std::string("Messplatz ") + kindLabel(kind) + " " + std::to_string(i);
                slots_.push_back(std::move(s));
            }
        }
    }
}

std::string NmosApi::base() const {
    return "http://" + config_.host + ":" + std::to_string(config_.port);
}

void NmosApi::stamp(json& r) {
    const std::string id = r["id"];
    const std::string hash = r.dump();
    auto& s = stamps_[id];
    if (s.hash != hash) {
        s.hash = hash;
        s.version = nmosTimestamp();
    }
    r["version"] = s.version;
}

std::string NmosApi::senderUuid(const std::string& txId) const {
    return makeUuid("sender:" + config_.seed + ":" + txId);
}

// NDI-Sender kennt NMOS nicht (kein RTP, keine SDP): sie erscheinen nicht als Sender.
std::vector<TxEntryInfo> NmosApi::senderList() const {
    std::vector<TxEntryInfo> out;
    if (testSender_ == nullptr) {
        return out;
    }
    for (auto& info : testSender_->list()) {
        if (!info.flow.ndi) {
            out.push_back(std::move(info));
        }
    }
    return out;
}

std::optional<TxEntryInfo> NmosApi::findSender(const std::string& uuid) const {
    if (testSender_ == nullptr) {
        return std::nullopt;
    }
    for (const auto& info : senderList()) {
        if (senderUuid(info.id) == uuid) {
            return info;
        }
    }
    return std::nullopt;
}

const NmosApi::Slot* NmosApi::findSlot(const std::string& uuid) const {
    for (const auto& s : slots_) {
        if (s.id == uuid) {
            return &s;
        }
    }
    return nullptr;
}

// --- IS-04 ---

json NmosApi::selfJson() {
    json interfaces = json::array();
    for (const auto& i : config_.interfaces) {
        interfaces.push_back({{"name", i.name}, {"chassis_id", i.mac}, {"port_id", i.mac}});
    }
    json self{{"id", nodeId_},
              {"label", config_.label},
              {"description", "Messplatz für SMPTE ST 2110 (st2110-monitor)"},
              {"tags", json::object()},
              {"caps", json::object()},
              {"href", base() + "/x-nmos/node/" + kNodeVersion + "/"},
              {"hostname", config_.label},
              {"api",
               {{"versions", json::array({kNodeVersion})},
                {"endpoints",
                 json::array({json{{"host", config_.host}, {"port", config_.port}, {"protocol", "http"}}})}}},
              {"services", json::array()},
              {"clocks", json::array({json{{"name", "clk0"},
                                           {"ref_type", "ptp"},
                                           {"traceable", false},
                                           {"version", "IEEE1588-2008"},
                                           {"gmid", "00-00-00-00-00-00-00-00"},
                                           {"locked", false}}})},
              {"interfaces", interfaces}};
    stamp(self);
    return self;
}

json NmosApi::devicesJson() {
    json out = json::array();
    const json controls =
        json::array({json{{"href", base() + "/x-nmos/connection/" + kConnVersion + "/"},
                          {"type", std::string("urn:x-nmos:control:sr-ctrl/") + kConnVersion}}});
    if (testSender_ != nullptr) {
        json senders = json::array();
        for (const auto& info : senderList()) {
            senders.push_back(senderUuid(info.id));
        }
        json d{{"id", txDeviceId_},
               {"label", config_.label + " Testsender"},
               {"description", "Testsender des Messplatzes"},
               {"tags", json::object()},
               {"type", "urn:x-nmos:device:generic"},
               {"node_id", nodeId_},
               {"senders", senders},
               {"receivers", json::array()},
               {"controls", controls}};
        stamp(d);
        out.push_back(d);
    }
    if (!slots_.empty()) {
        json receivers = json::array();
        for (const auto& s : slots_) {
            receivers.push_back(s.id);
        }
        json d{{"id", rxDeviceId_},
               {"label", config_.label + " Messplätze"},
               {"description", "Überwachte Flows des Messplatzes"},
               {"tags", json::object()},
               {"type", "urn:x-nmos:device:generic"},
               {"node_id", nodeId_},
               {"senders", json::array()},
               {"receivers", receivers},
               {"controls", controls}};
        stamp(d);
        out.push_back(d);
    }
    return out;
}

json NmosApi::sourcesJson() {
    json out = json::array();
    if (testSender_ == nullptr) {
        return out;
    }
    for (const auto& info : senderList()) {
        const auto& f = info.flow;
        json s{{"id", makeUuid("source:" + config_.seed + ":" + info.id)},
               {"label", f.label},
               {"description", "Quelle des Testsenders " + info.id},
               {"tags", json::object()},
               {"caps", json::object()},
               {"parents", json::array()},
               {"clock_name", "clk0"},
               {"device_id", txDeviceId_},
               {"format", formatUrn(f.kind())}};
        if (f.audio) {
            json channels = json::array();
            for (unsigned c = 1; c <= f.audio->format.channels; ++c) {
                channels.push_back({{"label", "Kanal " + std::to_string(c)}});
            }
            s["channels"] = channels;
        } else if (f.hbrmt) {
            s["grain_rate"] = fraction(25, 1);
        } else {
            const auto v = flowVideoFormat(f);
            s["grain_rate"] = gridRate(v.rate, v.interlaced);
        }
        stamp(s);
        out.push_back(s);
    }
    return out;
}

json NmosApi::flowsJson() {
    json out = json::array();
    if (testSender_ == nullptr) {
        return out;
    }
    for (const auto& info : senderList()) {
        const auto& f = info.flow;
        json j{{"id", makeUuid("flow:" + config_.seed + ":" + info.id)},
               {"label", f.label},
               {"description", "Flow des Testsenders " + info.id},
               {"tags", json::object()},
               {"source_id", makeUuid("source:" + config_.seed + ":" + info.id)},
               {"device_id", txDeviceId_},
               {"parents", json::array()},
               {"format", formatUrn(f.kind())}};
        if (f.audio) {
            j["sample_rate"] = fraction(f.audio->format.sampleRate, 1);
            j["media_type"] = f.audio->format.bitDepth == 16 ? "audio/L16" : "audio/L24";
            j["bit_depth"] = f.audio->format.bitDepth;
        } else if (f.anc) {
            j["grain_rate"] = gridRate(f.anc->format.rate, f.anc->format.interlaced);
            j["media_type"] = "video/smpte291";
            j["DID_SDID"] = json::array(
                {json{{"DID", "0x41"}, {"SDID", "0x01"}}, json{{"DID", "0x60"}, {"SDID", "0x60"}},
                 json{{"DID", "0x41"}, {"SDID", "0x05"}}, json{{"DID", "0x61"}, {"SDID", "0x01"}}});
        } else if (f.hbrmt) {
            j["grain_rate"] = fraction(25, 1);
            j["media_type"] = "video/SMPTE2022-6";
        } else {
            const VideoFormat v = flowVideoFormat(f);
            j["grain_rate"] = gridRate(v.rate, v.interlaced);
            j["frame_width"] = v.width;
            j["frame_height"] = v.height;
            j["interlace_mode"] = v.interlaced ? "interlaced_tff" : "progressive";
            // Die Sender sind Testsender; ihre Farbangaben folgen dem Testsignal (wie in der SDP).
            const ColorInfo color = testSignalColor(f.jxs ? Sampling::Ycbcr422 : v.pixel.sampling);
            j["colorspace"] = colorimetryName(color.effectiveColorimetry());
            j["transfer_characteristic"] = transferName(color.effectiveTransfer());
            if (f.jxs) {
                j["media_type"] = "video/jxsv";
            } else {
                j["media_type"] = "video/raw";
                const bool rgb = v.pixel.sampling == Sampling::Rgb;
                const bool c422 = v.pixel.sampling == Sampling::Ycbcr422;
                const bool c420 = v.pixel.sampling == Sampling::Ycbcr420;
                const uint32_t cw = (c422 || c420) ? v.width / 2 : v.width;
                const uint32_t ch = c420 ? v.height / 2 : v.height;
                const char* names[3] = {rgb ? "R" : "Y", rgb ? "G" : "Cb", rgb ? "B" : "Cr"};
                json comps = json::array();
                for (int i = 0; i < 3; ++i) {
                    comps.push_back({{"name", names[i]},
                                     {"width", i == 0 || rgb ? v.width : cw},
                                     {"height", i == 0 || rgb ? v.height : ch},
                                     {"bit_depth", v.pixel.depth}});
                }
                j["components"] = comps;
            }
        }
        stamp(j);
        out.push_back(j);
    }
    return out;
}

json NmosApi::senderJson(const TxEntryInfo& info) {
    const std::string id = senderUuid(info.id);
    json s{{"id", id},
           {"label", info.flow.label},
           {"description", "Testsender " + info.id + ": " + info.flow.formatName()},
           {"tags", json::object()},
           {"flow_id", makeUuid("flow:" + config_.seed + ":" + info.id)},
           {"transport", kTransport},
           {"device_id", txDeviceId_},
           {"manifest_href",
            base() + "/x-nmos/connection/" + kConnVersion + "/single/senders/" + id + "/transportfile"},
           {"interface_bindings", json::array({config_.interfaces.front().name})},
           {"subscription", {{"receiver_id", nullptr}, {"active", isTxRunning(info.state)}}}};
    stamp(s);
    return s;
}

json NmosApi::sendersJson() {
    json out = json::array();
    if (testSender_ != nullptr) {
        for (const auto& info : senderList()) {
            out.push_back(senderJson(info));
        }
    }
    return out;
}

bool NmosApi::receiverIsActive(const Slot& slot, RxState** state) {
    auto it = rx_.find(slot.id);
    if (it == rx_.end()) {
        return false;
    }
    // Wurde der Flow in der Oberfläche entfernt, ist der Empfänger nicht mehr aktiv.
    if (!hub_.flow(it->second.flowId)) {
        rx_.erase(it);
        return false;
    }
    if (state != nullptr) {
        *state = &it->second;
    }
    return true;
}

json NmosApi::receiverJson(const Slot& slot) {
    RxState* st = nullptr;
    const bool active = receiverIsActive(slot, &st);
    json caps{{"media_types", json::array({receiverMediaType(slot.kind)})}};
    if (slot.kind == "audio") {
        caps["media_types"] = json::array({"audio/L24", "audio/L16"});
    }
    json r{{"id", slot.id},
           {"label", slot.label},
           {"description", std::string("Überwacht einen Flow der Art ") + kindLabel(slot.kind)},
           {"tags", json::object()},
           {"device_id", rxDeviceId_},
           {"transport", kTransport},
           {"interface_bindings", json::array({config_.interfaces.front().name})},
           {"format", formatUrn(slot.kind)},
           {"caps", caps},
           {"subscription", {{"sender_id", active ? st->senderId : json(nullptr)}, {"active", active}}}};
    stamp(r);
    return r;
}

json NmosApi::receiversJson() {
    json out = json::array();
    for (const auto& s : slots_) {
        out.push_back(receiverJson(s));
    }
    return out;
}

std::vector<NmosApi::Resource> NmosApi::registrationResources() {
    std::lock_guard lock(mutex_);
    std::vector<Resource> out;
    const json self = selfJson();
    out.push_back({"node", self["id"], self});
    const std::pair<const char*, json> groups[] = {{"device", devicesJson()},
                                                   {"source", sourcesJson()},
                                                   {"flow", flowsJson()},
                                                   {"sender", sendersJson()},
                                                   {"receiver", receiversJson()}};
    for (const auto& [type, list] : groups) {
        for (const auto& r : list) {
            out.push_back({type, r["id"], r});
        }
    }
    return out;
}

NmosResponse NmosApi::nodeApi(const std::string& method, const std::vector<std::string>& p) {
    if (method != "GET" && method != "HEAD") {
        return error(405, "Nur lesender Zugriff");
    }
    if (p.empty()) {
        return reply(200, json::array({"self/", "sources/", "flows/", "devices/", "senders/", "receivers/"}));
    }
    const std::string& kind = p[0];
    if (kind == "self") {
        return p.size() == 1 ? reply(200, selfJson()) : error(404, "Nicht gefunden");
    }
    json list;
    if (kind == "devices") {
        list = devicesJson();
    } else if (kind == "sources") {
        list = sourcesJson();
    } else if (kind == "flows") {
        list = flowsJson();
    } else if (kind == "senders") {
        list = sendersJson();
    } else if (kind == "receivers") {
        list = receiversJson();
    } else {
        return error(404, "Nicht gefunden");
    }
    if (p.size() == 1) {
        return reply(200, list);
    }
    if (p.size() == 2) {
        for (const auto& r : list) {
            if (r["id"] == p[1]) {
                return reply(200, r);
            }
        }
    }
    return error(404, "Ressource nicht gefunden");
}

// --- IS-05 ---

json NmosApi::senderActive(const TxEntryInfo& info) const {
    const auto& f = info.flow;
    return json{{"receiver_id", nullptr},
                {"master_enable", isTxRunning(info.state)},
                {"activation", activationNulls()},
                {"transport_params", json::array({json{{"destination_ip", f.primary().ip},
                                                       {"destination_port", f.primary().udpPort},
                                                       {"rtp_enabled", isTxRunning(info.state)},
                                                       {"source_ip", testSender_->localIp().empty()
                                                                         ? json(nullptr)
                                                                         : json(testSender_->localIp())},
                                                       {"source_port", "auto"}}})}};
}

json NmosApi::receiverActive(const Slot& slot) {
    RxState* st = nullptr;
    if (!receiverIsActive(slot, &st)) {
        return json{{"sender_id", nullptr},
                    {"master_enable", false},
                    {"activation", activationNulls()},
                    {"transport_file", {{"data", nullptr}, {"type", nullptr}}},
                    {"transport_params", json::array({json{{"rtp_enabled", false},
                                                           {"multicast_ip", nullptr},
                                                           {"source_ip", nullptr},
                                                           {"destination_port", "auto"},
                                                           {"interface_ip", "auto"}}})}};
    }
    const auto& a = st->flow.primary();
    return json{{"sender_id", st->senderId},
                {"master_enable", true},
                {"activation", activationNulls()},
                {"transport_file", {{"data", st->sdp}, {"type", "application/sdp"}}},
                {"transport_params",
                 json::array({json{{"rtp_enabled", true},
                                   {"multicast_ip", a.ip},
                                   {"source_ip", a.sourceIp.empty() ? json(nullptr) : json(a.sourceIp)},
                                   {"destination_port", a.udpPort},
                                   {"interface_ip", "auto"}}})}};
}

namespace {

// Wendet den PATCH-Inhalt auf das Staged-Objekt an: Felder je Ebene, transport_params je Gleis.
void mergeStaged(json& staged, const json& patch) {
    for (const char* key : {"master_enable", "sender_id", "receiver_id"}) {
        if (patch.contains(key)) {
            staged[key] = patch[key];
        }
    }
    if (patch.contains("transport_file") && patch["transport_file"].is_object()) {
        for (auto it = patch["transport_file"].begin(); it != patch["transport_file"].end(); ++it) {
            staged["transport_file"][it.key()] = it.value();
        }
    }
    if (patch.contains("transport_params") && patch["transport_params"].is_array() &&
        !patch["transport_params"].empty() && patch["transport_params"][0].is_object()) {
        for (auto it = patch["transport_params"][0].begin(); it != patch["transport_params"][0].end(); ++it) {
            staged["transport_params"][0][it.key()] = it.value();
        }
    }
}

bool validPatch(const json& patch, bool sender, std::string& problem) {
    if (!patch.is_object()) {
        problem = "Der Inhalt muss ein JSON-Objekt sein.";
        return false;
    }
    if (patch.contains("master_enable") && !patch["master_enable"].is_boolean()) {
        problem = "master_enable muss true oder false sein.";
        return false;
    }
    if (patch.contains("transport_params")) {
        const auto& tp = patch["transport_params"];
        if (!tp.is_array() || tp.size() != 1 || !tp[0].is_object()) {
            problem = "transport_params muss genau ein Gleis enthalten (kein ST 2022-7).";
            return false;
        }
        const auto& leg = tp[0];
        if (leg.contains("rtp_enabled") && !leg["rtp_enabled"].is_boolean()) {
            problem = "rtp_enabled muss true oder false sein.";
            return false;
        }
        const char* ipKey = sender ? "destination_ip" : "multicast_ip";
        if (leg.contains(ipKey) && !leg[ipKey].is_null()) {
            if (!leg[ipKey].is_string()) {
                problem = std::string(ipKey) + " muss eine Zeichenkette sein.";
                return false;
            }
            const std::string ip = leg[ipKey];
            if (ip != "auto" && !isIpv4Address(ip)) {
                problem = std::string(ipKey) + " ist keine IPv4-Adresse.";
                return false;
            }
        }
        const char* portKey = "destination_port";
        if (leg.contains(portKey) && !leg[portKey].is_null() && leg[portKey] != "auto") {
            if (!leg[portKey].is_number_integer() || leg[portKey] < 1 || leg[portKey] > 65535) {
                problem = "destination_port muss 1 … 65535 oder \"auto\" sein.";
                return false;
            }
        }
    }
    if (patch.contains("transport_file") && patch["transport_file"].is_object()) {
        const auto& tf = patch["transport_file"];
        if (tf.contains("type") && !tf["type"].is_null() && tf["type"] != "application/sdp") {
            problem = "transport_file.type muss application/sdp sein.";
            return false;
        }
    }
    return true;
}

} // namespace

NmosResponse NmosApi::patchSender(const TxEntryInfo& info, const json& body) {
    const std::string uuid = senderUuid(info.id);
    std::string problem;
    if (!validPatch(body, true, problem)) {
        return error(400, "Ungültige Anfrage", problem);
    }
    json& staged = staged_.try_emplace(uuid, stagedFrom(senderActive(info))).first->second;
    mergeStaged(staged, body);

    std::string mode;
    if (body.contains("activation") && body["activation"].is_object() &&
        body["activation"].contains("mode") && body["activation"]["mode"].is_string()) {
        mode = body["activation"]["mode"];
    }
    json response = staged;
    response["activation"] = activationNulls();
    if (mode.empty()) {
        return reply(200, response);
    }
    if (mode != "activate_immediate") {
        return error(501, "Geplante Aktivierung wird nicht unterstützt", "Nur activate_immediate.");
    }

    const json& leg = staged["transport_params"][0];
    const bool enable =
        staged["master_enable"].get<bool>() &&
        (!leg.contains("rtp_enabled") || !leg["rtp_enabled"].is_boolean() || leg["rtp_enabled"].get<bool>());
    FlowConfig flow = info.flow;
    FlowAddress& dest = flow.video   ? flow.video->primary
                        : flow.audio ? flow.audio->primary
                        : flow.anc   ? flow.anc->primary
                        : flow.jxs   ? flow.jxs->primary
                                     : flow.hbrmt->primary;
    if (leg.contains("destination_ip") && leg["destination_ip"].is_string() &&
        leg["destination_ip"] != "auto") {
        dest.ip = leg["destination_ip"].get<std::string>();
    }
    if (leg.contains("destination_port") && leg["destination_port"].is_number_integer()) {
        dest.udpPort = leg["destination_port"].get<uint16_t>();
    }
    std::string err;
    const bool destChanged = dest.ip != info.flow.primary().ip || dest.udpPort != info.flow.primary().udpPort;
    if (destChanged) {
        if (isTxRunning(info.state)) {
            testSender_->stop(info.id, err);
        }
        if (!testSender_->update(info.id, flow, err)) {
            return error(409, "Ziel lässt sich nicht ändern", err);
        }
    }
    if (enable) {
        if (!testSender_->start(info.id, err)) {
            return error(500, "Senden lässt sich nicht starten", err);
        }
    } else if (isTxRunning(info.state) || destChanged) {
        testSender_->stop(info.id, err);
    }
    staged["activation"] = activationNulls();
    response = staged;
    response["activation"] = {
        {"mode", "activate_immediate"}, {"requested_time", nullptr}, {"activation_time", nmosTimestamp()}};
    return reply(200, response);
}

NmosResponse NmosApi::patchReceiver(const Slot& slot, const json& body) {
    std::string problem;
    if (!validPatch(body, false, problem)) {
        return error(400, "Ungültige Anfrage", problem);
    }
    json& staged = staged_.try_emplace(slot.id, stagedFrom(receiverActive(slot))).first->second;
    mergeStaged(staged, body);

    std::string mode;
    if (body.contains("activation") && body["activation"].is_object() &&
        body["activation"].contains("mode") && body["activation"]["mode"].is_string()) {
        mode = body["activation"]["mode"];
    }
    json response = staged;
    response["activation"] = activationNulls();
    if (mode.empty()) {
        return reply(200, response);
    }
    if (mode != "activate_immediate") {
        return error(501, "Geplante Aktivierung wird nicht unterstützt", "Nur activate_immediate.");
    }

    const json& leg = staged["transport_params"][0];
    const bool enable =
        staged["master_enable"].get<bool>() &&
        (!leg.contains("rtp_enabled") || !leg["rtp_enabled"].is_boolean() || leg["rtp_enabled"].get<bool>());
    std::string err;
    RxState* old = nullptr;
    if (receiverIsActive(slot, &old)) {
        controller_->removeFlow(old->flowId, err);
        rx_.erase(slot.id);
    }
    if (enable) {
        FlowConfig flow;
        std::string sdp = text(staged["transport_file"], "data");
        if (!sdp.empty()) {
            std::vector<std::string> sdpErrors;
            bool found = false;
            for (auto& candidate : flowsFromSdp(sdp, sdpErrors)) {
                if (std::string(candidate.kind()) == slot.kind) {
                    flow = candidate;
                    found = true;
                    break;
                }
            }
            if (!found) {
                return error(400, "Das transport_file passt nicht zu diesem Empfänger",
                             std::string("Erwartet wird ein Medium der Art ") + kindLabel(slot.kind) + ".");
            }
        } else {
            const std::string ip = text(leg, "multicast_ip");
            if (!leg["destination_port"].is_number_integer() || !isIpv4Address(ip)) {
                return error(400, "multicast_ip und destination_port fehlen",
                             "Ohne transport_file braucht die Aktivierung Adresse und Port.");
            }
            std::string spec = ip + ":" + std::to_string(leg["destination_port"].get<int>());
            if (isIpv4Address(text(leg, "source_ip"))) {
                spec += ",source=" + text(leg, "source_ip");
            }
            if (!parseFlowSpec(mediaOf(slot.kind), spec, flow, err)) {
                return error(400, "Ungültige Angaben", err);
            }
            sdp = flowToSdp(flow, flow.primary().sourceIp);
        }
        flow.label = slot.label;
        flow.id.clear();
        const std::string flowId = controller_->addFlow(flow, err);
        if (flowId.empty()) {
            return error(500, "Der Flow lässt sich nicht überwachen", err);
        }
        RxState st;
        st.flowId = flowId;
        st.senderId = staged["sender_id"];
        st.sdp = sdp;
        st.flow = flow;
        rx_[slot.id] = std::move(st);
    }
    staged["activation"] = activationNulls();
    response = receiverActive(slot);
    response["activation"] = {
        {"mode", "activate_immediate"}, {"requested_time", nullptr}, {"activation_time", nmosTimestamp()}};
    staged = stagedFrom(receiverActive(slot));
    return reply(200, response);
}

NmosResponse NmosApi::connectionApi(const std::string& method, const std::vector<std::string>& p,
                                    const std::string& body) {
    if (p.empty()) {
        return reply(200, json::array({"single/", "bulk/"}));
    }
    if (p[0] == "bulk") {
        return error(501, "Bulk-API wird nicht unterstützt");
    }
    if (p[0] != "single") {
        return error(404, "Nicht gefunden");
    }
    if (p.size() == 1) {
        return reply(200, json::array({"senders/", "receivers/"}));
    }
    const bool senders = p[1] == "senders";
    if (!senders && p[1] != "receivers") {
        return error(404, "Nicht gefunden");
    }
    if (p.size() == 2) {
        json ids = json::array();
        if (senders && testSender_ != nullptr) {
            for (const auto& i : senderList()) {
                ids.push_back(senderUuid(i.id) + "/");
            }
        } else if (!senders) {
            for (const auto& s : slots_) {
                ids.push_back(s.id + "/");
            }
        }
        return reply(200, ids);
    }
    const std::string& id = p[2];
    std::optional<TxEntryInfo> info;
    const Slot* slot = nullptr;
    if (senders) {
        info = findSender(id);
        if (!info) {
            return error(404, "Sender nicht gefunden");
        }
    } else {
        slot = findSlot(id);
        if (slot == nullptr) {
            return error(404, "Empfänger nicht gefunden");
        }
    }
    if (p.size() == 3) {
        json list = json::array({"constraints/", "staged/", "active/", "transporttype/"});
        if (senders) {
            list.push_back("transportfile/");
        }
        return reply(200, list);
    }
    const std::string& what = p[3];
    if (what == "transporttype") {
        return reply(200, kTransport);
    }
    if (what == "constraints") {
        json leg = senders ? json{{"source_ip", json::object()},
                                  {"destination_ip", json::object()},
                                  {"source_port", json::object()},
                                  {"destination_port", json::object()},
                                  {"rtp_enabled", json::object()}}
                           : json{{"source_ip", json::object()},
                                  {"multicast_ip", json::object()},
                                  {"interface_ip", json::object()},
                                  {"destination_port", json::object()},
                                  {"rtp_enabled", json::object()}};
        return reply(200, json::array({leg}));
    }
    if (what == "transportfile" && senders) {
        std::string err;
        const std::string sdp = testSender_->sdp(info->id, err);
        if (sdp.empty()) {
            return error(404, "Kein transport_file", err);
        }
        return {200, "application/sdp", sdp};
    }
    if (what == "active") {
        return reply(200, senders ? senderActive(*info) : receiverActive(*slot));
    }
    if (what == "staged") {
        if (method == "GET") {
            auto it = staged_.find(id);
            if (it == staged_.end()) {
                return reply(200, stagedFrom(senders ? senderActive(*info) : receiverActive(*slot)));
            }
            return reply(200, it->second);
        }
        if (method == "PATCH") {
            json patch = json::parse(body, nullptr, false);
            if (patch.is_discarded()) {
                return error(400, "Ungültige Anfrage", "Der Inhalt ist kein gültiges JSON.");
            }
            return senders ? patchSender(*info, patch) : patchReceiver(*slot, patch);
        }
        return error(405, "Erlaubt sind GET und PATCH");
    }
    return error(404, "Nicht gefunden");
}

NmosResponse NmosApi::handle(const std::string& method, const std::string& rawPath, const std::string& body) {
    std::lock_guard lock(mutex_);
    if (method == "OPTIONS") {
        return {200, "application/json", ""};
    }
    std::string path = rawPath.substr(0, rawPath.find('?'));
    auto parts = split(path);
    if (parts.empty()) {
        return reply(200, json::array({"x-nmos/"}));
    }
    if (parts[0] != "x-nmos") {
        return error(404, "Nicht gefunden");
    }
    if (parts.size() == 1) {
        return reply(200, json::array({"node/", "connection/"}));
    }
    const auto rest = [&](size_t from) {
        return std::vector<std::string>(parts.begin() + static_cast<std::ptrdiff_t>(from), parts.end());
    };
    if (parts[1] == "node") {
        if (parts.size() == 2) {
            return reply(200, json::array({std::string(kNodeVersion) + "/"}));
        }
        return parts[2] == kNodeVersion ? nodeApi(method, rest(3)) : error(404, "Version nicht unterstützt");
    }
    if (parts[1] == "connection") {
        if (parts.size() == 2) {
            return reply(200, json::array({std::string(kConnVersion) + "/"}));
        }
        return parts[2] == kConnVersion ? connectionApi(method, rest(3), body)
                                        : error(404, "Version nicht unterstützt");
    }
    return error(404, "Nicht gefunden");
}

} // namespace st2110

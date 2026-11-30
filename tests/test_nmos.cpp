#include "core/DnsSd.h"
#include "core/NmosApi.h"
#include "core/SdpWriter.h"
#include "core/Uuid.h"

#include <doctest/doctest.h>
#include <regex>

using namespace st2110;
using json = nlohmann::json;

namespace {

class NullBackend : public TxBackend {
  public:
    class Sess : public Session {};
    std::unique_ptr<Session> open(const FlowConfig&, std::string&) override {
        return std::make_unique<Sess>();
    }
};

// Steuert den Hub wie die Quellen: legt Flows an und entfernt sie.
class HubController : public FlowController {
  public:
    explicit HubController(MonitorHub& hub) : hub_(hub) {}
    std::string addFlow(const FlowConfig& flow, std::string& error) override {
        auto m = hub_.addFlow(flow, error);
        return m ? m->id() : std::string{};
    }
    bool removeFlow(const std::string& id, std::string&) override { return hub_.removeFlow(id); }

  private:
    MonitorHub& hub_;
};

struct Fixture {
    HubConfig hubConfig;
    MonitorHub hub{hubConfig};
    HubController controller{hub};
    NullBackend backend;
    TestSender sender{backend, 4, "demo", "192.168.211.101"};
    NmosConfig config = [] {
        NmosConfig c;
        c.host = "192.168.1.50";
        c.port = 8091;
        c.seed = "test-seed";
        c.interfaces = {{"eno1", "aa-bb-cc-dd-ee-ff"}};
        return c;
    }();
    NmosApi api{config, hub, &controller, &sender};

    json get(const std::string& path, int expect = 200) {
        const auto r = api.handle("GET", path, "");
        CHECK(r.status == expect);
        return json::parse(r.body, nullptr, false);
    }
    NmosResponse patch(const std::string& path, const json& body) {
        return api.handle("PATCH", path, body.dump());
    }
};

const std::string kNode = "/x-nmos/node/v1.3/";
const std::string kConn = "/x-nmos/connection/v1.1/single/";

} // namespace

TEST_CASE("UUID: stabil, Aufbau, verschiedene Namen") {
    const std::string a = makeUuid("node:x");
    CHECK(a == makeUuid("node:x"));
    CHECK(a != makeUuid("node:y"));
    CHECK(std::regex_match(
        a, std::regex("[0-9a-f]{8}-[0-9a-f]{4}-5[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}")));
    CHECK(std::regex_match(nmosTimestamp(), std::regex("[0-9]+:[0-9]+")));
}

TEST_CASE("DNS-SD: Antwort enthält PTR, SRV, TXT, A; Fragen werden erkannt") {
    DnsSdService s;
    s.instance = "st2110-monitor";
    s.host = "messplatz";
    s.ipv4 = {192, 168, 1, 50};
    s.port = 8091;
    s.txt = {"api_proto=http", "api_ver=v1.3", "api_auth=false"};
    const auto msg = buildDnsSdResponse(s, 120);
    const auto records = parseDnsRecords(msg.data(), msg.size());
    REQUIRE(records.size() == 5);
    CHECK(records[1].name == "_nmos-node._tcp.local");
    CHECK(records[1].type == kDnsTypePtr);
    CHECK(records[1].target == "st2110-monitor._nmos-node._tcp.local");
    CHECK(records[2].type == kDnsTypeSrv);
    CHECK(records[2].target == "messplatz.local");
    CHECK(records[2].rdata[4] == (8091 >> 8));
    CHECK(records[3].type == kDnsTypeTxt);
    CHECK(records[3].rdata[0] == 14); // "api_proto=http"
    CHECK(records[4].type == kDnsTypeA);
    CHECK(records[4].rdata == std::vector<uint8_t>{192, 168, 1, 50});
    CHECK(records[1].ttl == 120);
    CHECK(buildDnsSdResponse(s, 0).size() == msg.size()); // Abmeldung: gleiche Records, TTL 0

    const auto q = buildDnsQuery("_NMOS-node._tcp.local", kDnsTypePtr, true);
    const auto questions = parseDnsQuestions(q.data(), q.size());
    REQUIRE(questions.size() == 1);
    CHECK(questions[0].name == "_nmos-node._tcp.local");
    CHECK(questions[0].unicastResponse);
    CHECK(dnsSdQuestionMatches(s, questions[0]));
    const auto other = buildDnsQuery("_http._tcp.local", kDnsTypePtr);
    CHECK_FALSE(dnsSdQuestionMatches(s, parseDnsQuestions(other.data(), other.size())[0]));
    CHECK(dnsSdQuestionMatches(s, DnsQuestion{"messplatz.local", kDnsTypeA, false}));
    // Antworten sind keine Fragen
    CHECK(parseDnsQuestions(msg.data(), msg.size()).empty());
    CHECK(parseDnsQuestions(q.data(), 5).empty());
}

TEST_CASE("NMOS Node API: Ressourcen, Verweise und Versionen") {
    Fixture f;
    auto root = f.get("/x-nmos/");
    CHECK(root == json::array({"node/", "connection/"}));
    CHECK(f.get("/x-nmos/node/") == json::array({"v1.3/"}));

    const auto self = f.get(kNode + "self");
    CHECK(self["api"]["versions"][0] == "v1.3");
    CHECK(self["api"]["endpoints"][0]["host"] == "192.168.1.50");
    CHECK(self["interfaces"][0]["chassis_id"] == "aa-bb-cc-dd-ee-ff");
    CHECK(std::regex_match(self["id"].get<std::string>(), std::regex("[0-9a-f-]{36}")));

    // ohne Testsender: nur Empfänger-Gerät, 10 Empfänger (5 Arten × 2)
    CHECK(f.get(kNode + "senders").empty());
    CHECK(f.get(kNode + "receivers").size() == 10);
    auto devices = f.get(kNode + "devices");
    REQUIRE(devices.size() == 2);

    std::string id, error;
    FlowConfig video;
    REQUIRE(parseFlowSpec(Media::Video, "239.211.0.1:20000,format=1920x1080i50,pt=96", video, error));
    REQUIRE(f.sender.add(video, false, id, error));
    FlowConfig audio;
    REQUIRE(parseFlowSpec(Media::Audio, "239.211.1.1:30000,format=L24/48000/2", audio, error));
    REQUIRE(f.sender.add(audio, false, id, error));

    const auto senders = f.get(kNode + "senders");
    REQUIRE(senders.size() == 2);
    CHECK(senders[0]["transport"] == "urn:x-nmos:transport:rtp.mcast");
    CHECK(senders[0]["subscription"]["active"] == false);
    CHECK(senders[0]["manifest_href"].get<std::string>().find("/transportfile") != std::string::npos);

    const auto flows = f.get(kNode + "flows");
    REQUIRE(flows.size() == 2);
    CHECK(flows[0]["media_type"] == "video/raw");
    CHECK(flows[0]["interlace_mode"] == "interlaced_tff");
    CHECK(flows[0]["grain_rate"]["numerator"] == 25);
    CHECK(flows[0]["components"].size() == 3);
    CHECK(flows[0]["components"][1]["width"] == 960);
    CHECK(flows[1]["media_type"] == "audio/L24");
    CHECK(flows[1]["sample_rate"]["numerator"] == 48000);
    const auto sources = f.get(kNode + "sources");
    CHECK(sources[1]["channels"].size() == 2);
    CHECK(sources[0]["format"] == "urn:x-nmos:format:video");
    CHECK(flows[0]["source_id"] == sources[0]["id"]);
    CHECK(senders[0]["flow_id"] == flows[0]["id"]);

    // Gerät führt die Sender auf
    devices = f.get(kNode + "devices");
    CHECK(devices[0]["senders"].size() == 2);

    // einzelne Ressource, unbekannte ID, Version ändert sich nur bei Änderung
    const std::string sid = senders[0]["id"];
    const auto one = f.get(kNode + "senders/" + sid);
    CHECK(one["version"] == senders[0]["version"]);
    f.get(kNode + "senders/00000000-0000-5000-8000-000000000000", 404);
    f.get(kNode + "nonsense", 404);
    CHECK(f.api.handle("POST", kNode + "senders", "{}").status == 405);
}

TEST_CASE("NMOS IS-05: Sender starten, stoppen, Ziel ändern, Transportdatei") {
    Fixture f;
    std::string id, error;
    FlowConfig video;
    REQUIRE(parseFlowSpec(Media::Video, "239.211.0.1:20000,format=1920x1080p50", video, error));
    REQUIRE(f.sender.add(video, false, id, error));
    const std::string sid = f.get(kNode + "senders")[0]["id"];
    const std::string base = kConn + "senders/" + sid + "/";

    CHECK(f.get(kConn + "senders") == json::array({sid + "/"}));
    CHECK(f.get(base).size() == 5);
    CHECK(f.get(base + "transporttype") == "urn:x-nmos:transport:rtp.mcast");
    CHECK(f.get(base + "constraints").size() == 1);
    CHECK(f.get(base + "active")["master_enable"] == false);
    const auto sdp = f.api.handle("GET", base + "transportfile", "");
    CHECK(sdp.status == 200);
    CHECK(sdp.contentType == "application/sdp");
    CHECK(sdp.body.find("raw/90000") != std::string::npos);

    // Staged ändern, ohne zu aktivieren: Sender bleibt gestoppt
    auto r =
        f.patch(base + "staged", {{"master_enable", true},
                                  {"transport_params", json::array({json{{"destination_port", 20002}}})}});
    CHECK(r.status == 200);
    CHECK(f.sender.list()[0].state == TxState::Stopped);
    CHECK(f.get(base + "staged")["transport_params"][0]["destination_port"] == 20002);

    // Aktivieren: Ziel wird übernommen, Sender startet
    r = f.patch(base + "staged", {{"activation", {{"mode", "activate_immediate"}}}});
    REQUIRE(r.status == 200);
    const auto body = json::parse(r.body);
    CHECK(body["activation"]["mode"] == "activate_immediate");
    CHECK(body["activation"]["activation_time"].is_string());
    CHECK(f.sender.list()[0].flow.primary().udpPort == 20002);
    for (int i = 0; i < 400 && f.sender.list()[0].state != TxState::Sending; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(f.sender.list()[0].state == TxState::Sending);
    CHECK(f.get(base + "active")["master_enable"] == true);
    CHECK(f.get(kNode + "senders/" + sid)["subscription"]["active"] == true);

    // Stoppen
    r = f.patch(base + "staged",
                {{"master_enable", false}, {"activation", {{"mode", "activate_immediate"}}}});
    CHECK(r.status == 200);
    CHECK(f.sender.list()[0].state == TxState::Stopped);

    // Fehler: ungültige Adresse, geplante Aktivierung, kaputtes JSON, unbekannte ID
    CHECK(f.patch(base + "staged", {{"transport_params", json::array({json{{"destination_ip", "kein-ip"}}})}})
              .status == 400);
    CHECK(f.patch(base + "staged", {{"transport_params", json::array({json::object(), json::object()})}})
              .status == 400);
    CHECK(f.patch(base + "staged", {{"activation", {{"mode", "activate_scheduled_relative"}}}}).status ==
          501);
    CHECK(f.api.handle("PATCH", base + "staged", "{kaputt").status == 400);
    CHECK(f.api.handle("DELETE", base + "staged", "").status == 405);
    f.get(kConn + "senders/00000000-0000-5000-8000-000000000000/active", 404);
}

TEST_CASE("NMOS IS-05: Empfänger legt Flow an und entfernt ihn") {
    Fixture f;
    const auto receivers = f.get(kNode + "receivers");
    std::string video, audio;
    for (const auto& r : receivers) {
        if (r["format"] == "urn:x-nmos:format:video" && r["caps"]["media_types"][0] == "video/raw" &&
            video.empty()) {
            video = r["id"];
        }
        if (r["format"] == "urn:x-nmos:format:audio" && audio.empty()) {
            audio = r["id"];
        }
    }
    REQUIRE_FALSE(video.empty());
    const std::string base = kConn + "receivers/" + video + "/";
    CHECK(f.get(base + "active")["master_enable"] == false);
    CHECK(f.get(base).size() == 4); // kein transportfile

    // Aktivieren ohne Adresse scheitert
    auto r =
        f.patch(base + "staged", {{"master_enable", true}, {"activation", {{"mode", "activate_immediate"}}}});
    CHECK(r.status == 400);
    CHECK(f.hub.flows().empty());

    // Aktivieren mit Parametern
    r = f.patch(base + "staged",
                {{"master_enable", true},
                 {"sender_id", "11111111-1111-5111-8111-111111111111"},
                 {"transport_params",
                  json::array({json{{"multicast_ip", "239.100.0.7"}, {"destination_port", 20000}}})},
                 {"activation", {{"mode", "activate_immediate"}}}});
    REQUIRE(r.status == 200);
    REQUIRE(f.hub.flows().size() == 1);
    CHECK(f.hub.flows()[0]->config().primary().ip == "239.100.0.7");
    auto active = f.get(base + "active");
    CHECK(active["master_enable"] == true);
    CHECK(active["transport_params"][0]["multicast_ip"] == "239.100.0.7");
    CHECK(active["sender_id"] == "11111111-1111-5111-8111-111111111111");
    CHECK(active["transport_file"]["data"].get<std::string>().find("raw/90000") != std::string::npos);
    CHECK(f.get(kNode + "receivers/" + video)["subscription"]["active"] == true);

    // Ersetzen über transport_file (SDP eines Testsenders)
    FlowConfig tx;
    std::string error;
    REQUIRE(parseFlowSpec(Media::Video, "239.100.0.9:20000,format=1280x720p50", tx, error));
    const std::string sdp = flowToSdp(tx, "192.168.1.9");
    r = f.patch(base + "staged", {{"master_enable", true},
                                  {"transport_file", {{"data", sdp}, {"type", "application/sdp"}}},
                                  {"activation", {{"mode", "activate_immediate"}}}});
    REQUIRE(r.status == 200);
    REQUIRE(f.hub.flows().size() == 1);
    CHECK(f.hub.flows()[0]->config().primary().ip == "239.100.0.9");

    // Ton-SDP an Video-Empfänger: abgelehnt
    FlowConfig a;
    REQUIRE(parseFlowSpec(Media::Audio, "239.100.0.10:30000", a, error));
    r = f.patch(base + "staged",
                {{"master_enable", true},
                 {"transport_file", {{"data", flowToSdp(a, "")}, {"type", "application/sdp"}}},
                 {"activation", {{"mode", "activate_immediate"}}}});
    CHECK(r.status == 400);

    // Deaktivieren
    r = f.patch(base + "staged",
                {{"master_enable", false}, {"activation", {{"mode", "activate_immediate"}}}});
    CHECK(r.status == 200);
    CHECK(f.hub.flows().empty());
    CHECK(f.get(base + "active")["master_enable"] == false);

    // In der Oberfläche entfernter Flow: Empfänger meldet sich als inaktiv
    r = f.patch(base + "staged", {{"master_enable", true},
                                  {"transport_file", {{"data", sdp}, {"type", "application/sdp"}}},
                                  {"activation", {{"mode", "activate_immediate"}}}});
    REQUIRE(r.status == 200);
    f.hub.removeFlow(f.hub.flows()[0]->id());
    CHECK(f.get(kNode + "receivers/" + video)["subscription"]["active"] == false);
}

TEST_CASE("NMOS: ohne Testsender und Controller gibt es keine Sender und Empfänger") {
    HubConfig hc;
    MonitorHub hub(hc);
    NmosConfig c;
    c.host = "10.0.0.1";
    NmosApi api(c, hub, nullptr, nullptr);
    CHECK(api.receiverCount() == 0);
    CHECK(json::parse(api.handle("GET", "/x-nmos/node/v1.3/devices", "").body).empty());
    CHECK(api.handle("GET", "/x-nmos/node/v1.3/self", "").status == 200);
    CHECK(api.handle("OPTIONS", "/anything", "").status == 200);
    CHECK(api.handle("GET", "/other", "").status == 404);
}

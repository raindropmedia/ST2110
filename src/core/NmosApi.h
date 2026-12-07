#pragma once

#include "core/FlowController.h"
#include "core/MonitorHub.h"
#include "core/TestSender.h"

#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace st2110 {

struct NmosInterface {
    std::string name;
    std::string mac; // "aa-bb-cc-dd-ee-ff" (IS-04: chassis_id und port_id)
};

struct NmosConfig {
    std::string label = "st2110-monitor";
    std::string host; // angekündigte IPv4-Adresse des Knotens (Teil der hrefs)
    uint16_t port = 8091;
    std::string registryUrl; // "http://host:port" der Registry, "auto" (mDNS-Suche) oder leer
    std::string seed;        // Maschinenkennung für stabile UUIDs
    std::vector<NmosInterface> interfaces;
    unsigned receiversPerKind = 2;
};

struct NmosResponse {
    int status = 200;
    std::string contentType = "application/json";
    std::string body;
};

// NMOS-Knoten ohne Registry (AMWA IS-04 v1.3 Node API im Peer-to-Peer-Betrieb, IS-05 v1.1 Connection API):
//   /x-nmos/node/v1.3/{self,devices,sources,flows,senders,receivers}[/<id>]
//   /x-nmos/connection/v1.1/single/{senders,receivers}/<id>/{constraints,staged,active,transporttype}
//   /x-nmos/connection/v1.1/single/senders/<id>/transportfile
// Sender sind die Testsender (Quelle und Flow je Sender, Format aus der Konfiguration), Empfänger feste
// Messplätze je Flow-Art (Video, Ton, Daten, JPEG XS, ST 2022-6; je receiversPerKind Stück): Aktivieren legt
// einen überwachten Flow an (aus transport_file bzw. transport_params), Deaktivieren entfernt ihn.
// Aktivierung nur sofort (activate_immediate); geplante Aktivierung antwortet 501. Ein Gleis (kein ST
// 2022-7). Die Klasse kennt keine Sockets: handle() liefert Status und Inhalt (testbar), NmosServer bindet
// sie an HTTP.
class NmosApi {
  public:
    // testSender und controller dürfen nullptr sein (dann gibt es keine Sender bzw. Empfänger).
    NmosApi(NmosConfig config, MonitorHub& hub, FlowController* controller, TestSender* testSender);

    NmosResponse handle(const std::string& method, const std::string& path, const std::string& body);

    // Alle Ressourcen in Registrierungsreihenfolge (Knoten, Geräte, Quellen, Flows, Sender, Empfänger) mit
    // Art
    // ("node" … "receiver"), UUID und JSON (inkl. version); für die IS-04 Registration API.
    struct Resource {
        std::string type;
        std::string id;
        nlohmann::json data;
    };
    std::vector<Resource> registrationResources();
    const std::string& nodeId() const { return nodeId_; }

    // Anzahl der angebotenen Empfänger (0 ohne Controller)
    size_t receiverCount() const { return slots_.size(); }

  private:
    struct Slot {
        std::string kind; // video, audio, anc, jxs, hbrmt
        unsigned index = 1;
        std::string id;
        std::string label;
    };
    struct RxState {
        std::string flowId; // überwachter Flow im Hub
        nlohmann::json senderId = nullptr;
        std::string sdp;
        FlowConfig flow;
    };

    void stamp(nlohmann::json& resource);
    std::string base() const;
    nlohmann::json selfJson();
    nlohmann::json devicesJson();
    nlohmann::json sourcesJson();
    nlohmann::json flowsJson();
    nlohmann::json sendersJson();
    nlohmann::json receiversJson();
    nlohmann::json senderJson(const TxEntryInfo& info);
    nlohmann::json receiverJson(const Slot& slot);

    NmosResponse nodeApi(const std::string& method, const std::vector<std::string>& parts);
    NmosResponse connectionApi(const std::string& method, const std::vector<std::string>& parts,
                               const std::string& body);

    // IS-05
    nlohmann::json senderActive(const TxEntryInfo& info) const;
    nlohmann::json receiverActive(const Slot& slot);
    NmosResponse patchSender(const TxEntryInfo& info, const nlohmann::json& body);
    NmosResponse patchReceiver(const Slot& slot, const nlohmann::json& body);
    bool receiverIsActive(const Slot& slot, RxState** state);

    std::vector<TxEntryInfo> senderList() const;
    std::optional<TxEntryInfo> findSender(const std::string& uuid) const;
    const Slot* findSlot(const std::string& uuid) const;
    std::string senderUuid(const std::string& txId) const;

    NmosConfig config_;
    MonitorHub& hub_;
    FlowController* controller_;
    TestSender* testSender_;
    std::vector<Slot> slots_;
    std::string nodeId_;
    std::string txDeviceId_;
    std::string rxDeviceId_;

    std::mutex mutex_;
    struct Stamp {
        std::string hash;
        std::string version;
    };
    std::map<std::string, Stamp> stamps_;
    std::map<std::string, nlohmann::json> staged_; // je Sender/Empfänger (UUID)
    std::map<std::string, RxState> rx_;            // je Empfänger (UUID)
};

} // namespace st2110

#pragma once

#include "core/NmosApi.h"
#include "core/NmosRegistrar.h"
#include "nmos/MdnsResponder.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

namespace httplib {
class Server;
}

namespace st2110 {

// HTTP-Server für NmosApi (eigener Port, Vorgabe 8091) und mDNS-Ankündigung _nmos-node._tcp (IS-04
// Peer-to-Peer, api_ver=v1.3). Ohne Anmeldung (NMOS ohne IS-10): nur im Messnetz betreiben.
class NmosServer {
  public:
    NmosServer(NmosConfig config, MonitorHub& hub, FlowController* controller, TestSender* testSender);
    ~NmosServer();
    NmosServer(const NmosServer&) = delete;
    NmosServer& operator=(const NmosServer&) = delete;

    // bindHost: Adresse zum Lauschen; advertise: Adresse in den hrefs und im A-Record (leer: Adresse der
    // Schnittstelle mit der Standardroute). mDNS-Fehler sind nur ein Hinweis (warning).
    bool start(const std::string& bindHost, std::string& error, std::string& warning);
    void stop();
    const NmosConfig& config() const { return config_; }

    // Zustand der Registrierung für die Anzeige: "aus" (ohne --nmos-registry), "registriert", "nicht
    // registriert".
    std::string registrationState() const;

  private:
    void startMdns();
    class HttpClient;
    class SwitchableHttp;

    NmosConfig config_;
    std::unique_ptr<NmosApi> api_;
    MonitorHub& hub_;
    FlowController* controller_;
    TestSender* testSender_;
    std::unique_ptr<httplib::Server> server_;
    DnsSdService service_;
    std::mutex mdnsMutex_;
    std::unique_ptr<MdnsResponder> mdns_;
    std::unique_ptr<SwitchableHttp> registryHttp_;
    std::unique_ptr<NmosRegistrar> registrar_;
    std::atomic<bool> registered_{false};
    std::atomic<bool> stopping_{false};
    std::thread registrarThread_;
    std::thread thread_;
};

} // namespace st2110

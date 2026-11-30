#pragma once

#include "core/NmosApi.h"

#include <functional>
#include <map>
#include <string>

namespace st2110 {

// HTTP-Zugriff auf die Registry (für Tests austauschbar). Liefert den Statuscode, -1 bei Verbindungsfehlern.
class RegistryHttp {
  public:
    virtual ~RegistryHttp() = default;
    virtual int send(const std::string& method, const std::string& path, const std::string& body,
                     std::string& response) = 0;
};

// Registrierung des Knotens bei einer Registry (AMWA IS-04 Registration API v1.3, "registered operation"):
// Ressourcen in der Reihenfolge Knoten → Geräte → Quellen → Flows → Sender → Empfänger per POST anlegen,
// Änderungen (neue "version") erneut senden, verschwundene Ressourcen per DELETE entfernen, alle 5 s ein
// Heartbeat (POST /health/nodes/<id>). Antwortet die Registry auf den Heartbeat mit 404 (oder ist sie weg),
// beginnt der Ablauf mit der Registrierung des Knotens von vorn. step() hat keine Sockets und keine Threads:
// der Aufrufer (NmosServer) ruft es etwa einmal je Sekunde auf.
class NmosRegistrar {
  public:
    NmosRegistrar(NmosApi& api, RegistryHttp& http);

    // nowSec: monotone Zeit in Sekunden
    void step(double nowSec);
    // Meldet den Knoten ab (DELETE; die Registry entfernt alle seine Ressourcen).
    void unregister();

    bool registered() const { return registered_; }
    const std::string& lastError() const { return lastError_; }
    // Wird aufgerufen, wenn der Knoten registriert bzw. nicht mehr registriert ist (Peer-to-Peer-Ankündigung
    // pausiert bzw. wieder an).
    void onStateChange(std::function<void(bool)> callback) { onChange_ = std::move(callback); }

    static constexpr double kHeartbeatSec = 5.0;
    static std::string resourcePath(const std::string& type); // "sender" -> "senders"

  private:
    void setRegistered(bool value);
    bool post(const NmosApi::Resource& r);

    NmosApi& api_;
    RegistryHttp& http_;
    bool registered_ = false;
    double lastHeartbeat_ = -1e9;
    std::map<std::string, std::pair<std::string, std::string>> known_; // id → (Art, version)
    std::string lastError_;
    std::function<void(bool)> onChange_;
};

} // namespace st2110

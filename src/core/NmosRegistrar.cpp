#include "core/NmosRegistrar.h"

namespace st2110 {

namespace {
const char* kBase = "/x-nmos/registration/v1.3";
}

NmosRegistrar::NmosRegistrar(NmosApi& api, RegistryHttp& http) : api_(api), http_(http) {}

std::string NmosRegistrar::resourcePath(const std::string& type) {
    return type + "s";
}

void NmosRegistrar::setRegistered(bool value) {
    if (registered_ == value) {
        return;
    }
    registered_ = value;
    if (onChange_) {
        onChange_(value);
    }
}

bool NmosRegistrar::post(const NmosApi::Resource& r) {
    nlohmann::json body{{"type", r.type}, {"data", r.data}};
    std::string response;
    const int status = http_.send("POST", std::string(kBase) + "/resource", body.dump(), response);
    if (status == 200 || status == 201) {
        known_[r.id] = {r.type, r.data.value("version", std::string{})};
        return true;
    }
    lastError_ = status < 0
                     ? "Registry nicht erreichbar"
                     : "Registry lehnt " + r.type + " " + r.id + " ab (HTTP " + std::to_string(status) + ")";
    return false;
}

void NmosRegistrar::step(double now) {
    const auto resources = api_.registrationResources();

    // Der Knoten kommt zuerst; ohne ihn lehnt die Registry alles andere ab.
    if (!registered_) {
        known_.clear();
        if (!post(resources.front())) {
            return;
        }
        lastHeartbeat_ = now;
        lastError_.clear();
        setRegistered(true);
    }

    // neue und geänderte Ressourcen
    for (const auto& r : resources) {
        const auto it = known_.find(r.id);
        if (it != known_.end() && it->second.second == r.data.value("version", std::string{})) {
            continue;
        }
        if (!post(r)) {
            if (lastError_ == "Registry nicht erreichbar") {
                setRegistered(false);
                return;
            }
            // Eine abgelehnte Ressource blockiert die übrigen nicht; sie wird beim nächsten Schritt
            // wiederholt.
        }
    }

    // verschwundene Ressourcen in umgekehrter Reihenfolge der Abhängigkeiten
    std::vector<std::pair<std::string, std::string>> gone;
    for (const auto& [id, info] : known_) {
        bool present = false;
        for (const auto& r : resources) {
            if (r.id == id) {
                present = true;
                break;
            }
        }
        if (!present) {
            gone.emplace_back(info.first, id);
        }
    }
    for (const char* type : {"receiver", "sender", "flow", "source", "device"}) {
        for (const auto& [t, id] : gone) {
            if (t != type) {
                continue;
            }
            std::string response;
            const int status = http_.send(
                "DELETE", std::string(kBase) + "/resource/" + resourcePath(t) + "/" + id, "", response);
            if (status == 204 || status == 404) {
                known_.erase(id);
            }
        }
    }

    // Heartbeat
    if (now - lastHeartbeat_ >= kHeartbeatSec) {
        std::string response;
        const int status =
            http_.send("POST", std::string(kBase) + "/health/nodes/" + api_.nodeId(), "", response);
        if (status == 200) {
            lastHeartbeat_ = now;
            lastError_.clear();
        } else {
            lastError_ = status < 0 ? "Registry nicht erreichbar"
                                    : "Heartbeat abgelehnt (HTTP " + std::to_string(status) + ")";
            // 404: die Registry kennt den Knoten nicht mehr (abgelaufen); neu registrieren.
            setRegistered(false);
        }
    }
}

void NmosRegistrar::unregister() {
    if (!registered_) {
        return;
    }
    std::string response;
    http_.send("DELETE", std::string(kBase) + "/resource/nodes/" + api_.nodeId(), "", response);
    known_.clear();
    setRegistered(false);
}

} // namespace st2110

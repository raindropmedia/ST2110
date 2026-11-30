#pragma once

#include "core/RegistryDirectory.h"

#include <atomic>
#include <optional>
#include <string>

namespace st2110 {

// Sucht NMOS-Registries per Multicast-DNS (Frage nach _nmos-register._tcp.local, danach Nachfragen nach SRV,
// TXT und A). Blockiert bis zu timeoutSec; localIp (leer: Standardschnittstelle) bestimmt die Schnittstelle
// der Anfrage. Die Antworten kommen unicast an den Absenderport der Anfrage (RFC 6762 Abschnitt 6.7). stop
// wird zwischendurch geprüft und bricht die Suche ab.
std::optional<RegistryCandidate> browseNmosRegistry(const std::string& localIp, const std::string& apiVersion,
                                                    double timeoutSec, const std::atomic<bool>& stop,
                                                    std::string& error);

} // namespace st2110

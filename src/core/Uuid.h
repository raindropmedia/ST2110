#pragma once

#include <string>

namespace st2110 {

// Stabile UUID (Version 5 im Aufbau, aber mit FNV-1a statt SHA-1) aus einem Namen: gleiche Eingabe, gleiche
// UUID; so behalten NMOS-Ressourcen ihre Kennung über Neustarts hinweg. Keine Zufallswerte, keine Sicherheit.
std::string makeUuid(const std::string& name);

// Zeitstempel für IS-04-Versionen: TAI als "Sekunden:Nanosekunden" (UTC + 37 s).
std::string nmosTimestamp();

} // namespace st2110

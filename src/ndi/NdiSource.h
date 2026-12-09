#pragma once

#include "core/MonitorHub.h"
#include "core/TestSender.h"

#include <memory>
#include <string>
#include <vector>

namespace st2110 {

// NDI über das NDI SDK 6 (Kernel-Netzwerk, nicht DPDK; der Messplatz läuft dafür im Verwaltungsnetz).
// Wird nur mit SDK gebaut (CMake findet Processing.NDI.Lib.h und libndi, Definition ST2110_WITH_NDI); ohne
// SDK liefert create() nullptr mit Hinweis, und der Rest des Programms bleibt unberührt.
//   • Quellensuche: eine Suchinstanz meldet die gefundenen Quellen dem Hub (Liste in der Oberfläche).
//   • Empfang: je überwachtem NDI-Flow ein Empfänger mit eigenem Thread; Bilder (UYVY/BGRA), Ton (float),
//     Zähler und Warteschlangen des SDK gehen an den FlowMonitor, auf Anforderung auch die Vorschau.
//   • Testsender: Testbild (UYVY) und Testton (float) als NDI-Quelle; der Zeitcode kommt auf Wunsch aus der
//     lokalen Uhr, damit ein Empfänger Versatz und Jitter messen kann.
// Die Anbindung ist nach der dokumentierten API des SDK geschrieben und noch nicht gegen die echte Bibliothek
// gelaufen.
class NdiSystem {
  public:
    // extraIps: kommagetrennte Adressen, die zusätzlich abgefragt werden (Quellen außerhalb des
    // mDNS-Bereichs)
    static std::unique_ptr<NdiSystem> create(MonitorHub& hub, const std::string& extraIps,
                                             std::string& error);
    ~NdiSystem();
    NdiSystem(const NdiSystem&) = delete;
    NdiSystem& operator=(const NdiSystem&) = delete;

    // Startet den Empfänger für den (schon im Hub angelegten) Flow.
    bool addReceiver(const std::shared_ptr<FlowMonitor>& monitor, std::string& error);
    void removeReceiver(const std::string& flowId);

    // Testsender (NdiFlow mit Format und Ton); die Sitzung sendet bis zum Zerstören.
    std::unique_ptr<TxBackend::Session> openSender(const FlowConfig& flow, std::string& error);

    // true, wenn dieses Programm mit dem NDI SDK gebaut wurde
    static bool compiledIn();

  private:
    NdiSystem();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace st2110

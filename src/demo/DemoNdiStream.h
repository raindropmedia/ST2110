#pragma once

#include "core/FlowMonitor.h"
#include "core/LevelCheckPool.h"

#include <atomic>
#include <memory>
#include <thread>

namespace st2110 {

// Simulierter NDI-Empfang für die Demo: speist einen NdiFlow des Hubs in Echtzeit (Bilder im Takt der
// Bildrate des Testsenders, Sendezeitstempel mit Versatz und Jitter, Ton, Zähler, Vorschau). Bei gesetztem
// glitch kommen Bilder verspätet und der Empfänger verwirft einzelne (Lehre, Vorführung). Messbilder
// (Waveform, Vektorskop) entstehen in einem eigenen Thread aus dem Testbild als UYVY 8 Bit, wie das SDK es
// liefert; bei gesetztem levelFault mit gezielten Pegelfehlern.
class DemoNdiStream {
  public:
    DemoNdiStream(std::shared_ptr<FlowMonitor> monitor, const std::atomic<bool>* glitch,
                  const std::atomic<bool>* levelFault = nullptr, LevelCheckPool* levelPool = nullptr);
    ~DemoNdiStream();
    DemoNdiStream(const DemoNdiStream&) = delete;
    DemoNdiStream& operator=(const DemoNdiStream&) = delete;

    const std::string& flowId() const { return monitor_->id(); }

  private:
    void run();
    void runScope();
    void runLevels();

    std::shared_ptr<FlowMonitor> monitor_;
    const std::atomic<bool>* glitch_;
    const std::atomic<bool>* levelFault_;
    LevelCheckPool* levelPool_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    std::thread scopeThread_;
    std::thread levelThread_;
};

} // namespace st2110

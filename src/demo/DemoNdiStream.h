#pragma once

#include "core/FlowMonitor.h"

#include <atomic>
#include <memory>
#include <thread>

namespace st2110 {

// Simulierter NDI-Empfang für die Demo: speist einen NdiFlow des Hubs in Echtzeit (Bilder im Takt der
// Bildrate des Testsenders, Sendezeitstempel mit Versatz und Jitter, Ton, Zähler, Vorschau). Bei gesetztem
// glitch kommen Bilder verspätet und der Empfänger verwirft einzelne (Lehre, Vorführung).
class DemoNdiStream {
  public:
    DemoNdiStream(std::shared_ptr<FlowMonitor> monitor, const std::atomic<bool>* glitch);
    ~DemoNdiStream();
    DemoNdiStream(const DemoNdiStream&) = delete;
    DemoNdiStream& operator=(const DemoNdiStream&) = delete;

    const std::string& flowId() const { return monitor_->id(); }

  private:
    void run();

    std::shared_ptr<FlowMonitor> monitor_;
    const std::atomic<bool>* glitch_;
    std::atomic<bool> stop_{false};
    std::thread thread_;
};

} // namespace st2110

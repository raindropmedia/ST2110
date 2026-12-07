#include "web/WebServer.h"

#include "core/ScopeMonitor.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <httplib.h>

namespace st2110 {

using nlohmann::json;

namespace {

void sendJson(httplib::Response& res, const json& body, int status = 200) {
    res.status = status;
    res.set_header("Cache-Control", "no-store");
    res.set_content(body.dump(), "application/json; charset=utf-8");
}

} // namespace

WebServer::WebServer(MonitorHub& hub, FlowController* controller, TestSender* testSender, json info,
                     std::string webuiDir, std::optional<DemoControl> demo)
    : hub_(hub), controller_(controller), testSender_(testSender), info_(std::move(info)),
      webuiDir_(std::move(webuiDir)), demo_(std::move(demo)), server_(std::make_unique<httplib::Server>()) {}

WebServer::~WebServer() {
    stop();
}

bool WebServer::start(const std::string& host, uint16_t port, std::string& error) {
    if (!std::filesystem::exists(std::filesystem::path(webuiDir_) / "index.html")) {
        error = "Web-Oberfläche nicht gefunden: " + webuiDir_ + "/index.html (--webui angeben)";
        return false;
    }
    auto& s = *server_;
    // no-cache: Der Browser fragt jede Datei per ETag erneut an. Sonst hält er nach einem Update eine alte
    // app.js im Cache, die nicht zur neuen index.html passt.
    if (!s.set_mount_point("/", webuiDir_, {{"Cache-Control", "no-cache"}})) {
        error = "Ordner der Web-Oberfläche nicht lesbar: " + webuiDir_;
        return false;
    }
    // Ohne TCP_NODELAY wartet der zweite Teil jeder Antwort auf das verzögerte ACK des Browsers (~40 ms,
    // Nagle-Algorithmus); das begrenzte die Vorschau auf rund 23 Bilder/s.
    s.set_tcp_nodelay(true);
    s.set_default_headers({{"X-Content-Type-Options", "nosniff"}, {"Referrer-Policy", "no-referrer"}});

    s.Get("/api/info", [this](const httplib::Request&, httplib::Response& res) {
        json info = info_;
        info["demo"] = demo_.has_value();
        sendJson(res, info);
    });
    s.Get("/api/snapshot", [this](const httplib::Request& req, httplib::Response& res) {
        double window = 60.0;
        if (req.has_param("window")) {
            try {
                window = std::clamp(std::stod(req.get_param_value("window")), 1.0, 240.0);
            } catch (const std::exception&) {
                sendJson(res, json{{"error", "window muss eine Zahl sein"}}, 400);
                return;
            }
        }
        sendJson(res,
                 hub_.snapshot(req.has_param("flow") ? req.get_param_value("flow") : std::string{}, window));
    });
    s.Get("/api/system", [this](const httplib::Request&, httplib::Response& res) {
        if (!systemInfo_) {
            sendJson(res, json{{"available", false}});
            return;
        }
        // ethtool -m liest das Modul über I2C und dauert; höchstens alle 5 s neu abfragen.
        std::lock_guard lock(systemMutex_);
        const auto now = std::chrono::steady_clock::now();
        if (systemCache_.is_null() || now - systemCacheTime_ > std::chrono::seconds(5)) {
            systemCache_ = systemInfo_();
            systemCacheTime_ = std::chrono::steady_clock::now();
        }
        sendJson(res, systemCache_);
    });
    s.Post("/api/reset", [this](const httplib::Request&, httplib::Response& res) {
        hub_.reset();
        sendJson(res, json{{"ok", true}});
    });
    s.Get("/api/flows",
          [this](const httplib::Request&, httplib::Response& res) { sendJson(res, hub_.flowsJson()); });
    s.Post("/api/flows", [this](const httplib::Request& req, httplib::Response& res) {
        if (controller_ == nullptr) {
            sendJson(res, json{{"error", "Flows lassen sich hier nicht hinzufügen"}}, 409);
            return;
        }
        const json body = json::parse(req.body, nullptr, false);
        if (body.is_discarded() || !body.is_object()) {
            sendJson(res, json{{"error", "JSON-Objekt erwartet"}}, 400);
            return;
        }
        std::vector<FlowConfig> flows;
        std::vector<std::string> errors;
        if (body.contains("spec") && body["spec"].is_string()) {
            const std::string kind = body.value("kind", "");
            if (kind != "video" && kind != "audio" && kind != "anc" && kind != "hbrmt" && kind != "jxs" &&
                kind != "ndi") {
                sendJson(res, json{{"error", "kind muss video, audio, anc, jxs, ndi oder hbrmt sein"}}, 400);
                return;
            }
            FlowConfig flow;
            std::string error;
            const Media media = kind == "video"   ? Media::Video
                                : kind == "audio" ? Media::Audio
                                : kind == "anc"   ? Media::Anc
                                : kind == "jxs"   ? Media::Jxs
                                : kind == "ndi"   ? Media::Ndi
                                                  : Media::Hbrmt;
            if (!parseFlowSpec(media, body["spec"].get<std::string>(), flow, error)) {
                sendJson(res, json{{"error", error}}, 400);
                return;
            }
            flows.push_back(flow);
        } else if (body.contains("sdp") && body["sdp"].is_string()) {
            flows = flowsFromSdp(body["sdp"].get<std::string>(), errors);
        } else if (body.contains("sap") && body["sap"].is_string()) {
            const std::string sdp = hub_.announcedSdp(body["sap"].get<std::string>());
            if (sdp.empty()) {
                sendJson(res, json{{"error", "Ankündigung nicht (mehr) vorhanden"}}, 404);
                return;
            }
            flows = flowsFromSdp(sdp, errors);
        } else {
            sendJson(res, json{{"error", "Erwartet spec+kind, sdp oder sap"}}, 400);
            return;
        }
        json ids = json::array();
        for (const auto& flow : flows) {
            std::string error;
            const std::string id = controller_->addFlow(flow, error);
            if (id.empty()) {
                errors.push_back((flow.label.empty() ? flow.primary().ip : flow.label) + ": " + error);
            } else {
                ids.push_back(id);
            }
        }
        sendJson(res, json{{"ids", ids}, {"errors", errors}}, ids.empty() ? 400 : 200);
    });
    s.Delete(R"(/api/flows/([A-Za-z0-9_-]+))", [this](const httplib::Request& req, httplib::Response& res) {
        if (controller_ == nullptr) {
            sendJson(res, json{{"error", "Flows lassen sich hier nicht entfernen"}}, 409);
            return;
        }
        std::string error;
        if (!controller_->removeFlow(req.matches[1], error)) {
            sendJson(res, json{{"error", error}}, 404);
            return;
        }
        sendJson(res, json{{"ok", true}});
    });
    s.Get("/api/preview/video", [this](const httplib::Request& req, httplib::Response& res) {
        auto flow = hub_.flow(req.get_param_value("flow"));
        if (!flow || (!flow->config().video && !flow->config().jxs && !flow->config().ndi)) {
            sendJson(res, json{{"error", "Kein Video-, JPEG-XS- oder NDI-Flow mit dieser ID"}}, 404);
            return;
        }
        PreviewSettings settings;
        try {
            if (req.has_param("width")) {
                settings.maxWidth = static_cast<uint32_t>(std::stoul(req.get_param_value("width")));
            }
            if (req.has_param("fps")) {
                settings.fps = std::stod(req.get_param_value("fps"));
            }
            if (req.has_param("quality")) {
                settings.quality = std::stoi(req.get_param_value("quality"));
            }
        } catch (const std::exception&) {
            sendJson(res, json{{"error", "width, fps und quality müssen Zahlen sein"}}, 400);
            return;
        }
        uint64_t after = 0;
        if (req.has_param("after")) {
            try {
                after = std::stoull(req.get_param_value("after"));
            } catch (const std::exception&) {
                after = 0;
            }
        }
        flow->videoPreview().request(flow->clockNow(), settings);
        // Long Polling: auf ein neueres Bild warten (höchstens 250 ms)
        const PreviewImage image = flow->videoPreview().waitNewer(after, 0.25);
        const double now = flow->clockNow();
        res.set_header("Cache-Control", "no-store");
        if (image.jpeg.empty()) {
            res.status = 204; // erstes Bild folgt
            return;
        }
        res.set_header("X-Preview-Width", std::to_string(image.width));
        res.set_header("X-Preview-Height", std::to_string(image.height));
        res.set_header("X-Preview-Sequence", std::to_string(image.sequence));
        res.set_header("X-Preview-Age-Ms",
                       std::to_string(static_cast<int64_t>((now - image.timeSec) * 1000)));
        res.set_content(image.jpeg, "image/jpeg");
    });
    s.Get("/api/scope", [this](const httplib::Request& req, httplib::Response& res) {
        auto flow = hub_.flow(req.get_param_value("flow"));
        if (!flow || (!flow->config().video && !flow->config().jxs && !flow->config().ndi)) {
            sendJson(res, json{{"error", "Kein Video-, JPEG-XS- oder NDI-Flow mit dieser ID"}}, 404);
            return;
        }
        ScopeSettings settings;
        uint64_t after = 0;
        try {
            if (req.has_param("views")) {
                settings.views.clear();
                std::string list = req.get_param_value("views");
                size_t start = 0;
                while (start <= list.size()) {
                    const size_t comma = std::min(list.find(',', start), list.size());
                    const auto view = parseScopeView(list.substr(start, comma - start));
                    if (!view) {
                        sendJson(
                            res,
                            json{{"error", "Unbekannte Darstellung in views (luma, ycbcrParade, rgbParade, "
                                           "rgbOverlay, vector)"}},
                            400);
                        return;
                    }
                    settings.views.push_back(*view);
                    start = comma + 1;
                }
            }
            if (req.has_param("line")) {
                settings.line = std::stoi(req.get_param_value("line"));
            }
            if (req.has_param("gain")) {
                settings.gain = std::stoi(req.get_param_value("gain"));
            }
            if (req.has_param("fps")) {
                settings.fps = std::stod(req.get_param_value("fps"));
            }
            if (req.has_param("after")) {
                after = std::stoull(req.get_param_value("after"));
            }
        } catch (const std::exception&) {
            sendJson(res, json{{"error", "line, gain, fps und after müssen Zahlen sein"}}, 400);
            return;
        }
        res.set_header("Cache-Control", "no-store");
        if (!flow->scope().supported()) {
            sendJson(res, json{{"error", "Für diesen Flow liefert die Quelle keine Messbilder"}}, 409);
            return;
        }
        flow->scope().request(flow->clockNow(), settings);
        const ScopeSnapshot snap = flow->scope().waitNewer(after, 0.25);
        if (snap.sequence == 0) {
            res.status = 204; // erste Auswertung folgt
            return;
        }
        json info = scopeInfoJson(snap);
        info["ageMs"] = static_cast<int64_t>((flow->clockNow() - snap.timeSec) * 1000);
        std::string body;
        for (const auto& v : snap.views) {
            body.append(reinterpret_cast<const char*>(v.image.data.data()), v.image.data.size());
        }
        res.set_header("X-Scope-Info", info.dump());
        res.set_content(std::move(body), "application/octet-stream");
    });
    s.Get("/api/preview/audio", [this](const httplib::Request& req, httplib::Response& res) {
        auto flow = hub_.flow(req.get_param_value("flow"));
        if (!flow || (!flow->config().audio && !flow->config().ndi)) {
            sendJson(res, json{{"error", "Kein Ton- oder NDI-Flow mit dieser ID"}}, 404);
            return;
        }
        uint64_t from = 0;
        unsigned pair = 0;
        try {
            if (req.has_param("from")) {
                from = std::stoull(req.get_param_value("from"));
            }
            if (req.has_param("pair")) {
                pair = static_cast<unsigned>(std::stoul(req.get_param_value("pair")));
            }
        } catch (const std::exception&) {
            sendJson(res, json{{"error", "from und pair müssen Zahlen sein"}}, 400);
            return;
        }
        auto& preview = flow->audioPreview();
        preview.request(flow->clockNow());
        // höchstens eine Sekunde je Abruf (NDI: die Rate kommt vom Sender und steht erst im Puffer)
        const uint32_t rate = flow->config().audio ? flow->config().audio->format.sampleRate : 48000;
        const auto chunk = preview.read(from, pair, rate);
        std::string peaks;
        for (size_t i = 0; i < chunk.peaksDbfs.size(); ++i) {
            char buffer[16];
            std::snprintf(buffer, sizeof(buffer), "%s%.1f", i == 0 ? "" : ",", chunk.peaksDbfs[i]);
            peaks += buffer;
        }
        res.set_header("Cache-Control", "no-store");
        res.set_header("X-Audio-Start", std::to_string(chunk.start));
        res.set_header("X-Audio-Frames", std::to_string(chunk.frames));
        res.set_header("X-Audio-Rate", std::to_string(chunk.sampleRate));
        res.set_header("X-Audio-Channels", std::to_string(chunk.channels));
        res.set_header("X-Audio-Peaks", peaks);
        // 16 Bit, verschachtelt, Little Endian (Byte-Reihenfolge der Zielplattform x86/ARM)
        const auto* bytes = reinterpret_cast<const char*>(chunk.stereo.data());
        res.set_content(std::string(bytes, bytes + chunk.stereo.size() * sizeof(int16_t)),
                        "application/octet-stream");
    });
    // --- Testsender ---
    s.Get("/api/tx", [this](const httplib::Request&, httplib::Response& res) {
        if (testSender_ == nullptr) {
            sendJson(res, json{{"available", false}});
            return;
        }
        json body = testSender_->toJson();
        body["available"] = true;
        sendJson(res, body);
    });
    // Antwort nach einer Änderung: Ergebnis plus aktueller Stand (die Oberfläche braucht keinen zweiten
    // Abruf).
    const auto txReply = [this](httplib::Response& res, bool ok, const std::string& error, json extra = {}) {
        json body = testSender_->toJson();
        body["available"] = true;
        body["ok"] = ok;
        if (!ok) {
            body["error"] = error;
        }
        for (auto& [key, value] : extra.items()) {
            body[key] = value;
        }
        sendJson(res, body, ok ? 200 : 400);
    };
    // Liest {"kind", "spec"} in einen Flow; false mit Fehlermeldung bei ungültigen Angaben.
    const auto txParse = [](const std::string& text, bool needKind, const FlowConfig* current,
                            FlowConfig& flow, bool& start, std::string& error) {
        const json body = json::parse(text, nullptr, false);
        if (body.is_discarded() || !body.is_object() || !body.contains("spec") || !body["spec"].is_string()) {
            error = "Erwartet {\"kind\": \"video\"|\"audio\"|\"anc\"|\"jxs\"|\"ndi\"|\"hbrmt\", \"spec\": "
                    "\"ip:port,…\"}.";
            return false;
        }
        Media media = Media::Video;
        if (current != nullptr) {
            media = current->media();
        } else {
            const std::string kind = body.value("kind", "");
            if (needKind && kind != "video" && kind != "audio" && kind != "anc" && kind != "hbrmt" &&
                kind != "jxs" && kind != "ndi") {
                error = "kind muss video, audio, anc, jxs, ndi oder hbrmt sein.";
                return false;
            }
            media = kind == "audio"   ? Media::Audio
                    : kind == "anc"   ? Media::Anc
                    : kind == "jxs"   ? Media::Jxs
                    : kind == "ndi"   ? Media::Ndi
                    : kind == "hbrmt" ? Media::Hbrmt
                                      : Media::Video;
        }
        start = body.value("start", false);
        return parseFlowSpec(media, body["spec"].get<std::string>(), flow, error);
    };
    s.Post("/api/tx", [this, txReply, txParse](const httplib::Request& req, httplib::Response& res) {
        if (testSender_ == nullptr) {
            sendJson(res, json{{"error", "Kein Sendeport konfiguriert (--tx-port, --tx-local-ip)"}}, 409);
            return;
        }
        FlowConfig flow;
        bool start = false;
        std::string error;
        std::string id;
        if (!txParse(req.body, true, nullptr, flow, start, error) ||
            !testSender_->add(flow, start, id, error)) {
            txReply(res, false, error);
            return;
        }
        txReply(res, true, {}, json{{"id", id}});
    });
    s.Put(R"(/api/tx/([A-Za-z0-9_-]+))", [this, txReply, txParse](const httplib::Request& req,
                                                                  httplib::Response& res) {
        if (testSender_ == nullptr) {
            sendJson(res, json{{"error", "Kein Sendeport konfiguriert (--tx-port, --tx-local-ip)"}}, 409);
            return;
        }
        const std::string id = req.matches[1];
        std::string error;
        const FlowConfig* current = nullptr;
        FlowConfig existing;
        for (const auto& info : testSender_->list()) {
            if (info.id == id) {
                existing = info.flow;
                current = &existing;
            }
        }
        if (current == nullptr) {
            txReply(res, false, "Testsender " + id + " nicht gefunden.");
            return;
        }
        FlowConfig flow;
        bool unused = false;
        if (!txParse(req.body, false, current, flow, unused, error) ||
            !testSender_->update(id, flow, error)) {
            txReply(res, false, error);
            return;
        }
        txReply(res, true, {});
    });
    s.Post(R"(/api/tx/([A-Za-z0-9_-]+)/(start|stop))", [this, txReply](const httplib::Request& req,
                                                                       httplib::Response& res) {
        if (testSender_ == nullptr) {
            sendJson(res, json{{"error", "Kein Sendeport konfiguriert (--tx-port, --tx-local-ip)"}}, 409);
            return;
        }
        std::string error;
        const std::string id = req.matches[1];
        const bool ok =
            req.matches[2] == "start" ? testSender_->start(id, error) : testSender_->stop(id, error);
        txReply(res, ok, error);
    });
    s.Get(R"(/api/tx/([A-Za-z0-9_-]+)/sdp)", [this](const httplib::Request& req, httplib::Response& res) {
        if (testSender_ == nullptr) {
            sendJson(res, json{{"error", "Kein Sendeport konfiguriert (--tx-port, --tx-local-ip)"}}, 409);
            return;
        }
        std::string error;
        const std::string sdp = testSender_->sdp(req.matches[1], error);
        if (sdp.empty()) {
            sendJson(res, json{{"error", error}}, 404);
            return;
        }
        res.set_content(sdp, "application/sdp");
        res.set_header("Content-Disposition", "inline; filename=\"" + std::string(req.matches[1]) + ".sdp\"");
    });
    s.Delete(
        R"(/api/tx/([A-Za-z0-9_-]+))", [this, txReply](const httplib::Request& req, httplib::Response& res) {
            if (testSender_ == nullptr) {
                sendJson(res, json{{"error", "Kein Sendeport konfiguriert (--tx-port, --tx-local-ip)"}}, 409);
                return;
            }
            std::string error;
            const bool ok = testSender_->remove(req.matches[1], error);
            txReply(res, ok, error);
        });
    s.Get("/api/demo", [this](const httplib::Request&, httplib::Response& res) {
        if (!demo_) {
            sendJson(res, json{{"error", "Nur im Demo-Betrieb verfügbar"}}, 404);
            return;
        }
        json presets = json::array();
        for (const auto& [id, label] : demo_->presets()) {
            presets.push_back(json{{"id", id}, {"label", label}});
        }
        sendJson(res, json{{"current", demo_->current()}, {"presets", presets}});
    });
    s.Post("/api/demo", [this](const httplib::Request& req, httplib::Response& res) {
        if (!demo_) {
            sendJson(res, json{{"error", "Nur im Demo-Betrieb verfügbar"}}, 404);
            return;
        }
        const json body = json::parse(req.body, nullptr, false);
        if (body.is_discarded() || !body.contains("preset") || !body["preset"].is_string()) {
            sendJson(res, json{{"error", "Erwartet {\"preset\": \"…\"}"}}, 400);
            return;
        }
        if (!demo_->set(body["preset"].get<std::string>())) {
            sendJson(res, json{{"error", "Unbekannte Störung"}}, 400);
            return;
        }
        sendJson(res, json{{"ok", true}, {"current", demo_->current()}});
    });

    if (!s.bind_to_port(host, port)) {
        error = "Web-Oberfläche: " + host + ":" + std::to_string(port) + " ist belegt oder nicht verfügbar.";
        return false;
    }
    thread_ = std::thread([this] { server_->listen_after_bind(); });
    return true;
}

void WebServer::setSystemInfo(std::function<nlohmann::json()> provider) {
    systemInfo_ = std::move(provider);
}

void WebServer::stop() {
    if (server_) {
        server_->stop();
    }
    if (thread_.joinable()) {
        thread_.join();
    }
}

} // namespace st2110

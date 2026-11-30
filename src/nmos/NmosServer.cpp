#include "nmos/NmosServer.h"

#include "core/NetworkInfo.h"

#include <arpa/inet.h>
#include <cstring>
#include <fstream>
#include <httplib.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <unistd.h>

namespace st2110 {

namespace {

// IPv4-Adresse einer Schnittstelle (leer, wenn keine)
std::string ipv4Of(const std::string& interfaceName) {
    ifaddrs* list = nullptr;
    if (::getifaddrs(&list) != 0) {
        return {};
    }
    std::string result;
    for (ifaddrs* a = list; a != nullptr; a = a->ifa_next) {
        if (a->ifa_addr != nullptr && a->ifa_addr->sa_family == AF_INET && interfaceName == a->ifa_name) {
            char buf[INET_ADDRSTRLEN];
            const auto* in = reinterpret_cast<const sockaddr_in*>(a->ifa_addr);
            if (inet_ntop(AF_INET, &in->sin_addr, buf, sizeof buf) != nullptr) {
                result = buf;
                break;
            }
        }
    }
    ::freeifaddrs(list);
    return result;
}

std::string macOf(const std::string& interfaceName) {
    std::ifstream in("/sys/class/net/" + interfaceName + "/address");
    std::string mac;
    in >> mac;
    for (auto& c : mac) {
        if (c == ':') {
            c = '-';
        }
    }
    return mac.size() == 17 ? mac : "00-00-00-00-00-00";
}

std::string firstLine(const std::string& path) {
    std::ifstream in(path);
    std::string line;
    std::getline(in, line);
    return line;
}

} // namespace

NmosServer::NmosServer(NmosConfig config, MonitorHub& hub, FlowController* controller, TestSender* testSender)
    : config_(std::move(config)), hub_(hub), controller_(controller), testSender_(testSender) {}

NmosServer::~NmosServer() {
    stop();
}

bool NmosServer::start(const std::string& bindHost, std::string& error, std::string& warning) {
    const std::string iface = defaultRouteInterface();
    if (config_.host.empty() && !iface.empty()) {
        config_.host = ipv4Of(iface);
    }
    if (config_.host.empty()) {
        error = "Die Adresse für NMOS ist unbekannt (keine Standardroute): --nmos-address angeben.";
        return false;
    }
    if (config_.interfaces.empty()) {
        config_.interfaces.push_back(
            {iface.empty() ? "eth0" : iface, iface.empty() ? "00-00-00-00-00-00" : macOf(iface)});
    }
    if (config_.seed.empty()) {
        config_.seed = firstLine("/etc/machine-id");
        if (config_.seed.empty()) {
            char host[256] = {};
            ::gethostname(host, sizeof host - 1);
            config_.seed = host;
        }
    }
    api_ = std::make_unique<NmosApi>(config_, hub_, controller_, testSender_);

    server_ = std::make_unique<httplib::Server>();
    server_->set_tcp_nodelay(true);
    server_->set_default_headers({{"Access-Control-Allow-Origin", "*"},
                                  {"Access-Control-Allow-Methods", "GET, PUT, POST, PATCH, DELETE, OPTIONS"},
                                  {"Access-Control-Allow-Headers", "Content-Type, Accept"},
                                  {"Access-Control-Max-Age", "86400"}});
    auto handle = [this](const httplib::Request& req, httplib::Response& res) {
        const auto r = api_->handle(req.method, req.path, req.body);
        res.status = r.status;
        res.set_content(r.body, r.contentType);
    };
    server_->Get(R"(/.*)", handle);
    server_->Patch(R"(/.*)", handle);
    server_->Post(R"(/.*)", handle);
    server_->Put(R"(/.*)", handle);
    server_->Delete(R"(/.*)", handle);
    server_->Options(R"(/.*)", handle);
    if (!server_->bind_to_port(bindHost, config_.port)) {
        error = "NMOS: Port " + std::to_string(config_.port) + " an " + bindHost + " nicht nutzbar.";
        return false;
    }
    thread_ = std::thread([this] { server_->listen_after_bind(); });

    DnsSdService service;
    char host[256] = {};
    ::gethostname(host, sizeof host - 1);
    std::string hostname = host;
    hostname = hostname.substr(0, hostname.find('.'));
    service.host = hostname.empty() ? "st2110-monitor" : hostname;
    service.instance = config_.label;
    for (auto& c : service.instance) {
        if (c == '.') {
            c = '-';
        }
    }
    service.port = config_.port;
    service.txt = {"api_proto=http", "api_ver=v1.3", "api_auth=false"};
    in_addr addr{};
    if (inet_pton(AF_INET, config_.host.c_str(), &addr) == 1) {
        std::memcpy(service.ipv4.data(), &addr.s_addr, 4);
        mdns_ = std::make_unique<MdnsResponder>(service);
        std::string mdnsError;
        if (!mdns_->start(mdnsError)) {
            warning = "NMOS-Ankündigung per mDNS nicht möglich (" + mdnsError +
                      "); Controller müssen den Knoten von Hand eintragen.";
            mdns_.reset();
        }
    }
    return true;
}

void NmosServer::stop() {
    mdns_.reset();
    if (server_) {
        server_->stop();
    }
    if (thread_.joinable()) {
        thread_.join();
    }
}

} // namespace st2110

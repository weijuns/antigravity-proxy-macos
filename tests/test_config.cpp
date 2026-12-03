#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "core/Config.hpp"

using namespace agp;

int main(int argc, char** argv) {
    const std::string path = argc > 1 ? argv[1] : "config.json";
    Config& config = Config::Instance();
    assert(config.Load(path));
    assert(config.loaded());
    assert(config.proxy.port == 7890);
    assert(config.proxy.type == "socks5");
    assert(config.fakeIp.enabled);
    assert(config.rules.IsPortAllowed(80));
    assert(config.rules.IsPortAllowed(443));
    assert(!config.rules.IsPortAllowed(22));
    assert(!config.targetProcesses.empty());
    assert(config.ShouldInject("Antigravity Helper (Renderer)"));
    assert(config.ShouldInject("language_server"));
    assert(!config.ShouldInject("Some Random Process"));

    // Domain matching helpers.
    assert(ProxyRules::MatchDomainPattern(".example.com", "example.com"));
    assert(ProxyRules::MatchDomainPattern(".example.com", "api.example.com"));
    assert(ProxyRules::MatchDomainPattern("*.corp.example.com", "a.corp.example.com"));
    assert(!ProxyRules::MatchDomainPattern("*.corp.example.com", "corp.example.com"));

    // CIDR helpers.
    ProxyRules::CidrRuleV4 cidr;
    assert(ProxyRules::ParseCidrV4("10.0.0.0/8", &cidr));
    uint32_t ip = 0;
    assert(ProxyRules::ParseIPv4("10.1.2.3", &ip));
    assert(ProxyRules::MatchCidrV4(ip, cidr));
    assert(ProxyRules::ParseIPv4("192.168.1.1", &ip));
    assert(!ProxyRules::MatchCidrV4(ip, cidr));

    // Routing: direct rule for a domain and for a port range.
    ProxyRules& rules = config.rules;
    rules.routing.enabled = true;
    rules.routing.use_default_private = true;
    rules.routing.priority_mode = "order";
    rules.routing.default_action = "proxy";
    rules.routing.rules.clear();

    RoutingRule direct_domain;
    direct_domain.name = "corp-direct";
    direct_domain.action = "direct";
    direct_domain.domains = {"*.corp.example.com"};
    rules.routing.rules.push_back(direct_domain);

    RoutingRule direct_port;
    direct_port.name = "ssh-direct";
    direct_port.action = "direct";
    direct_port.domains = {"example.org"};
    direct_port.ports = {"22", "8000-8100"};
    rules.routing.rules.push_back(direct_port);

    rules.CompileRoutingRules();

    std::string action;
    std::string rule;
    assert(rules.MatchRouting("api.corp.example.com", "1.2.3.4", false, 443, "tcp", &action, &rule));
    assert(action == "direct");
    assert(rule == "corp-direct");

    assert(rules.MatchRouting("example.org", "1.2.3.4", false, 8050, "tcp", &action, &rule));
    assert(action == "direct");
    assert(rule == "ssh-direct");

    // No rule matches: MatchRouting returns false but still reports the default.
    assert(!rules.MatchRouting("example.org", "1.2.3.4", false, 443, "tcp", &action, &rule));
    assert(action == "proxy");

    // Private ranges are direct by default.
    assert(rules.MatchRouting("printer.local", "192.168.1.5", false, 80, "tcp", &action, &rule));
    assert(action == "direct");
    assert(rule == "default-private");

    // Numeric IPv4 literals are parsed for CIDR matching.
    assert(rules.MatchRouting("", "10.9.8.7", false, 443, "tcp", &action, &rule));
    assert(action == "direct");

    // Built-in private ranges apply to UDP too (upstream v2.6.5): with
    // udp_mode=block, LAN P2P must stay direct while public UDP is blocked.
    assert(rules.MatchRouting("", "192.168.1.20", false, 5000, "udp", &action, &rule));
    assert(action == "direct");
    assert(rule == "default-private");
    assert(rules.MatchRouting("", "10.9.8.7", false, 443, "udp", &action, &rule));
    assert(action == "direct");
    assert(!rules.MatchRouting("", "8.8.8.8", false, 443, "udp", &action, &rule));
    assert(action == "proxy");

    std::printf("test_config: OK\n");
    return 0;
}

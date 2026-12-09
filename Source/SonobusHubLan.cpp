// SPDX-License-Identifier: GPLv3-or-later WITH Appstore-exception
// Copyright (C) 2026 Jason Buecker (Random Planet)

#include "SonobusHubLan.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#if !defined(HUBLAN_NO_PLATFORM)
  #if defined(_WIN32)
    #include "SonobusHubCompat.h"
  #else
    #include <arpa/inet.h>
    #include <ifaddrs.h>
    #include <net/if.h>
    #include <netinet/in.h>
    #include <sys/socket.h>
    #include <unistd.h>
  #endif
#endif

namespace hublan {

Os hostOs() {
#if defined(_WIN32)
    return Os::Windows;
#elif defined(__APPLE__)
    return Os::Mac;
#else
    return Os::Linux;
#endif
}

int Net::prefix() const {
    int p = 0;
    for (uint32_t m = mask; m & 0x80000000u; m <<= 1) ++p;
    return p;
}

std::string ipText(uint32_t ip) {
    char b[20];
    std::snprintf(b, sizeof(b), "%u.%u.%u.%u", (ip >> 24) & 255u, (ip >> 16) & 255u, (ip >> 8) & 255u, ip & 255u);
    return b;
}

std::string Net::cidr() const { return ipText(net & mask) + "/" + std::to_string(prefix()); }

bool parseCidr(const std::string& text, Net& out) {
    unsigned a = 0, b = 0, c = 0, d = 0; int p = -1; char tail = 0;
    if (std::sscanf(text.c_str(), "%u.%u.%u.%u/%d%c", &a, &b, &c, &d, &p, &tail) != 5) return false;
    if (a > 255 || b > 255 || c > 255 || d > 255 || p < 1 || p > 32) return false;
    out = Net();
    out.mask = p == 32 ? 0xffffffffu : ~((1u << (32 - p)) - 1u);
    out.net = ((a << 24) | (b << 16) | (c << 8) | d) & out.mask;
    return true;
}

namespace {

std::string lower(std::string s) {
    for (auto& ch : s) ch = (char) std::tolower((unsigned char) ch);
    return s;
}

struct Prefix { const char* p; bool digitsOnly; };   // digitsOnly: the rest of the name must be a number (or empty)

bool nameHasPrefix(const std::string& n, const Prefix* list, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        const size_t len = std::strlen(list[i].p);
        if (n.compare(0, len, list[i].p) != 0) continue;
        if (!list[i].digitsOnly) return true;
        if (std::all_of(n.begin() + (long) len, n.end(), [](char ch) { return std::isdigit((unsigned char) ch) != 0; })) return true;
    }
    return false;
}

// macOS: ZeroTier (feth, zt), VPN tunnels, bridges (Thunderbolt, Internet Sharing, VM hosts), AirDrop.
const Prefix kMac[] = {
    {"lo", true}, {"feth", false}, {"zt", false}, {"utun", false}, {"ipsec", false}, {"ppp", false}, {"bridge", false},
    {"vmnet", false}, {"vmenet", false}, {"vboxnet", false}, {"docker", false}, {"awdl", false}, {"llw", false},
    {"gif", true}, {"stf", true}, {"tun", true}, {"tap", true}, {"anpi", true}, {"ap", true}, {"vnic", true},
    {"pktap", true}, {"xhc", true},
};
// Linux: br0 / vmbr0 can be the machine's real network, so only the container bridges are named.
const Prefix kLinux[] = {
    {"lo", true}, {"zt", false}, {"tailscale", false}, {"wg", false}, {"tun", false}, {"tap", false}, {"docker", false},
    {"br-", false}, {"virbr", false}, {"veth", false}, {"vmnet", false}, {"vboxnet", false}, {"ppp", false},
    {"ipsec", false}, {"lxcbr", false}, {"lxdbr", false}, {"cni", false}, {"flannel", false}, {"cali", false},
    {"podman", false}, {"nordlynx", false}, {"dummy", false}, {"sit", true}, {"gre", true}, {"tunl", true},
    {"kube", false}, {"weave", false}, {"nebula", false},
};
// Windows: by adapter name or description. A VM guest's own adapter ("Microsoft Hyper-V Network Adapter") is real.
const char* const kWin[] = {
    "zerotier", "tailscale", "wireguard", "wintun", "vethernet", "hyper-v virtual ethernet", "wsl", "virtualbox host-only",
    "vmware virtual ethernet", "vmnet", "tap-windows", "tap-win32", "openvpn", "loopback", "bluetooth", "npcap",
    "docker", "vpn", "wi-fi direct", "teredo", "isatap", "hamachi", "nordlynx",
};

} // namespace

bool isVirtual(const Iface& i, Os os) {
    const std::string n = lower(i.name);
    if (os == Os::Mac)   return nameHasPrefix(n, kMac, sizeof(kMac) / sizeof(kMac[0]));
    if (os == Os::Linux) return nameHasPrefix(n, kLinux, sizeof(kLinux) / sizeof(kLinux[0]));
    // Windows: only Ethernet (6) and Wi-Fi (71) can be a LAN; tunnels have other types.
    if (i.winIfType != 0 && i.winIfType != 6 && i.winIfType != 71) return true;
    const std::string both = n + " " + lower(i.desc);
    for (const char* k : kWin) if (both.find(k) != std::string::npos) return true;
    return false;
}

bool isSwitch(const Iface& i, Os os) {
    const std::string n = lower(i.name);
    if (os == Os::Mac) return n.compare(0, 6, "bridge") == 0;
    if (os != Os::Windows || (i.winIfType != 0 && i.winIfType != 6)) return false;
    const std::string both = n + " " + lower(i.desc);
    return both.find("vethernet") != std::string::npos || both.find("hyper-v virtual ethernet") != std::string::npos;
}

// Up, with a real subnet: not loopback, not point to point, not self-assigned, /1../30.
static bool usableSubnet(const Iface& i) {
    if (!i.up || i.loopback || i.pointToPoint || i.addr == 0) return false;
    if ((i.addr >> 24) == 127 || (i.addr >> 16) == 0xA9FE) return false;
    Net n; n.mask = i.mask;
    const int p = n.prefix();
    return p >= 1 && p <= 30 && i.mask == ~((1u << (32 - p)) - 1u);
}

bool isPhysicalLan(const Iface& i, Os os) {
    return usableSubnet(i) && !isVirtual(i, os);
}

static bool isPrivate(uint32_t ip) {
    return (ip >> 24) == 10 || (ip >> 20) == 0xAC1 || (ip >> 16) == 0xC0A8;
}

Choice choose(const std::vector<Iface>& ifs, uint32_t defaultRouteAddr, Os os) {
    Choice c;
    const Iface* pick = nullptr;
    for (auto& i : ifs) {
        if (!usableSubnet(i)) continue;
        const bool carriesRoute = defaultRouteAddr != 0 && i.addr == defaultRouteAddr;
        if (isVirtual(i, os) && !(carriesRoute && isSwitch(i, os))) continue;
        Net n; n.mask = i.mask; n.net = i.addr & i.mask; n.addr = i.addr; n.ifname = i.name;
        if (std::none_of(c.attached.begin(), c.attached.end(), [&](const Net& a) { return a.net == n.net && a.mask == n.mask; }))
            c.attached.push_back(n);
        if (carriesRoute) {
            if (!c.viaDefaultRoute) pick = &i;
            c.viaDefaultRoute = true;
        } else if (!c.viaDefaultRoute && (!pick || (isPrivate(i.addr) && !isPrivate(pick->addr)))) {
            pick = &i;
        }
    }
    if (pick) {
        c.found = true;
        c.primary.mask = pick->mask; c.primary.net = pick->addr & pick->mask; c.primary.addr = pick->addr; c.primary.ifname = pick->name;
    } else if (defaultRouteAddr != 0 && (defaultRouteAddr >> 24) != 127) {
        c.fallbackHost = ipText(defaultRouteAddr);
    }
    return c;
}

bool isLanAddr(uint32_t ip, const Choice& c, const Net* overrideNet) {
    if (overrideNet) return overrideNet->contains(ip);
    for (auto& n : c.attached) if (n.contains(ip)) return true;
    return false;
}

std::string advertisedHost(const Choice& c, const Net* overrideNet, const std::vector<Iface>& ifs, Os os) {
    if (overrideNet) {
        // A physical interface inside the override first, then any interface inside it.
        for (int pass = 0; pass < 2; ++pass)
            for (auto& i : ifs)
                if (i.up && !i.loopback && i.addr != 0 && overrideNet->contains(i.addr) && (pass == 1 || isPhysicalLan(i, os)))
                    return ipText(i.addr);
    }
    if (c.found) return ipText(c.primary.addr);
    return c.fallbackHost;
}

std::vector<size_t> classChanges(const std::vector<PeerClass>& peers, const Choice& c, const Net* overrideNet, bool loopbackIsLan) {
    std::vector<size_t> out;
    for (size_t k = 0; k < peers.size(); ++k) {
        const bool lan = isLanAddr(peers[k].ip, c, overrideNet) || (loopbackIsLan && (peers[k].ip >> 24) == 127);
        if (lan != peers[k].isLan) out.push_back(k);
    }
    return out;
}

std::vector<Net> passedOver(const std::vector<Iface>& ifs, const Choice& c, Os os) {
    std::vector<Net> out;
    for (auto& i : ifs) {
        if (!i.up || i.loopback || i.addr == 0 || !isVirtual(i, os)) continue;
        if (std::any_of(c.attached.begin(), c.attached.end(), [&](const Net& a) { return a.addr == i.addr; })) continue;   // a switch in use
        Net n; n.mask = i.mask; n.net = i.addr & i.mask; n.addr = i.addr; n.ifname = i.name;
        out.push_back(n);
    }
    return out;
}

std::vector<std::pair<size_t, size_t>> viaVirtual(const std::vector<PeerClass>& peers, const std::vector<Net>& nets) {
    std::vector<std::pair<size_t, size_t>> out;
    for (size_t k = 0; k < peers.size(); ++k) {
        if (peers[k].isLan) continue;
        for (size_t v = 0; v < nets.size(); ++v)
            if (nets[v].contains(peers[k].ip)) { out.push_back({ k, v }); break; }
    }
    return out;
}

std::string shownText(const Choice& c, const Net* overrideNet) {
    if (overrideNet) return overrideNet->cidr() + " (--lan-subnet)";
    if (!c.found) return "not found";
    std::string t = c.primary.cidr() + " (" + c.primary.ifname + ")";
    for (auto& n : c.attached)
        if (!(n.net == c.primary.net && n.mask == c.primary.mask)) t += ", " + n.cidr() + " (" + n.ifname + ")";
    return t;
}

#if !defined(HUBLAN_NO_PLATFORM)

uint32_t defaultRouteAddr() {
    // A UDP connect sends nothing; it asks the routing table which local address would be used.
    const auto s = ::socket(AF_INET, SOCK_DGRAM, 0);
  #if defined(_WIN32)
    if (s == INVALID_SOCKET) return 0;
  #else
    if (s < 0) return 0;
  #endif
    struct sockaddr_in probe {};
    probe.sin_family = AF_INET;
    probe.sin_port = htons(53);
    probe.sin_addr.s_addr = htonl(0x08080808u);
    struct sockaddr_in me {};
    socklen_t len = sizeof(me);
    const bool ok = ::connect(s, (struct sockaddr*) &probe, sizeof(probe)) == 0
                 && ::getsockname(s, (struct sockaddr*) &me, &len) == 0;
  #if defined(_WIN32)
    ::closesocket(s);
  #else
    ::close(s);
  #endif
    return ok ? ntohl(me.sin_addr.s_addr) : 0;
}

std::vector<Iface> enumerate() {
    std::vector<Iface> out;
  #if defined(_WIN32)
    ULONG len = 16 * 1024;
    std::string buf;
    DWORD rc = ERROR_BUFFER_OVERFLOW;
    for (int tries = 0; tries < 3 && rc == ERROR_BUFFER_OVERFLOW; ++tries) {
        buf.resize(len);
        rc = ::GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
                                    (IP_ADAPTER_ADDRESSES*) &buf[0], &len);
    }
    if (rc != NO_ERROR) return out;
    auto utf8 = [](const wchar_t* w) {
        std::string s;
        if (!w) return s;
        const int n = ::WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
        if (n <= 1) return s;
        s.resize((size_t) n);
        ::WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
        s.resize((size_t) n - 1);
        return s;
    };
    for (auto* a = (IP_ADAPTER_ADDRESSES*) &buf[0]; a; a = a->Next) {
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
            Iface i;
            i.name = utf8(a->FriendlyName);
            i.desc = utf8(a->Description);
            i.addr = ntohl(((const struct sockaddr_in*) u->Address.lpSockaddr)->sin_addr.s_addr);
            const unsigned p = u->OnLinkPrefixLength > 32 ? 32 : u->OnLinkPrefixLength;
            i.mask = p == 0 ? 0u : 0xffffffffu << (32 - p);
            i.up = a->OperStatus == IfOperStatusUp;
            i.loopback = a->IfType == IF_TYPE_SOFTWARE_LOOPBACK;
            i.pointToPoint = a->IfType == IF_TYPE_PPP || a->IfType == IF_TYPE_TUNNEL;
            i.winIfType = (int) a->IfType;
            out.push_back(i);
        }
    }
  #else
    struct ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) return out;
    for (auto* ifa = list; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || !ifa->ifa_netmask || ifa->ifa_addr->sa_family != AF_INET) continue;
        Iface i;
        i.name = ifa->ifa_name ? ifa->ifa_name : "";
        i.addr = ntohl(reinterpret_cast<const struct sockaddr_in*>(ifa->ifa_addr)->sin_addr.s_addr);
        i.mask = ntohl(reinterpret_cast<const struct sockaddr_in*>(ifa->ifa_netmask)->sin_addr.s_addr);
        i.up = (ifa->ifa_flags & IFF_UP) != 0;
        i.loopback = (ifa->ifa_flags & IFF_LOOPBACK) != 0;
        i.pointToPoint = (ifa->ifa_flags & IFF_POINTOPOINT) != 0;
        out.push_back(i);
    }
    freeifaddrs(list);
  #endif
    return out;
}

#endif // HUBLAN_NO_PLATFORM

} // namespace hublan

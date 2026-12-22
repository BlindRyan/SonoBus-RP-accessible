// SPDX-License-Identifier: GPLv3-or-later WITH Appstore-exception
// Copyright (C) 2026 Jason Buecker (Random Planet)
//
// Tests for the hub's LAN choice. No network: every case feeds a made-up interface list.

#include "SonobusHubLan.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace hublan;

static int g_checks = 0, g_fails = 0;
#define CHECK(cond) do { ++g_checks; if (!(cond)) { ++g_fails; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)

static uint32_t ip(unsigned a, unsigned b, unsigned c, unsigned d) { return (a << 24) | (b << 16) | (c << 8) | d; }
static uint32_t maskOf(int p) { return p == 0 ? 0u : ~((1u << (32 - p)) - 1u); }

static Iface nic(const char* name, uint32_t addr, int prefix, const char* desc = "", int winType = 0) {
    Iface i; i.name = name; i.desc = desc; i.addr = addr; i.mask = maskOf(prefix); i.winIfType = winType;
    return i;
}
static Iface lo() { Iface i = nic("lo0", ip(127, 0, 0, 1), 8); i.loopback = true; return i; }

// A hub Mac with a cabled network and ZeroTier
static const uint32_t kEn0 = ip(192, 168, 20, 214), kZt = ip(10, 20, 30, 9);
static Iface en0() { return nic("en0", kEn0, 24); }
static Iface feth() { return nic("feth988", kZt, 24); }

static void testNames() {
    for (const char* n : { "lo0", "feth988", "zt0", "ztabc123de", "utun4", "ipsec0", "ppp0", "bridge0", "bridge100", "vmnet8",
                           "vmenet0", "vboxnet0", "docker0", "awdl0", "llw0", "gif0", "stf0", "ap1", "anpi0", "XHC20" })
        CHECK(isVirtual(nic(n, ip(10, 0, 0, 2), 24), Os::Mac));
    for (const char* n : { "en0", "en1", "en12", "vlan0", "bond0" })
        CHECK(!isVirtual(nic(n, ip(10, 0, 0, 2), 24), Os::Mac));

    for (const char* n : { "lo", "ztabcdef12", "tailscale0", "wg0", "wg-home", "tun0", "tap0", "docker0", "br-3f2a9c1d", "virbr0",
                           "veth12ab", "vmnet1", "vboxnet0", "ppp0", "lxcbr0", "lxdbr0", "cni0", "flannel.1", "podman0", "nordlynx" })
        CHECK(isVirtual(nic(n, ip(10, 0, 0, 2), 24), Os::Linux));
    for (const char* n : { "eth0", "enp3s0", "eno1", "ens18", "wlan0", "wlp2s0", "br0", "vmbr0", "bond0", "eth0.10" })
        CHECK(!isVirtual(nic(n, ip(10, 0, 0, 2), 24), Os::Linux));

    struct W { const char* name; const char* desc; int type; bool virt; };
    const W win[] = {
        { "Ethernet", "Intel(R) Ethernet Controller I225-V", 6, false },
        { "Ethernet 2", "Realtek PCIe GbE Family Controller", 6, false },
        { "Wi-Fi", "Intel(R) Wi-Fi 6 AX200 160MHz", 71, false },
        { "Ethernet", "Microsoft Hyper-V Network Adapter", 6, false },          // a cloud VM's own adapter
        { "Ethernet", "Red Hat VirtIO Ethernet Adapter", 6, false },
        { "ZeroTier One [8056c2e21c000001]", "ZeroTier Virtual Port", 6, true },
        { "Tailscale", "Tailscale Tunnel", 53, true },
        { "wg0", "WireGuard Tunnel", 53, true },
        { "vEthernet (Default Switch)", "Hyper-V Virtual Ethernet Adapter", 6, true },
        { "vEthernet (WSL (Hyper-V firewall))", "Hyper-V Virtual Ethernet Adapter #2", 6, true },
        { "Ethernet 3", "VirtualBox Host-Only Ethernet Adapter", 6, true },
        { "VMware Network Adapter VMnet8", "VMware Virtual Ethernet Adapter for VMnet8", 6, true },
        { "Local Area Connection", "TAP-Windows Adapter V9", 6, true },
        { "Bluetooth Network Connection", "Bluetooth Device (Personal Area Network)", 6, true },
        { "Local Area Connection* 1", "Microsoft Wi-Fi Direct Virtual Adapter", 71, true },
        { "Loopback Pseudo-Interface 1", "Software Loopback Interface 1", 24, true },
    };
    for (auto& w : win) CHECK(isVirtual(nic(w.name, ip(10, 0, 0, 2), 24, w.desc, w.type), Os::Windows) == w.virt);
}

static void testPhysical() {
    CHECK(isPhysicalLan(en0(), Os::Mac));
    CHECK(!isPhysicalLan(feth(), Os::Mac));
    CHECK(!isPhysicalLan(lo(), Os::Mac));
    Iface down = en0(); down.up = false;
    CHECK(!isPhysicalLan(down, Os::Mac));
    Iface p2p = nic("en5", ip(10, 9, 9, 1), 24); p2p.pointToPoint = true;
    CHECK(!isPhysicalLan(p2p, Os::Mac));
    CHECK(!isPhysicalLan(nic("en0", ip(169, 254, 20, 3), 16), Os::Mac));    // self-assigned: no DHCP answer yet
    CHECK(!isPhysicalLan(nic("en0", ip(10, 0, 0, 2), 32), Os::Mac));
    CHECK(!isPhysicalLan(nic("en0", ip(10, 0, 0, 2), 31), Os::Mac));
    CHECK(!isPhysicalLan(nic("en0", 0, 24), Os::Mac));
    Iface badMask = en0(); badMask.mask = 0xff00ff00u;
    CHECK(!isPhysicalLan(badMask, Os::Mac));
}

// The bug: ZeroTier is up and carries the probe's route before en0 has an address.
static void testZeroTierBeforeEn0() {
    const Choice c = choose({ lo(), feth() }, kZt, Os::Mac);
    CHECK(!c.found);
    CHECK(!c.viaDefaultRoute);
    CHECK(c.attached.empty());
    CHECK(c.fallbackHost == "10.20.30.9");
    CHECK(!isLanAddr(ip(10, 20, 30, 20), c, nullptr));     // a ZeroTier player is WAN
    CHECK(!isLanAddr(ip(192, 168, 20, 50), c, nullptr));
    CHECK(shownText(c, nullptr) == "not found");
    CHECK(advertisedHost(c, nullptr, { lo(), feth() }, Os::Mac) == "10.20.30.9");   // reachable over ZeroTier meanwhile
}

static void testEn0Only() {
    const std::vector<Iface> ifs = { lo(), en0() };
    const Choice c = choose(ifs, kEn0, Os::Mac);
    CHECK(c.found && c.viaDefaultRoute);
    CHECK(c.primary.cidr() == "192.168.20.0/24");
    CHECK(c.primary.ifname == "en0");
    CHECK(c.attached.size() == 1);
    CHECK(isLanAddr(ip(192, 168, 20, 50), c, nullptr));
    CHECK(!isLanAddr(ip(172, 16, 11, 50), c, nullptr));
    CHECK(!isLanAddr(ip(8, 8, 8, 8), c, nullptr));
    CHECK(advertisedHost(c, nullptr, ifs, Os::Mac) == "192.168.20.214");
    CHECK(shownText(c, nullptr) == "192.168.20.0/24 (en0)");
}

static void testBoth() {
    // en0 has the default route
    for (const auto& ifs : { std::vector<Iface>{ lo(), feth(), en0() }, std::vector<Iface>{ lo(), en0(), feth() } }) {
        const Choice c = choose(ifs, kEn0, Os::Mac);
        CHECK(c.found && c.viaDefaultRoute && c.primary.cidr() == "192.168.20.0/24" && c.primary.ifname == "en0");
        CHECK(c.attached.size() == 1);
        CHECK(!isLanAddr(ip(10, 20, 30, 20), c, nullptr));
        CHECK(advertisedHost(c, nullptr, ifs, Os::Mac) == "192.168.20.214");
    }
    // ZeroTier still answers the route probe (a full-tunnel VPN does the same): en0 is the LAN all the same
    const std::vector<Iface> ifs = { lo(), feth(), en0() };
    const Choice c = choose(ifs, kZt, Os::Mac);
    CHECK(c.found && !c.viaDefaultRoute);
    CHECK(c.primary.cidr() == "192.168.20.0/24");
    CHECK(c.fallbackHost.empty());
    CHECK(advertisedHost(c, nullptr, ifs, Os::Mac) == "192.168.20.214");
}

// Start with nothing, then en0 appears: each look is a fresh choice, and the change is seen.
static void testAppearsLater() {
    const Choice c0 = choose({ lo() }, 0, Os::Mac);
    CHECK(!c0.found && c0.fallbackHost.empty());
    CHECK(advertisedHost(c0, nullptr, { lo() }, Os::Mac).empty());
    const Choice c0b = choose({ lo() }, ip(127, 0, 0, 1), Os::Mac);   // the probe answered via loopback
    CHECK(!c0b.found && c0b.fallbackHost.empty());
    CHECK(c0 == c0b);

    const Choice c1 = choose({ lo(), feth() }, kZt, Os::Mac);
    CHECK(c1 != c0);
    const Choice c2 = choose({ lo(), feth(), nic("en0", ip(169, 254, 3, 4), 16) }, kZt, Os::Mac);   // en0 up, no DHCP answer yet
    CHECK(c2 == c1);
    const Choice c3 = choose({ lo(), feth(), en0() }, kZt, Os::Mac);   // address, default route still on the tunnel
    CHECK(c3 != c2 && c3.found && !c3.viaDefaultRoute);
    const Choice c4 = choose({ lo(), feth(), en0() }, kEn0, Os::Mac);
    CHECK(c4 != c3 && c4.viaDefaultRoute);
    CHECK(c4 == choose({ lo(), feth(), en0() }, kEn0, Os::Mac));       // steady state: no change reported

    // en0 gets a new address later (other subnet)
    const Choice c5 = choose({ lo(), feth(), nic("en0", ip(192, 168, 1, 40), 24) }, ip(192, 168, 1, 40), Os::Mac);
    CHECK(c5 != c4 && c5.primary.cidr() == "192.168.1.0/24");
    // same subnet, new address: the advertised address must follow
    const Choice c6 = choose({ lo(), en0() }, kEn0, Os::Mac), c7 = choose({ lo(), nic("en0", ip(192, 168, 20, 77), 24) }, ip(192, 168, 20, 77), Os::Mac);
    CHECK(c6 != c7 && c6.primary.cidr() == c7.primary.cidr());
}

// Belt and braces: every subnet on a physical interface is LAN, not only the default-route one.
static void testAttached() {
    const std::vector<Iface> ifs = { lo(), en0(), nic("en1", ip(192, 168, 50, 2), 24), feth(), nic("bridge100", ip(192, 168, 64, 1), 24) };
    const Choice c = choose(ifs, kEn0, Os::Mac);
    CHECK(c.primary.ifname == "en0");
    CHECK(c.attached.size() == 2);
    CHECK(isLanAddr(ip(192, 168, 50, 9), c, nullptr));
    CHECK(isLanAddr(ip(192, 168, 20, 9), c, nullptr));
    CHECK(!isLanAddr(ip(192, 168, 64, 5), c, nullptr));    // VM bridge
    CHECK(!isLanAddr(ip(10, 20, 30, 5), c, nullptr));
    CHECK(shownText(c, nullptr) == "192.168.20.0/24 (en0), 192.168.50.0/24 (en1)");
    // no default route among them: a private range wins over a public one
    const Choice d = choose({ nic("en3", ip(8, 20, 30, 40), 24), nic("en1", ip(192, 168, 50, 2), 24) }, 0, Os::Mac);
    CHECK(d.found && !d.viaDefaultRoute && d.primary.ifname == "en1");
}

static void testOverride() {
    Net ov;
    CHECK(parseCidr("10.1.0.0/16", ov));
    CHECK(ov.cidr() == "10.1.0.0/16");
    const std::vector<Iface> ifs = { lo(), en0(), nic("en1", ip(10, 1, 2, 3), 16) };
    const Choice c = choose(ifs, kEn0, Os::Mac);
    CHECK(isLanAddr(ip(10, 1, 200, 7), c, &ov));
    CHECK(!isLanAddr(ip(192, 168, 20, 50), c, &ov));        // the override alone decides
    CHECK(advertisedHost(c, &ov, ifs, Os::Mac) == "10.1.2.3");
    CHECK(shownText(c, &ov) == "10.1.0.0/16 (--lan-subnet)");
    // override that names the ZeroTier net on purpose: allowed, the address inside it is advertised
    Net zt; CHECK(parseCidr("10.20.30.0/24", zt));
    const std::vector<Iface> ifs2 = { lo(), feth(), en0() };
    CHECK(isLanAddr(ip(10, 20, 30, 20), choose(ifs2, kEn0, Os::Mac), &zt));
    CHECK(advertisedHost(choose(ifs2, kEn0, Os::Mac), &zt, ifs2, Os::Mac) == "10.20.30.9");
    // no interface inside the override: the primary address
    Net far; CHECK(parseCidr("203.0.113.0/24", far));
    CHECK(advertisedHost(choose(ifs2, kEn0, Os::Mac), &far, ifs2, Os::Mac) == "192.168.20.214");

    Net bad;
    for (const char* t : { "", "10.1.0.0", "10.1.0.0/", "10.1.0.0/33", "10.1.0.0/0", "300.1.0.0/16", "abc", "10.1.0.0/16x" }) CHECK(!parseCidr(t, bad));
    Net host; CHECK(parseCidr("192.168.1.77/24", host) && host.cidr() == "192.168.1.0/24");
}

static void testWindowsLinux() {
    // Windows: ZeroTier and a Hyper-V switch beside the real adapter
    const std::vector<Iface> win = {
        nic("ZeroTier One [8056c2e21c000001]", kZt, 24, "ZeroTier Virtual Port", 6),
        nic("vEthernet (Default Switch)", ip(172, 28, 96, 1), 20, "Hyper-V Virtual Ethernet Adapter", 6),
        nic("Tailscale", ip(100, 101, 102, 103), 32, "Tailscale Tunnel", 53),
        nic("Ethernet", ip(192, 168, 1, 20), 24, "Intel(R) Ethernet Controller I225-V", 6),
    };
    Choice c = choose(win, ip(192, 168, 1, 20), Os::Windows);
    CHECK(c.found && c.viaDefaultRoute && c.primary.cidr() == "192.168.1.0/24" && c.primary.ifname == "Ethernet");
    CHECK(c.attached.size() == 1);
    c = choose(win, kZt, Os::Windows);    // ZeroTier answers first
    CHECK(c.found && c.primary.cidr() == "192.168.1.0/24");
    c = choose({ win[0], win[1], win[2] }, kZt, Os::Windows);
    CHECK(!c.found && c.fallbackHost == "10.20.30.9");

    // Linux: docker, libvirt, WireGuard and ZeroTier beside eth0
    const std::vector<Iface> lin = {
        nic("docker0", ip(172, 17, 0, 1), 16), nic("br-9a1b2c3d4e5f", ip(172, 18, 0, 1), 16), nic("virbr0", ip(192, 168, 122, 1), 24),
        nic("wg0", ip(10, 8, 0, 1), 24), nic("ztabcdef12", kZt, 24), nic("tailscale0", ip(100, 64, 0, 5), 32),
        nic("eth0", ip(192, 168, 1, 30), 24),
    };
    c = choose(lin, ip(192, 168, 1, 30), Os::Linux);
    CHECK(c.found && c.viaDefaultRoute && c.primary.ifname == "eth0" && c.attached.size() == 1);
    c = choose(lin, ip(10, 8, 0, 1), Os::Linux);
    CHECK(c.found && !c.viaDefaultRoute && c.primary.ifname == "eth0");
    CHECK(!isLanAddr(ip(172, 17, 0, 5), c, nullptr));
    // a Proxmox-style host: the address sits on vmbr0
    c = choose({ nic("vmbr0", ip(192, 168, 20, 5), 24), nic("docker0", ip(172, 17, 0, 1), 16) }, ip(192, 168, 20, 5), Os::Linux);
    CHECK(c.found && c.viaDefaultRoute && c.primary.ifname == "vmbr0");
    // a cloud server: one public address
    c = choose({ nic("ens3", ip(45, 76, 20, 11), 23) }, ip(45, 76, 20, 11), Os::Linux);
    CHECK(c.found && c.viaDefaultRoute && c.primary.cidr() == "45.76.20.0/23");
}

// Players connected while the LAN was wrong or missing, then the right network appears.
static void testReclassify() {
    const std::vector<PeerClass> peers = {
        { "Theater", ip(192, 168, 20, 50), false },     // joined as WAN, is LAN
        { "Tour", ip(192, 168, 20, 51), true },         // right already
        { "Kirk", ip(73, 20, 1, 9), false },           // WAN, stays
        { "ZT player", ip(10, 20, 30, 20), true },   // joined as LAN under the wrong subnet, is WAN
        { "Hub player", ip(127, 0, 0, 1), true },      // this machine: always LAN
    };
    const Choice good = choose({ lo(), feth(), en0() }, kEn0, Os::Mac);
    auto ch = classChanges(peers, good, nullptr, true);
    CHECK(ch.size() == 2 && ch[0] == 0 && ch[1] == 3);
    CHECK(classChanges({ peers[1], peers[2], peers[4] }, good, nullptr, true).empty());

    const Choice none = choose({ lo(), feth() }, kZt, Os::Mac);
    ch = classChanges(peers, none, nullptr, true);
    CHECK(ch.size() == 2 && ch[0] == 1 && ch[1] == 3);   // nothing is LAN but the hub's own player
    ch = classChanges(peers, none, nullptr, false);
    CHECK(ch.size() == 3 && ch[2] == 4);

    Net ov; CHECK(parseCidr("10.20.30.0/24", ov));
    ch = classChanges(peers, good, &ov, true);
    CHECK(ch.size() == 1 && ch[0] == 1);                 // override: only the ZeroTier net is LAN
}

// A bridge or virtual switch counts only while it carries the default route; a tunnel never does.
static void testSwitch() {
    const uint32_t kBr = ip(192, 168, 7, 20);
    CHECK(isSwitch(nic("bridge0", kBr, 24), Os::Mac) && isSwitch(nic("bridge100", kBr, 24), Os::Mac));
    CHECK(!isSwitch(feth(), Os::Mac) && !isSwitch(nic("utun3", kBr, 24), Os::Mac) && !isSwitch(en0(), Os::Mac));
    CHECK(isSwitch(nic("vEthernet (External)", kBr, 24, "Hyper-V Virtual Ethernet Adapter #2", 6), Os::Windows));
    CHECK(!isSwitch(nic("ZeroTier One [8056c2e21c000001]", kZt, 24, "ZeroTier Virtual Port", 6), Os::Windows));
    CHECK(!isSwitch(nic("docker0", kBr, 24), Os::Linux));

    // Mac: the network arrives over a bridge (Thunderbolt, or one made of two ports)
    Choice c = choose({ lo(), feth(), nic("bridge0", kBr, 24) }, kBr, Os::Mac);
    CHECK(c.found && c.viaDefaultRoute && c.primary.ifname == "bridge0" && c.primary.cidr() == "192.168.7.0/24");
    CHECK(isLanAddr(ip(192, 168, 7, 31), c, nullptr) && !isLanAddr(ip(10, 20, 30, 2), c, nullptr));
    auto po = passedOver({ lo(), feth(), nic("bridge0", kBr, 24) }, c, Os::Mac);
    CHECK(po.size() == 1 && po[0].ifname == "feth988");
    // the same bridge without the default route (a VM host network): not the LAN
    c = choose({ lo(), feth(), nic("bridge100", ip(192, 168, 64, 1), 24) }, kZt, Os::Mac);
    CHECK(!c.found && c.attached.empty());
    c = choose({ lo(), en0(), nic("bridge100", ip(192, 168, 64, 1), 24) }, kEn0, Os::Mac);
    CHECK(c.found && c.primary.ifname == "en0" && c.attached.size() == 1 && !isLanAddr(ip(192, 168, 64, 2), c, nullptr));
    // ZeroTier holding the default route is still never the LAN
    c = choose({ lo(), feth(), en0() }, kZt, Os::Mac);
    CHECK(c.found && !c.viaDefaultRoute && c.primary.ifname == "en0" && !isLanAddr(ip(10, 20, 30, 2), c, nullptr));
    c = choose({ lo(), feth() }, kZt, Os::Mac);
    CHECK(!c.found);
    // a self-assigned bridge address is no network
    c = choose({ lo(), nic("bridge0", ip(169, 254, 9, 9), 16) }, ip(169, 254, 9, 9), Os::Mac);
    CHECK(!c.found);

    // Windows: the wired port is bound to a Hyper-V external switch; the WSL and default switches stay out
    const std::vector<Iface> win = {
        nic("vEthernet (External)", kBr, 24, "Hyper-V Virtual Ethernet Adapter #2", 6),
        nic("vEthernet (Default Switch)", ip(172, 28, 0, 1), 20, "Hyper-V Virtual Ethernet Adapter", 6),
        nic("vEthernet (WSL (Hyper-V firewall))", ip(172, 30, 16, 1), 20, "Hyper-V Virtual Ethernet Adapter #3", 6),
        nic("ZeroTier One [8056c2e21c000001]", kZt, 24, "ZeroTier Virtual Port", 6),
    };
    c = choose(win, kBr, Os::Windows);
    CHECK(c.found && c.viaDefaultRoute && c.primary.ifname == "vEthernet (External)" && c.attached.size() == 1);
    CHECK(passedOver(win, c, Os::Windows).size() == 3);
    c = choose(win, kZt, Os::Windows);
    CHECK(!c.found);
    c = choose(win, 0, Os::Windows);
    CHECK(!c.found);
}

// A player that came in over a tunnel address of the hub machine is named.
static void testViaVirtual() {
    const std::vector<Iface> ifs = { lo(), feth(), en0(), nic("utun4", ip(10, 8, 0, 2), 32) };
    const Choice c = choose(ifs, kEn0, Os::Mac);
    const auto po = passedOver(ifs, c, Os::Mac);
    CHECK(po.size() == 2 && po[0].ifname == "feth988" && po[0].addr == kZt);
    const std::vector<PeerClass> peers = {
        { "Theater", ip(10, 20, 30, 2), false },   // over ZeroTier
        { "Tour", ip(192, 168, 20, 215), true },
        { "Kirk", ip(73, 20, 1, 9), false },
    };
    const auto v = viaVirtual(peers, po);
    CHECK(v.size() == 1 && v[0].first == 0 && po[v[0].second].ifname == "feth988");
    CHECK(viaVirtual(peers, {}).empty());
}

int main() {
    testNames();
    testPhysical();
    testZeroTierBeforeEn0();
    testEn0Only();
    testBoth();
    testAppearsLater();
    testAttached();
    testOverride();
    testWindowsLinux();
    testReclassify();
    testSwitch();
    testViaVirtual();
    std::printf("HubLanTests: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails == 0 ? 0 : 1;
}

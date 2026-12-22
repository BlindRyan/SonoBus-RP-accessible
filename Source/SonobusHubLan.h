// SPDX-License-Identifier: GPLv3-or-later WITH Appstore-exception
// Copyright (C) 2026 Jason Buecker (Random Planet)
//
// Which network is the hub's LAN. The choice is plain logic over a list of interfaces, so it can be
// tested without a network. Addresses and masks are in host byte order. Control path only.

#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace hublan {

enum class Os { Mac, Linux, Windows };
Os hostOs();

struct Iface {
    std::string name;            // en0, eth0; on Windows the name shown in Network Connections
    std::string desc;            // Windows: the adapter description
    uint32_t addr = 0, mask = 0;
    bool up = true, loopback = false, pointToPoint = false;
    int winIfType = 0;           // Windows IfType; 0 elsewhere
};

struct Net {
    uint32_t net = 0, mask = 0, addr = 0;   // addr = this machine's address in it (0 for an override)
    std::string ifname;
    int prefix() const;
    std::string cidr() const;
    bool contains(uint32_t ip) const { return mask != 0 && (ip & mask) == (net & mask); }
    bool operator==(const Net& o) const { return net == o.net && mask == o.mask && addr == o.addr && ifname == o.ifname; }
};

struct Choice {
    bool found = false;             // a physical interface with a usable IPv4 exists
    bool viaDefaultRoute = false;   // ...and it carries the default route
    Net primary;                    // the LAN subnet in use (valid when found)
    std::vector<Net> attached;      // every subnet on a physical interface, primary included
    std::string fallbackHost;       // no physical interface: the default-route address, to advertise only
    bool operator==(const Choice& o) const {
        return found == o.found && viaDefaultRoute == o.viaDefaultRoute && primary == o.primary
            && attached == o.attached && fallbackHost == o.fallbackHost;
    }
    bool operator!=(const Choice& o) const { return !(*this == o); }
};

// Tunnels, VPNs, virtual switches and the like: never the LAN.
bool isVirtual(const Iface& i, Os os);
// A bridge or a virtual switch (macOS bridge, Hyper-V switch): the machine's own network can sit on one.
// It counts as physical while it carries the default route. Tunnels and VPNs never do.
bool isSwitch(const Iface& i, Os os);
// Up, not loopback, not virtual, a real subnet (/1../30, not 169.254/16).
bool isPhysicalLan(const Iface& i, Os os);

// defaultRouteAddr = the local address the default route leaves from (0 = none).
// Primary = the physical interface with that address; else the first physical one (private ranges first).
Choice choose(const std::vector<Iface>& ifs, uint32_t defaultRouteAddr, Os os);

// LAN test for one peer address. An override subnet (--lan-subnet) decides alone;
// otherwise any subnet attached to a physical interface counts.
bool isLanAddr(uint32_t ip, const Choice& c, const Net* overrideNet);

// The address to advertise on the LAN: inside the override when one is set and an interface is in it,
// else the primary interface's address, else the fallback. Empty = none.
std::string advertisedHost(const Choice& c, const Net* overrideNet, const std::vector<Iface>& ifs, Os os);

// Connected players whose class no longer fits the networks: the indexes into `peers`.
struct PeerClass { std::string name; uint32_t ip = 0; bool isLan = false; };
std::vector<size_t> classChanges(const std::vector<PeerClass>& peers, const Choice& c, const Net* overrideNet, bool loopbackIsLan);

// The virtual interfaces left out of the choice (name, address, subnet), for the log.
std::vector<Net> passedOver(const std::vector<Iface>& ifs, const Choice& c, Os os);
// Connected players that are not LAN and whose address is inside one of those: {index into `peers`, index into `nets`}.
std::vector<std::pair<size_t, size_t>> viaVirtual(const std::vector<PeerClass>& peers, const std::vector<Net>& nets);

// One line for the log and the status display, e.g. "192.168.20.0/24 (en0)".
std::string shownText(const Choice& c, const Net* overrideNet);

bool parseCidr(const std::string& text, Net& out);
std::string ipText(uint32_t ip);

// This machine, now.
std::vector<Iface> enumerate();
uint32_t defaultRouteAddr();

} // namespace hublan

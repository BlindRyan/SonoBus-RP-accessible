// SPDX-License-Identifier: GPLv3-or-later WITH Appstore-exception
// Copyright (C) 2026 Jason Buecker (Random Planet)
//
// Wrong passwords per address, for the web page's sign-in and for the stage password: kMaxWrong different wrong
// passwords from one address inside kWindowMs refuse that address for kBlockMs. The same wrong password sent again
// (a browser or a player's app repeating itself) is not a new guess. The table is capped; the address heard from
// longest ago makes room. Each user of the class keeps its own table on one thread.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>

class HubLoginLimit {
public:
    static constexpr int kMaxWrong = 5;
    static constexpr int kMaxWrongLocal = 30;   // the hub's own network: far more room, but not without end (a proxy in
                                                // front of the hub makes everybody look local)
    static constexpr long long kWindowMs = 15LL * 60 * 1000, kBlockMs = 15LL * 60 * 1000;

    // 2 = the hub's own machine (loopback): never counted. 1 = the hub's local network (a private address inside the
    // subnet of one of this machine's adapters): counted with a far higher limit. 0 = anywhere else.
    // Addresses are IPv4 in network order.
    static int locality(uint32_t ipNet);   // in SonobusHubWeb.cpp

    static int maxWrong(bool local) { return local ? kMaxWrongLocal : kMaxWrong; }

    // How much longer this address is refused, 0 = not refused.
    long long blockedForMs(uint32_t ip, long long nowMs) {
        const auto it = mTable.find(ip);
        if (it == mTable.end() || it->second.blockedUntilMs == 0) return 0;
        if (nowMs < it->second.blockedUntilMs) return it->second.blockedUntilMs - nowMs;
        mTable.erase(it);   // the block is over: a clean start
        return 0;
    }

    // Counts a wrong password. Returns how many different ones this address has sent (it is refused from here on when
    // that is maxWrong), or 0 when this one was counted before.
    int wrong(uint32_t ip, long long nowMs, size_t pwHash, bool local) {
        auto it = mTable.find(ip);
        if (it == mTable.end()) {
            if (mTable.size() >= kTableMax) {
                // Blocked addresses stay while any other can go.
                auto oldest = mTable.end();
                for (auto i = mTable.begin(); i != mTable.end(); ++i) {
                    const bool iBlocked = i->second.blockedUntilMs > nowMs;
                    if (oldest == mTable.end()) { oldest = i; continue; }
                    const bool oBlocked = oldest->second.blockedUntilMs > nowMs;
                    if (iBlocked != oBlocked ? oBlocked : i->second.lastMs < oldest->second.lastMs) oldest = i;
                }
                if (oldest != mTable.end()) mTable.erase(oldest);
            }
            it = mTable.emplace(ip, Track()).first;
        }
        Track& t = it->second;
        if (t.wrong == 0 || nowMs - t.firstWrongMs > kWindowMs) { t.wrong = 0; t.firstWrongMs = nowMs; }
        t.lastMs = nowMs;
        constexpr int kSlots = (int) (sizeof(t.tried) / sizeof(t.tried[0]));
        static_assert(kSlots >= kMaxWrong, "one slot per counted password");
        for (int i = 0; i < (std::min)(t.wrong, kSlots); ++i) if (t.tried[i] == pwHash) return 0;   // the same wrong password again
        t.tried[t.wrong % kSlots] = pwHash;   // past the slots (local network only) the newest replace the oldest
        if (++t.wrong >= maxWrong(local)) t.blockedUntilMs = nowMs + kBlockMs;
        return t.wrong;
    }

    void right(uint32_t ip) { if (!mTable.empty()) mTable.erase(ip); }
    void clear() { mTable.clear(); }

private:
    static constexpr size_t kTableMax = 1024;
    struct Track { int wrong = 0; long long firstWrongMs = 0, blockedUntilMs = 0, lastMs = 0; size_t tried[5] = {}; };
    std::map<uint32_t, Track> mTable;
};

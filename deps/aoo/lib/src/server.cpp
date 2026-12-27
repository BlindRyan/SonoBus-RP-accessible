/* Copyright (c) 2010-Now Christof Ressi, Winfried Ritsch and others.
 * For information on usage and redistribution, and for a DISCLAIMER OF ALL
 * WARRANTIES, see the file, "LICENSE.txt," in this distribution.  */

#include "server.hpp"
#include <cstring>   // Memcmp for the port-check probe
#include <cstdio>
#include <cstdlib>
#include <mutex>

#include <functional>
#include <algorithm>
#include <iostream>
#include <map>
#include <random>
#ifndef _WIN32
#include <sys/resource.h>
#endif

#define AOONET_MSG_CLIENT_PING \
    AOO_MSG_DOMAIN AOONET_MSG_CLIENT AOONET_MSG_PING

#define AOONET_MSG_CLIENT_LOGIN \
    AOO_MSG_DOMAIN AOONET_MSG_CLIENT AOONET_MSG_LOGIN

#define AOONET_MSG_CLIENT_REPLY \
    AOO_MSG_DOMAIN AOONET_MSG_CLIENT AOONET_MSG_REPLY

#define AOONET_MSG_CLIENT_GROUP_PUBLIC \
    AOO_MSG_DOMAIN AOONET_MSG_CLIENT AOONET_MSG_GROUP AOONET_MSG_PUBLIC

#define AOONET_MSG_CLIENT_GROUP_PUBLIC_ADD \
    AOO_MSG_DOMAIN AOONET_MSG_CLIENT AOONET_MSG_GROUP AOONET_MSG_PUBLIC AOONET_MSG_ADD

#define AOONET_MSG_CLIENT_GROUP_PUBLIC_DEL \
    AOO_MSG_DOMAIN AOONET_MSG_CLIENT AOONET_MSG_GROUP AOONET_MSG_PUBLIC AOONET_MSG_DEL


#define AOONET_MSG_CLIENT_GROUP_JOIN \
    AOO_MSG_DOMAIN AOONET_MSG_CLIENT AOONET_MSG_GROUP AOONET_MSG_JOIN

#define AOONET_MSG_CLIENT_GROUP_LEAVE \
    AOO_MSG_DOMAIN AOONET_MSG_CLIENT AOONET_MSG_GROUP AOONET_MSG_LEAVE

#define AOONET_MSG_CLIENT_PEER_JOIN \
    AOO_MSG_DOMAIN AOONET_MSG_CLIENT AOONET_MSG_PEER AOONET_MSG_JOIN

#define AOONET_MSG_CLIENT_PEER_LEAVE \
    AOO_MSG_DOMAIN AOONET_MSG_CLIENT AOONET_MSG_PEER AOONET_MSG_LEAVE

#define AOONET_MSG_GROUP_JOIN \
    AOONET_MSG_GROUP AOONET_MSG_JOIN

#define AOONET_MSG_GROUP_LEAVE \
    AOONET_MSG_GROUP AOONET_MSG_LEAVE

#define AOONET_MSG_GROUP_PUBLIC \
    AOONET_MSG_GROUP AOONET_MSG_PUBLIC


namespace aoo {
namespace net {

char * copy_string(const char * s);

// Hub hooks, defined further down.
extern std::atomic<server*> g_sbServer;
extern std::mutex g_sbKickMutex;
extern std::mutex g_sbHubLanMutex;
extern bool g_sbHubLanPending;
extern std::string g_sbHubLanCidr, g_sbHubLanLocalIp;
extern std::string g_sbHubPublicIp;
extern int g_sbHubPublicPort;
static const char* const kSbHubUser = "SonoBus-Hub";   // the hub's own member of its group
extern std::vector<std::string> g_sbKickNames;
static void sb_conn_event(const char* kind, const ip_address& a, const std::string& user, const std::string& group, const std::string& detail);
// Lines that anyone who reaches the port can cause: a burst of each kind, then one every 10 s. Server thread only.
static bool sb_log_ok(const char* kind){
    struct bucket { double left = 40.0; std::chrono::steady_clock::time_point at = std::chrono::steady_clock::now(); };
    static std::map<std::string, bucket> buckets;
    auto& b = buckets[kind];
    const auto now = std::chrono::steady_clock::now();
    b.left += std::chrono::duration<double>(now - b.at).count() / 10.0;
    if (b.left > 40.0) b.left = 40.0;
    b.at = now;
    if (b.left < 1.0) return false;
    b.left -= 1.0;
    return true;
}
// Why a player's connection ended, from the socket result (0 = the other side closed it in order).
static std::string sb_close_reason(int err){
#ifdef _WIN32
    const bool reset = err == WSAECONNRESET, timedOut = err == WSAETIMEDOUT, aborted = err == WSAECONNABORTED;
#else
    const bool reset = err == ECONNRESET || err == EPIPE, timedOut = err == ETIMEDOUT, aborted = err == ECONNABORTED;
#endif
    if (err == 0) return "reason: closed by the other side (Disconnect, quit or the app ended)";
    if (reset) return "reason: connection reset (the app or computer at the other end went away at once, or a router dropped the connection)";
    if (timedOut) return "reason: timeout (no answer for about 30 s: the network path was lost)";
    if (aborted) return "reason: connection aborted by this computer's network (timeout or adapter reset)";
    return "reason: socket error " + std::to_string(err) + " (" + aoo::net::socket_strerror(err) + ")";
}
} // net
} // aoo

/*//////////////////// AoO server /////////////////////*/

aoonet_server * aoonet_server_new(int port, int32_t *err) {
    int val = 0;

    // make 'any' address
    sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = INADDR_ANY;
    sa.sin_port = htons(port);

    // create and bind UDP socket
    int udpsocket = socket(AF_INET, SOCK_DGRAM, 0);
    if (udpsocket < 0){
        *err = aoo::net::socket_errno();
        LOG_ERROR("aoo_server: couldn't create UDP socket (" << *err << ")");
        return nullptr;
    }

    // set non-blocking
    // (this is not necessary on Windows, because WSAEventSelect will do it automatically)
#ifndef _WIN32
    val = 1;
    if (ioctl(udpsocket, FIONBIO, (char *)&val) < 0){
        *err = aoo::net::socket_errno();
        LOG_ERROR("aoo_server: couldn't set socket to non-blocking (" << *err << ")");
        aoo::net::socket_close(udpsocket);
        return nullptr;
    }
#endif

    if (bind(udpsocket, (sockaddr *)&sa, sizeof(sa)) < 0){
        *err = aoo::net::socket_errno();
        LOG_ERROR("aoo_server: couldn't bind UDP socket (" << *err << ")");
        aoo::net::socket_close(udpsocket);
        return nullptr;
    }

    // create TCP socket
    int tcpsocket = socket(AF_INET, SOCK_STREAM, 0);
    if (tcpsocket < 0){
        *err = aoo::net::socket_errno();
        LOG_ERROR("aoo_server: couldn't create TCP socket (" << *err << ")");
        aoo::net::socket_close(udpsocket);
        return nullptr;
    }

    // set SO_REUSEADDR
    val = 1;
    if (setsockopt(tcpsocket, SOL_SOCKET, SO_REUSEADDR,
                      (char *)&val, sizeof(val)) < 0)
    {
        *err = aoo::net::socket_errno();
        LOG_ERROR("aoo_server: couldn't set SO_REUSEADDR (" << *err << ")");
        aoo::net::socket_close(tcpsocket);
        aoo::net::socket_close(udpsocket);
        return nullptr;
    }

    // set TCP_NODELAY
    val = 1;
    if (setsockopt(tcpsocket, IPPROTO_TCP, TCP_NODELAY, (char *)&val, sizeof(val)) < 0){
        LOG_WARNING("aoo_server: couldn't set TCP_NODELAY");
        // ignore
    }

    // set non-blocking
    // (this is not necessary on Windows, because WSAEventSelect will do it automatically)
#ifndef _WIN32
    val = 1;
    if (ioctl(tcpsocket, FIONBIO, (char *)&val) < 0){
        *err = aoo::net::socket_errno();
        LOG_ERROR("aoo_server: couldn't set socket to non-blocking (" << *err << ")");
        aoo::net::socket_close(tcpsocket);
        aoo::net::socket_close(udpsocket);
        return nullptr;
    }
#endif

    // bind TCP socket
    if (bind(tcpsocket, (sockaddr *)&sa, sizeof(sa)) < 0){
        *err = aoo::net::socket_errno();
        LOG_ERROR("aoo_server: couldn't bind TCP socket (" << *err << ")");
        aoo::net::socket_close(tcpsocket);
        aoo::net::socket_close(udpsocket);
        return nullptr;
    }

    // listen
    if (listen(tcpsocket, 32) < 0){
        *err = aoo::net::socket_errno();
        LOG_ERROR("aoo_server: listen() failed (" << *err << ")");
        aoo::net::socket_close(tcpsocket);
        aoo::net::socket_close(udpsocket);
        return nullptr;
    }

    return new aoo::net::server(tcpsocket, udpsocket);
}

aoo::net::server::server(int tcpsocket, int udpsocket)
    : tcpsocket_(tcpsocket), udpsocket_(udpsocket)
{
    { std::lock_guard<std::mutex> lk(g_sbHubLanMutex); g_sbHubLanPending = false; g_sbHubPublicIp.clear(); }   // nothing left over from a server before this one
    g_sbServer.store(this, std::memory_order_release);
#ifdef _WIN32
    waitevent_ = CreateEvent(NULL, FALSE, FALSE, NULL);
    tcpevent_ = WSACreateEvent();
    udpevent_ = WSACreateEvent();
    WSAEventSelect(tcpsocket_, tcpevent_, FD_ACCEPT);
    WSAEventSelect(udpsocket_, udpevent_, FD_READ | FD_WRITE);
#else
    if (pipe(waitpipe_) != 0){
        // TODO handle error
    }
#endif
    commands_.resize(256, 1);
    events_.resize(256, 1);
}

void aoonet_server_free(aoonet_server *server){
    // cast to correct type because base class
    // has no virtual destructor!
    delete static_cast<aoo::net::server *>(server);
}

aoo::net::server::~server() {
    server* self = this;
    g_sbServer.compare_exchange_strong(self, nullptr);
#ifdef _WIN32
    CloseHandle(waitevent_);
    WSACloseEvent(tcpevent_);
    WSACloseEvent(udpevent_);
#else
    close(waitpipe_[0]);
    close(waitpipe_[1]);
#endif

    socket_close(tcpsocket_);
    socket_close(udpsocket_);
}

int32_t aoonet_server_run(aoonet_server *server){
    return server->run();
}

int32_t aoo::net::server::run(){
    while (!quit_.load()){
        // wait for networking or other events
        wait_for_event();

        if (quit_.load()) {
            break;
        }

        // handle commands
        while (commands_.read_available()){
            std::unique_ptr<icommand> cmd;
            commands_.read(cmd);
            cmd->perform(*this);
        }

        std::vector<std::string> kicks;
        {
            std::lock_guard<std::mutex> lk(g_sbKickMutex);
            kicks.swap(g_sbKickNames);
        }
        for (auto& name : kicks){
            for (auto& c : clients_){
                if (c->is_active() && c->sb_user_name() == name){
                    sb_conn_event("kicked", c->source_addr(), name, "", "removed by the host");
                    c->sb_close_why = "reason: removed by the host";
                    c->close(true);
                }
            }
        }
        // The hub's LAN changed (network came up late, address change): new subnet, new local address of the hub's member.
        // Or its public address was found: players who join from now on are given it.
        {
            std::string cidr, ip, pub; bool pending = false; int pubPort = 0;
            {
                std::lock_guard<std::mutex> lk(g_sbHubLanMutex);
                pending = g_sbHubLanPending; g_sbHubLanPending = false;
                cidr = g_sbHubLanCidr; ip = g_sbHubLanLocalIp;
                pub.swap(g_sbHubPublicIp); pubPort = g_sbHubPublicPort;
            }
            if (auto u = pub.empty() ? nullptr : find_user(kSbHubUser); u && u->endpoint){
                u->endpoint->public_address = ip_address(pub, pubPort);
                std::cerr << "[SRV] hub public address now " << pub << ":" << pubPort << "\n";
            }
            if (pending){
                set_lan_subnet(cidr.c_str());
                sb_hub_local_ip_ = ip;
                if (auto u = find_user(kSbHubUser); u && u->endpoint && !ip.empty()
                        && u->endpoint->source_addr().name().rfind("127.", 0) == 0){
                    const int port = u->endpoint->local_address.port();
                    u->endpoint->local_address = ip_address(ip, port);
                    std::cerr << "[SRV] hub LAN now: subnet " << (cidr.empty() ? "none" : cidr)
                              << ", hub local address " << ip << ":" << port << "\n";
                }
            }
        }
    }

    // need to close all the clients sockets without
    // having them send anything out, so that active communication
    // between connected peers can continue if the server goes down for maintainence
    for (int i = 0; i < clients_.size(); ++i){
        clients_[i]->close(false);
    }
    
    return 1;
}

int32_t aoonet_server_quit(aoonet_server *server){
    return server->quit();
}

int32_t aoo::net::server::quit(){
    quit_.store(true);
    signal();
    return 0;
}

int32_t aoonet_server_events_available(aoonet_server *server){
    return server->events_available();
}

int32_t aoo::net::server::events_available(){
    return 0;
}

int32_t aoonet_server_handle_events(aoonet_server *server, aoo_eventhandler fn, void *user){
    return server->handle_events(fn, user);
}

int32_t aoo::net::server::handle_events(aoo_eventhandler fn, void *user){
    // always thread-safe
    auto n = events_.read_available();
    if (n > 0){
        // copy events
        auto events = (ievent **)alloca(sizeof(ievent *) * n);
        auto vec = (const aoo_event **)alloca(sizeof(aoo_event *) * n); // adjusted pointers
        for (int i = 0; i < n; ++i){
            std::unique_ptr<ievent> ptr;
            events_.read(ptr);
            events[i] = ptr.release(); // get raw pointer
            vec[i] = &events[i]->event_; // adjust pointer
        }
        // send events
        fn(user, vec, n);
        // manually free events
        for (int i = 0; i < n; ++i){
            delete events[i];
        }
    }
    return n;
}

namespace aoo {
namespace net {

std::string server::error_to_string(error e){
    switch (e){
    case server::error::access_denied:
        return "access denied";
    case server::error::permission_denied:
        return "permission denied";
    case server::error::wrong_password:
        return "wrong password";
    case server::error::name_in_use:
        return "this name is already on the stage from another computer; try again in about 30 seconds";
    default:
        return "unknown error";
    }
}

static bool sb_same_player(std::string a, std::string b);

std::shared_ptr<user> server::get_user(const std::string& name,
                                       const std::string& pwd, const ip_address& from, error& e)
{
    auto usr = find_user(name);
    if (usr){
        // Reconnect wins: a new LOGIN with an existing username means the prior session is stale (e.g. a
        // relaunch before the poll loop saw the FIN). close(notify=true) broadcasts PEER_LEAVE for the old
        // session before the new one joins; usr->endpoint is then nullptr and the password check follows.
        // This runs before any password is checked, so only the same player may replace a live session:
        // a login from another address is refused and the live session stays (it is dropped by the
        // keepalive within about 30 s if it is really gone).
        if (usr->endpoint){
            const std::string oldIp = usr->endpoint->source_addr().name();
            if (!sb_same_player(oldIp, from.name())){
                e = error::name_in_use;
                return nullptr;
            }
            if (sb_log_ok("replaced")) std::cerr << "[SRV] LOGIN evicting stale session for user='"
                      << name << "' (same player, " << oldIp << ")\n";
            usr->endpoint->sb_close_why = "reason: replaced by a new login with the same name";
            usr->endpoint->close(true);
            // usr->endpoint is now nullptr (cleared by user::on_close).
        }
        // check password for existing user
        if (usr->password == pwd){
            e = error::none;
            return usr;
        } else {
            e = error::wrong_password;
            return nullptr;
        }
    } else {
        // create new user (LATER add option to disallow this)
        if (true){
            usr = std::make_shared<user>(name, pwd);
            users_.push_back(usr);
            e = error::none;
            return usr;
        } else {
            e = error::permission_denied;
            return nullptr;
        }
    }
}

std::shared_ptr<user> server::find_user(const std::string& name)
{
    for (auto& usr : users_){
        if (usr->name == name){
            return usr;
        }
    }
    return nullptr;
}

std::string encrypt(const std::string& input);   // client.cpp: passwords travel as MD5 hex

// Hub-owned group policy. The hub sets it before its built-in server starts: the server then serves
// ONLY the hub's group, with the hub's password. No early joiner can create the group with their own
// password (and lock the hub out), and nobody can open other groups on this server.
std::mutex g_sbGroupPolicyMutex;
bool g_sbGroupPolicyOn = false;
bool g_sbGroupPolicyOpen = true;   // hub has no password: anyone with the group name gets in, whatever password they send
std::string g_sbGroupPolicyName, g_sbGroupPolicyPwd;
std::string g_sbHubMemberName, g_sbHubMemberPwd;   // the hub's own login: its name is refused to anyone without this password
// The hub's own member gets every player's address and stands for the hub at the players: nobody else may use its name.
static bool sb_hub_name_refused(const std::string& name, const std::string& pwd){
    std::lock_guard<std::mutex> lk(g_sbGroupPolicyMutex);
    if (!g_sbGroupPolicyOn || (name != kSbHubUser && name != g_sbHubMemberName)) return false;
    return g_sbHubMemberPwd.empty() || name != g_sbHubMemberName || pwd != g_sbHubMemberPwd;
}
// Stage limits and kicks, decided by the hub. The gate returns 1 to admit; 0 with a reason for the player; 2 = not yet:
// the connection is closed without an answer and the player connects again by itself.
typedef int (*sb_join_gate_fn)(const char* ip, const char* user, int others, char* why, int whylen);
std::atomic<sb_join_gate_fn> g_sbJoinGate{nullptr};
// Whether two addresses are the same player, decided by the hub (its own site reached through the router and over
// its local network counts as one). Without the hub only equal addresses match. Returns 1 for the same player.
typedef int (*sb_same_player_fn)(const char* a, const char* b);
std::atomic<sb_same_player_fn> g_sbSamePlayer{nullptr};
static bool sb_same_player(std::string a, std::string b){
    if (a.rfind("::ffff:", 0) == 0) a = a.substr(7);
    if (b.rfind("::ffff:", 0) == 0) b = b.substr(7);
    if (a.empty() || b.empty() || a == b) return true;
    auto fn = g_sbSamePlayer.load(std::memory_order_acquire);
    return fn && fn(a.c_str(), b.c_str()) != 0;
}
// Wrong stage passwords per address, counted by the hub. what: -1 = is this address refused right now (1 = yes),
// 0 = it sent this wrong password, 1 = it sent the right one.
typedef int (*sb_password_limit_fn)(const char* ip, const char* password, int what);
std::atomic<sb_password_limit_fn> g_sbPasswordLimit{nullptr};
std::mutex g_sbKickMutex;
std::vector<std::string> g_sbKickNames;   // closed by the run loop, which owns the client list
std::atomic<server*> g_sbServer{nullptr};
std::atomic<int> g_sbStageMaxPlayers{0};
std::atomic<int> g_sbStageMaxChannels{0};   // per player; 0 = no limit
// A hub stage relays every stream, so players never need each other's address: they are told a placeholder.
// A stage whose players connect directly would set this.
std::atomic<bool> g_sbSharePeerAddresses{false};
std::atomic<bool> g_sbHubStage{false};   // a hub owns this server (set with the group policy)
// A stage ping that reaches the hub through the hub's own router is answered with the hub's local address too
std::mutex g_sbHubLanMutex;   // a LAN change asked for by the hub, applied by the run loop
bool g_sbHubLanPending = false;
std::string g_sbHubLanCidr, g_sbHubLanLocalIp;
std::string g_sbHubPublicIp;       // same: a public address found after the start, empty = nothing new
int g_sbHubPublicPort = 0;
std::mutex g_sbLanHintMutex;
std::string g_sbLanHintGateway, g_sbLanHintPublic, g_sbLanHintHost;
int g_sbLanHintPort = 0;
// Connection/security events (tcp connect, login, join/refusals, leave, disconnect, bad
// messages) -> SonobusHubServer::connLog (timestamped [HUB-CONN] lines in hub.log + the web page's Log tab).
typedef void (*sb_conn_event_fn)(const char* kind, const char* addr, const char* user, const char* group, const char* detail);
std::atomic<sb_conn_event_fn> g_sbConnEventHandler{nullptr};
static void sb_conn_event(const char* kind, const ip_address& a, const std::string& user, const std::string& group, const std::string& detail){
    if (auto fn = g_sbConnEventHandler.load(std::memory_order_acquire)){
        const std::string addr = std::string(a.name()) + ":" + std::to_string(a.port());
        fn(kind, addr.c_str(), user.c_str(), group.c_str(), detail.c_str());
    }
}

std::shared_ptr<group> server::get_group(const std::string& name,
                                         const std::string& pwd,
                                         bool is_public,
                                         error& e)
{
    {
        std::lock_guard<std::mutex> lk(g_sbGroupPolicyMutex);
        if (g_sbGroupPolicyOn){
            if (name != g_sbGroupPolicyName){
                if (sb_log_ok("group")) LOG_WARNING("aoo_server: group '" << name << "' refused (this hub serves only '" << g_sbGroupPolicyName << "')");
                e = error::permission_denied;
                return nullptr;
            }
            if (!g_sbGroupPolicyOpen && pwd != g_sbGroupPolicyPwd){   // open hub: a player's stale saved password must not lock them out
                if (sb_log_ok("password")) LOG_WARNING("aoo_server: wrong password for group '" << name << "'");
                e = error::wrong_password;
                return nullptr;
            }
            auto grp = find_group(name);
            if (!grp){
                grp = std::make_shared<group>(name, g_sbGroupPolicyPwd, is_public);
                groups_.push_back(grp);
            } else if (grp->is_public != is_public){
                e = error::permission_denied;
                return nullptr;
            }
            e = error::none;
            return grp;
        }
    }
    auto grp = find_group(name);
    if (grp){
        // check password for existing group
        if (grp->is_public != is_public) {
            e = error::permission_denied;
            return nullptr;
        }
        else if (grp->password == pwd){
            e = error::none;
            return grp;
        } else {
            e = error::wrong_password;
            return nullptr;
        }
    } else {
        // create new group (LATER add option to disallow this)
        if (true){
            grp = std::make_shared<group>(name, pwd, is_public);
            groups_.push_back(grp);
            e = error::none;
            return grp;
        } else {
            e = error::permission_denied;
            return nullptr;
        }
    }
}

std::shared_ptr<group> server::find_group(const std::string& name)
{
    for (auto& grp : groups_){
        if (grp->name == name){
            return grp;
        }
    }
    return nullptr;
}

int32_t server::get_group_count() const
{
    return (int32_t) groups_.size();
}

int32_t server::get_user_count() const
{
    return (int32_t) users_.size();
}

int32_t server::set_lan_subnet(const char *cidr)
{
    if (!cidr || !*cidr) {
        lan_subnet_set_ = false;
        return 1;
    }
    std::string s(cidr);
    auto slash = s.find('/');
    if (slash == std::string::npos) {
        LOG_ERROR("aoo_server: set_lan_subnet: missing '/' in CIDR " << cidr);
        return 0;
    }
    std::string ip = s.substr(0, slash);
    int prefix = std::atoi(s.substr(slash + 1).c_str());
    if (prefix < 0 || prefix > 32) {
        LOG_ERROR("aoo_server: set_lan_subnet: bad prefix " << prefix);
        return 0;
    }
    struct in_addr addr;
    if (inet_pton(AF_INET, ip.c_str(), &addr) != 1) {
        LOG_ERROR("aoo_server: set_lan_subnet: bad IP " << ip);
        return 0;
    }
    lan_subnet_net_ = addr.s_addr; // network byte order
    if (prefix == 0) {
        lan_subnet_mask_ = 0;
    } else {
        lan_subnet_mask_ = htonl(0xFFFFFFFFu << (32 - prefix));
    }
    lan_subnet_set_ = true;
    std::cerr << "[SRV] LAN subnet classification enabled: " << ip << "/" << prefix << "\n";
    return 1;
}

// Run-scoped switch: environment first, then the hub's taps file (SB_TAPS_FILE). Read once, server thread only.
static int sb_switch_int(const char* name, int def){
    if (const char* e = std::getenv(name); e && *e) return std::atoi(e);
    if (const char* tf = std::getenv("SB_TAPS_FILE"); tf && *tf){
        if (FILE* f = std::fopen(tf, "r")){
            char line[256]; const size_t n = std::strlen(name); int out = def;
            while (std::fgets(line, sizeof(line), f)){
                if (!std::strncmp(line, name, n) && line[n] == '='){ out = std::atoi(line + n + 1); break; }
            }
            std::fclose(f);
            return out;
        }
    }
    return def;
}

// SB_HUB_LOOPBACK_FIX (default 1): two endpoints that both reached this server over loopback are told each
// other's loopback address. The kernel sources a loopback-bound datagram from 127.0.0.1 on every platform, so a
// peer told the LAN address while the other side's stream arrives from 127.0.0.1 never matches: token fallback,
// no control messages, a re-invite for as long as the session runs.
static bool loopback_peers_fix(){
    static const bool v = sb_switch_int("SB_HUB_LOOPBACK_FIX", 1) != 0;
    return v;
}

static bool is_loopback_name(const std::string& n){
    return n == "::1" || n.rfind("127.", 0) == 0;
}

// SB_HUB_PEER_ADDRS=1 (default 0): tell players each other's real address, as a server without a hub does.
static bool share_peer_addresses(){
    static const bool forced = sb_switch_int("SB_HUB_PEER_ADDRS", 0) != 0;
    if (forced || g_sbSharePeerAddresses.load(std::memory_order_relaxed)) return true;
    return !g_sbHubStage.load(std::memory_order_relaxed);   // no hub: the players connect directly
}

// A placeholder for another player's address: one per name, in 0.0.0.0/8, which no system routes.
static std::string placeholder_address(const std::string& user){
    uint32_t h = 2166136261u;
    for (unsigned char c : user) { h ^= c; h *= 16777619u; }
    h &= 0xffffffu; if (h == 0) h = 1;
    return "0." + std::to_string((h >> 16) & 0xff) + "." + std::to_string((h >> 8) & 0xff) + "." + std::to_string(h & 0xff);
}

bool server::is_lan_address(const ip_address &a) const
{
    if (!lan_subnet_set_) return false;
    auto *sa = (const struct sockaddr *)&a.address;
    if (sa->sa_family != AF_INET) return false;
    auto *sin = (const struct sockaddr_in *)sa;
    return (sin->sin_addr.s_addr & lan_subnet_mask_) ==
           (lan_subnet_net_ & lan_subnet_mask_);
}

void server::on_user_joined(user &usr){
    auto e = std::make_unique<user_event>(AOONET_SERVER_USER_JOIN_EVENT,
                                          usr.name.c_str());
    push_event(std::move(e));
}

void server::on_user_left(user &usr){
    auto e = std::make_unique<user_event>(AOONET_SERVER_USER_LEAVE_EVENT,
                                          usr.name.c_str());
    push_event(std::move(e));
}

void server::on_user_joined_group(user& usr, group& grp){
    std::cerr << "[SRV] JOIN user='" << usr.name << "' group='" << grp.name
              << "' (group now has " << grp.users().size() << " user(s))\n";
    // 1) send the new member to existing group members
    // 2) send existing group members to the new member
    for (auto& peer : grp.users()){
        if (peer.get() != &usr){
            {
                const bool real = share_peer_addresses() || peer->name == kSbHubUser || usr.name == kSbHubUser;
                auto at = [&](user& u) { return real ? u.endpoint->public_address.name() + ":" + std::to_string(u.endpoint->public_address.port())
                                                     : std::string("a placeholder (") + placeholder_address(u.name) + ")"; };
                std::cerr << "[SRV]   notifying '" << peer->name << "' about '" << usr.name << "' at " << at(usr) << "\n";
                std::cerr << "[SRV]   notifying '" << usr.name << "' about '" << peer->name << "' at " << at(*peer) << "\n";
            }
            char buf[AOO_MAXPACKETSIZE];

            const bool share = share_peer_addresses();
            auto notify = [&](client_endpoint* dest, const user& to, user& u){
                auto e = u.endpoint;

                // Per-peer LAN/WAN classification: a recipient on the configured LAN subnet gets the source
                // peer's LAN (local) address in BOTH the public and local fields, because the claimed public
                // address may be unreachable from the LAN side. WAN recipients get the defaults.
                std::string pub_name = e->public_address.name();
                int pub_port = e->public_address.port();
                std::string loc_name = e->local_address.name();
                int loc_port = e->local_address.port();
                // The hub's own client endpoint reaches this server over loopback, so loopback counts as LAN.
                // Otherwise it gets a LAN player's hairpinned router address and its UDP link to that player times out.
                const std::string dest_name = dest->source_addr().name();
                const bool dest_is_loopback = is_loopback_name(dest_name);
                // The hub needs every player's address and every player needs the hub's. Nobody else needs any.
                const bool hide = !share && u.name != kSbHubUser && to.name != kSbHubUser;
                if (hide) {
                    pub_name = loc_name = placeholder_address(u.name);
                    pub_port = loc_port = 9;
                } else if (loopback_peers_fix() && dest_is_loopback && is_loopback_name(e->source_addr().name())) {
                    // Both on this machine: one loopback address each way. The UDP port is the same on every local
                    // address (one socket, no NAT), so the claimed port is kept.
                    pub_name = loc_name = "127.0.0.1";
                    pub_port = loc_port = loc_port > 0 ? loc_port : pub_port;
                    std::cerr << "[SRV]     loopback recipient '" << dest_name
                              << "': advertising '" << u.name << "' as loopback "
                              << pub_name << ":" << pub_port << "\n";
                } else if (lan_subnet_set_ && (is_lan_address(dest->source_addr()) || dest_is_loopback)
                    && is_lan_address(e->local_address)) {
                    pub_name = e->local_address.name();
                    pub_port = e->local_address.port();
                    // loc_name/loc_port already equal the local-address values.
                    std::cerr << "[SRV]     LAN-classified recipient '" << dest->source_addr().name()
                              << "': advertising '" << u.name << "' as LAN-only "
                              << pub_name << ":" << pub_port << "\n";
                } else if (u.name == kSbHubUser && !dest_is_loopback && (is_loopback_name(pub_name) || pub_name.rfind("0.", 0) == 0)) {
                    // The hub's own login came over loopback and its public address is not known: nobody else can use 127.0.0.1
                    pub_name = loc_name;
                    pub_port = loc_port;
                }

                osc::OutboundPacketStream msg(buf, sizeof(buf));
                msg << osc::BeginMessage(AOONET_MSG_CLIENT_PEER_JOIN)
                    << grp.name.c_str() << u.name.c_str()
                    << pub_name.c_str() << pub_port
                    << loc_name.c_str() << loc_port
                    << e->token
                    << osc::EndMessage;

                dest->send_message(msg.Data(), (int32_t) msg.Size());
            };

            // notify new member
            notify(usr.endpoint, usr, *peer);

            // notify existing member
            notify(peer->endpoint, *peer, usr);

        }
    }

    if (grp.is_public) {
        on_public_group_modified(grp);
    }

    auto e = std::make_unique<group_event>(AOONET_SERVER_GROUP_JOIN_EVENT,
                                          grp.name.c_str(), usr.name.c_str());
    push_event(std::move(e));
}

void server::on_user_left_group(user& usr, group& grp){
    // notify group members
    for (auto& peer : grp.users()){
        if (peer.get() != &usr){
            char buf[AOO_MAXPACKETSIZE];
            osc::OutboundPacketStream msg(buf, sizeof(buf));
            msg << osc::BeginMessage(AOONET_MSG_CLIENT_PEER_LEAVE)
                  << grp.name.c_str() << usr.name.c_str()
                  << osc::EndMessage;

            peer->endpoint->send_message(msg.Data(), (int32_t) msg.Size());
        }
    }

    if (grp.is_public) {
        on_public_group_modified(grp);

        update(); // possibly prune empty
    }

    auto e = std::make_unique<group_event>(AOONET_SERVER_GROUP_LEAVE_EVENT,
                                           grp.name.c_str(), usr.name.c_str());
    push_event(std::move(e));
}

void server::on_user_wants_public_groups(user& usr){
    // 1) send all existing public groups to the user
    for (auto& grp : groups_){
        if (!grp->is_public) continue;

        char buf[AOO_MAXPACKETSIZE];

        osc::OutboundPacketStream msg(buf, sizeof(buf));
        msg << osc::BeginMessage(AOONET_MSG_CLIENT_GROUP_PUBLIC_ADD)
        << grp->name.c_str()
        << (int32_t) grp->users().size()
        << osc::EndMessage;

        usr.endpoint->send_message(msg.Data(), (int32_t) msg.Size());
    }
}

void server::on_public_group_modified(group& grp)
{
    char buf[AOO_MAXPACKETSIZE];

    osc::OutboundPacketStream msg(buf, sizeof(buf));
    msg << osc::BeginMessage(AOONET_MSG_CLIENT_GROUP_PUBLIC_ADD)
    << grp.name.c_str()
    << (int32_t) grp.users().size()
    << osc::EndMessage;

    // notify all users who care
    for (auto & peer : users_) {
        if (peer->watch_public_groups) {
            peer->endpoint->send_message(msg.Data(), (int32_t) msg.Size());
        }
    }
}

void server::on_public_group_removed(group& grp)
{
    // notify all users who care
    char buf[AOO_MAXPACKETSIZE];

    osc::OutboundPacketStream msg(buf, sizeof(buf));
    msg << osc::BeginMessage(AOONET_MSG_CLIENT_GROUP_PUBLIC_DEL)
    << grp.name.c_str()
    << osc::EndMessage;

    // notify all users who care
    for (auto & peer : users_) {
        if (peer->watch_public_groups) {
            peer->endpoint->send_message(msg.Data(), (int32_t) msg.Size());
        }
    }
}

// Connections. Members of the stage are never closed to make room. Everybody else is, the ones that have not
// logged in first and the oldest of them first.
static constexpr int kSbUnloggedPerAddress = 16;  // a whole band behind one router may come back at the same moment
static constexpr auto kSbLoginTime = std::chrono::seconds(10);     // a player's app logs in within about 5 s
static constexpr auto kSbLoginUsual = std::chrono::seconds(3);
static constexpr int kSbAcceptsPerWake = 32;

static int sb_max_clients(){
#ifdef _WIN32
    const int most = 60;   // one wait takes 64 handles and three of them are the server's own
#else
    static const int most = []{
        // Each player also has an audio socket, and the rest of the program needs some.
        struct rlimit r;
        if (getrlimit(RLIMIT_NOFILE, &r) != 0) return 96;
        const long long files = r.rlim_cur == RLIM_INFINITY || r.rlim_cur > 1024 ? 1024 : (long long) r.rlim_cur;
        return files < 128 ? 32 : (int)((files - 64) / 2);
    }();
#endif
    const int players = g_sbStageMaxPlayers.load(std::memory_order_relaxed);
    const int want = players > 32 ? players + 1 + 32 : 64;
    return players > 0 && want < most ? want : most;
}

bool server::sb_accept(int sock, const ip_address& addr){
    const std::string ip = addr.name();
    int total = 0, same = 0, rank = 4;
    client_endpoint *oldestSame = nullptr, *spare = nullptr;
    for (auto& c : clients_){   // in order of arrival
        if (!c->is_active()) continue;
        ++total;
        if (c->sb_on_stage()) continue;
        const std::string other = c->source_addr().name();
        if (!c->sb_logged_in() && other == ip && same++ == 0) oldestSame = c.get();
        // This computer's own connections (the hub's member of the stage is one) go last.
        const int r = (c->sb_logged_in() ? 1 : 0) + (is_loopback_name(other) ? 2 : 0);
        if (r < rank){ rank = r; spare = c.get(); }
    }
    client_endpoint* out = nullptr;
    const char* refused = nullptr;
    if (same >= kSbUnloggedPerAddress && !is_loopback_name(ip)){
        if (std::chrono::steady_clock::now() - oldestSame->sb_since > kSbLoginUsual) out = oldestSame;
        else refused = "too many connections from this address that have not logged in";
    } else if (total >= sb_max_clients()){
        out = spare;
        if (!out) refused = "no connection is free";
    }
    if (refused){
        socket_close(sock);
        sb_conn_event("connection-refused", addr, "", "", refused);
        return false;
    }
    if (out){
        out->sb_close_why = "reason: made room for a new connection";
        out->close();
    }
    clients_.push_back(std::make_unique<client_endpoint>(*this, sock, addr));
    sb_conn_event("tcp-connect", addr, "", "", "");
    LOG_VERBOSE("aoo_server: accepted client (IP: " << ip << ", port: " << addr.port() << ")");
    return out != nullptr;
}

bool server::sb_waiting_for_login() const {
    return std::any_of(clients_.begin(), clients_.end(),
                       [](auto& c){ return c->is_active() && !c->sb_logged_in(); });
}

bool server::sb_close_unlogged(){
    bool closed = false;
    const auto now = std::chrono::steady_clock::now();
    for (auto& c : clients_){
        if (c->is_active() && !c->sb_logged_in() && now - c->sb_since > kSbLoginTime){
            c->sb_close_why = "reason: no login within 10 s";
            c->close();
            closed = true;
        }
    }
    return closed;
}

bool server::sb_was_on_stage(const std::string& ip, int64_t token) const {
    return token != 0 && std::find(sb_known_players_.begin(), sb_known_players_.end(),
                                   std::make_pair(ip, token)) != sb_known_players_.end();
}

void server::sb_remember_player(const std::string& ip, int64_t token){
    if (token == 0 || sb_was_on_stage(ip, token)) return;
    if (sb_known_players_.size() >= 256) sb_known_players_.erase(sb_known_players_.begin());
    sb_known_players_.emplace_back(ip, token);
}

void server::wait_for_event(){
    bool didclose = false;
    // Connections closed outside this function leave the list before it is waited on.
    if (std::any_of(clients_.begin(), clients_.end(), [](auto& c){ return !c->is_active(); })) update();
    const bool logins = sb_waiting_for_login();   // then the wait ends once a second to look at their time
#ifdef _WIN32
    // allocate three extra slots for master TCP socket, UDP socket and wait event
    int numevents = (clients_.size() + 3);
    auto events = (HANDLE *)alloca(numevents * sizeof(HANDLE));
    int numclients = clients_.size();
    for (int i = 0; i < numclients; ++i){
        events[i] = clients_[i]->event;
    }
    int tcpindex = numclients;
    int udpindex = numclients + 1;
    int waitindex = numclients + 2;
    events[tcpindex] = tcpevent_;
    events[udpindex] = udpevent_;
    events[waitindex] = waitevent_;

    DWORD result = WaitForMultipleObjects(numevents, events, FALSE, logins ? 1000 : INFINITE);

    WSANETWORKEVENTS ne;
    memset(&ne, 0, sizeof(ne));

    int index = result - WAIT_OBJECT_0;
    if (index == tcpindex){
        WSAEnumNetworkEvents(tcpsocket_, tcpevent_, &ne);

        if (ne.lNetworkEvents & FD_ACCEPT){
            // accept new clients
            for (int n = 0; n < kSbAcceptsPerWake; ++n){
                ip_address addr;
                auto sock = accept(tcpsocket_, (struct sockaddr *)&addr.address, &addr.length);
                if (sock != INVALID_SOCKET){
                    if (sb_accept((int)sock, addr)) didclose = true;
                } else {
                    int err = socket_errno();
                    if (err != WSAEWOULDBLOCK){
                        LOG_ERROR("aoo_server: couldn't accept client (" << err << ")");
                    }
                    break;
                }
            }
        }
    } else if (index == udpindex){
        WSAEnumNetworkEvents(udpsocket_, udpevent_, &ne);

        if (ne.lNetworkEvents & FD_READ){
            receive_udp();
        }
    } else if (index >= 0 && index < numclients){
        // iterate over all clients, starting at index (= the first item which caused an event)
        for (int i = index; i < numclients; ++i){
            result = WaitForMultipleObjects(1, &events[i], TRUE, 0);
            if (result == WAIT_FAILED || result == WAIT_TIMEOUT){
                continue;
            }
            WSAEnumNetworkEvents(clients_[i]->socket, clients_[i]->event, &ne);

            if (ne.lNetworkEvents & FD_READ){
                // receive data from client
                if (!clients_[i]->receive_data()){
                    clients_[i]->close();
                    didclose = true;
                }
            } else if (ne.lNetworkEvents & FD_CLOSE){
                // connection was closed
                int err = ne.iErrorCode[FD_CLOSE_BIT];
                LOG_VERBOSE("aoo_server: client connection was closed (" << err << ")");
                clients_[i]->sb_close_why = sb_close_reason(err);

                clients_[i]->close();
                didclose = true;
            } else {
                // ignore FD_WRITE
            }
        }
    }
#else
    // allocate three extra slots for master TCP socket, UDP socket and wait pipe
    int numfds = (int)(clients_.size() + 3);
    auto fds = (struct pollfd *)alloca(numfds * sizeof(struct pollfd));
    for (int i = 0; i < numfds; ++i){
        fds[i].events = POLLIN;
        fds[i].revents = 0;
    }
    int numclients = (int)clients_.size();
    for (int i = 0; i < numclients; ++i){
        fds[i].fd = clients_[i]->socket;
    }
    int tcpindex = numclients;
    int udpindex = numclients + 1;
    int waitindex = numclients + 2;
    fds[tcpindex].fd = tcpsocket_;
    fds[udpindex].fd = udpsocket_;
    fds[waitindex].fd = waitpipe_[0];

    // NOTE: macOS requires the negative timeout to be exactly -1!
    int result = poll(fds, numfds, logins ? 1000 : -1);
    if (result < 0){
        int err = errno;
        if (err == EINTR){
            // ?
        } else {
            LOG_ERROR("aoo_server: poll failed (" << err << ")");
            // what to do?
        }
        return;
    }

    if (fds[waitindex].revents & POLLIN){
        // clear pipe
        char c;
        read(waitpipe_[0], &c, 1);
    }

    if (quit_.load()) {
        return;
    }
    
    if (fds[tcpindex].revents & POLLIN){
        // accept new clients
        for (int n = 0; n < kSbAcceptsPerWake; ++n){
            ip_address addr;
            int sock = accept(tcpsocket_, (struct sockaddr *)&addr.address, &addr.length);
            if (sock >= 0){
                if (sb_accept(sock, addr)) didclose = true;
            } else {
                int err = socket_errno();
                if (err != EWOULDBLOCK){
                    LOG_ERROR("aoo_server: couldn't accept client (" << err << ")");
                }
                break;
            }
        }
    }

    if (fds[udpindex].revents & POLLIN){
        receive_udp();
    }


    for (int i = 0; i < numclients; ++i){
        if ((fds[i].revents & POLLIN) && clients_[i]->is_active()){
            // receive data from client
            if (!clients_[i]->receive_data()){
                clients_[i]->close();
                didclose = true;
            }
        }
    }
#endif

    if (sb_close_unlogged()) didclose = true;

    if (didclose){
        update();
    }
}

void server::update(){
    // remove closed clients
    auto result = std::remove_if(clients_.begin(), clients_.end(),
                                 [](auto& c){ return !c->is_active(); });
    clients_.erase(result, clients_.end());
    // automatically purge stale users
    // LATER add an option so that users will persist
    for (auto it = users_.begin(); it != users_.end(); ){
        if (!(*it)->is_active()){
            it = users_.erase(it);
        } else {
            ++it;
        }
    }
    // automatically purge empty groups
    // LATER add an option so that groups will persist
    for (auto it = groups_.begin(); it != groups_.end(); ){
        if ((*it)->num_users() == 0){
            if ((*it)->is_public) {
                on_public_group_removed(*(*it));
            }

            it = groups_.erase(it);
        } else {
            ++it;
        }
    }
}

// Hub port-forward self-test — count probe pings that reach the signaling server's UDP
// port from outside (the hub reads the counter; the probe is not an AOO message and is otherwise ignored).
std::atomic<uint32_t> g_sbFwprobeServerHits{0};
// The hub answers other hubs' port checks on this (always forwarded) port. Handler registered by the hub.
typedef void (*sb_fwprobe_req_fn)(const char* buf, int len, const struct sockaddr* from, int fromlen, int replyfd);
std::atomic<sb_fwprobe_req_fn> g_sbFwprobeReqHandler{nullptr};

void server::receive_udp(){
    if (udpsocket_ < 0){
        return;
    }
    // read as much data as possible until recv() would block
    while (true){
        char buf[AOO_MAXPACKETSIZE];
        ip_address addr;
        int32_t result = recvfrom(udpsocket_, buf, sizeof(buf), 0,
                               (struct sockaddr *)&addr.address, &addr.length);
        if (result > 0){
            if (result >= 16 && memcmp(buf, "/sb/fwprobe/ping", 16) == 0){
                g_sbFwprobeServerHits.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            if (result >= 15 && memcmp(buf, "/sb/fwprobe/req", 15) == 0){
                auto fn = g_sbFwprobeReqHandler.load(std::memory_order_acquire);
                if (fn) fn(buf, result, (const struct sockaddr *)&addr.address, (int)addr.length, udpsocket_);
                continue;
            }
            // Stage ping: "/sb/stage/ping" h:token -> "/sb/stage/pong" h:token i:players i:maxPlayers
            // [s:lanHost i:lanPort] i:maxChannels.
            // No login needed; the reply is about the size of the request.
            if (result >= 14 && result <= 64 && memcmp(buf, "/sb/stage/ping", 14) == 0){
                try {
                    osc::ReceivedPacket packet(buf, result);
                    osc::ReceivedMessage msg(packet);
                    auto it = msg.ArgumentsBegin();
                    const osc::int64 token = (it != msg.ArgumentsEnd() && it->IsInt64()) ? it->AsInt64() : 0;
                    int players = 0;
                    {
                        std::lock_guard<std::mutex> lk(g_sbGroupPolicyMutex);
                        for (auto& g : groups_){
                            if (g_sbGroupPolicyOn && g->name != g_sbGroupPolicyName) continue;
                            for (auto& u : g->users()) if (u && u->name != kSbHubUser) ++players;
                        }
                    }
                    std::string lanHost; int lanPort = 0;   // only for a ping from this hub's own site
                    {
                        std::lock_guard<std::mutex> lk(g_sbLanHintMutex);
                        const std::string from = addr.name();
                        if (!g_sbLanHintHost.empty() && !from.empty() && (from == g_sbLanHintGateway || from == g_sbLanHintPublic)) {
                            lanHost = g_sbLanHintHost; lanPort = g_sbLanHintPort;
                        }
                    }
                    char out[192];
                    osc::OutboundPacketStream pong(out, sizeof(out));
                    pong << osc::BeginMessage("/sb/stage/pong") << token << (int32_t)players
                         << (int32_t)g_sbStageMaxPlayers.load(std::memory_order_relaxed);
                    if (!lanHost.empty()) pong << lanHost.c_str() << (int32_t)lanPort;   // older players read only the first three
                    pong << (int32_t)g_sbStageMaxChannels.load(std::memory_order_relaxed);   // last: older players stop before it
                    pong << osc::EndMessage;
                    sendto(udpsocket_, pong.Data(), (int)pong.Size(), 0, (const struct sockaddr *)&addr.address, addr.length);
                } catch (const osc::Exception&) {
                }
                continue;
            }
            try {
                osc::ReceivedPacket packet(buf, result);
                osc::ReceivedMessage msg(packet);

                int32_t type;
                auto onset = aoonet_parse_pattern(buf, result, &type);
                if (!onset){
                    if (sb_log_ok("udp-bad")) LOG_WARNING("aoo_server: not an AOO NET message!");
                    return;
                }

                if (type != AOO_TYPE_SERVER){
                    if (sb_log_ok("udp-bad")) LOG_WARNING("aoo_server: not a client message!");
                    return;
                }

                handle_udp_message(msg, onset, addr);
            } catch (const osc::Exception& e){
                if (sb_log_ok("udp-bad")) LOG_ERROR("aoo_server: exception in receive_udp: " << e.what());
            }
        } else if (result < 0){
            int err = socket_errno();
        #ifdef _WIN32
            if (err == WSAEWOULDBLOCK)
        #else
            if (err == EWOULDBLOCK)
        #endif
            {
            #if 0
                LOG_VERBOSE("aoo_server: recv() would block");
            #endif
            }
            else
            {
                // TODO handle error
                LOG_ERROR("aoo_server: recv() failed (" << err << ")");
            }
            return;
        }
    }
}

void server::send_udp_message(const char *msg, int32_t size,
                              const ip_address &addr)
{
    auto result = ::sendto(udpsocket_, msg, size, 0,
                          (struct sockaddr *)&addr.address, addr.length);
    if (result < 0){
        int err = socket_errno();
    #ifdef _WIN32
        if (err != WSAEWOULDBLOCK)
    #else
        if (err != EWOULDBLOCK)
    #endif
        {
            // TODO handle error
            LOG_ERROR("aoo_server: send() failed (" << err << ")");
        } else {
            LOG_VERBOSE("aoo_server: send() would block");
        }
    }
}

void server::handle_udp_message(const osc::ReceivedMessage &msg, int onset,
                                const ip_address& addr)
{
    auto pattern = msg.AddressPattern() + onset;
    LOG_DEBUG("aoo_server: handle client UDP message " << pattern);

    try {
        if (!strcmp(pattern, AOONET_MSG_PING)){
            // reply with /ping message
            char buf[512];
            osc::OutboundPacketStream reply(buf, sizeof(buf));
            reply << osc::BeginMessage(AOONET_MSG_CLIENT_PING)
                  << osc::EndMessage;

            send_udp_message(reply.Data(), (int32_t) reply.Size(), addr);
        } else if (!strcmp(pattern, AOONET_MSG_REQUEST)){
            // reply with /reply message
            if (sb_log_ok("udp-request")) std::cerr << "[SRV] UDP REQUEST from " << addr.name() << ":" << addr.port() << "\n";
            char buf[512];
            osc::OutboundPacketStream reply(buf, sizeof(buf));
            reply << osc::BeginMessage(AOONET_MSG_CLIENT_REPLY)
                  << addr.name().c_str() << addr.port() << osc::EndMessage;

            send_udp_message(reply.Data(), (int32_t) reply.Size(), addr);
        } else {
            if (sb_log_ok("udp-bad")) LOG_ERROR("aoo_server: unknown message " << pattern);
        }
    } catch (const osc::Exception& e){
        LOG_ERROR("aoo_server: exception on handling " << pattern
                  << " message: " << e.what());
    }
}

void server::signal(){
#ifdef _WIN32
    SetEvent(waitevent_);
#else
    write(waitpipe_[1], "\0", 1);
#endif
}

/*////////////////////////// user ///////////////////////////*/

void user::on_close(server& s){
    // disconnect user from groups
    for (auto& grp : groups_){
        grp->remove_user(*this);
        s.on_user_left_group(*this, *grp);
    }

    s.on_user_left(*this);

    groups_.clear();
    // clear endpoint so the server knows it can remove the user
    endpoint = nullptr;
}

bool user::add_group(std::shared_ptr<group> grp){
    auto it = std::find(groups_.begin(), groups_.end(), grp);
    if (it == groups_.end()){
        groups_.push_back(grp);
        return true;
    } else {
        return false;
    }
}

bool user::remove_group(const group& grp){
    // find by address
    auto it = std::find_if(groups_.begin(), groups_.end(),
                           [&](auto& g){ return g.get() == &grp; });
    if (it != groups_.end()){
        groups_.erase(it);
        return true;
    } else {
        return false;
    }
}

/*////////////////////////// group /////////////////////////*/

bool group::add_user(std::shared_ptr<user> grp){
    auto it = std::find(users_.begin(), users_.end(), grp);
    if (it == users_.end()){
        users_.push_back(grp);
        return true;
    } else {
        LOG_ERROR("group::add_user: bug");
        return false;
    }
}

bool group::remove_user(const user& usr){
    // find by address
    auto it = std::find_if(users_.begin(), users_.end(),
                           [&](auto& u){ return u.get() == &usr; });
    if (it != users_.end()){
        users_.erase(it);
        return true;
    } else {
        LOG_ERROR("group::remove_user: bug");
        return false;
    }
}

/*///////////////////////// client_endpoint /////////////////////////////*/

client_endpoint::client_endpoint(server &s, int sock, const ip_address &addr)
    : server_(&s), socket(sock), addr_(addr)
{
    int val = 0;
    // NOTE: on POSIX systems, the socket returned by accept() does *not*
    // inherit file status flags and it might not inherit socket options, either.
#ifdef _WIN32
    event = WSACreateEvent();
    WSAEventSelect(socket, event, FD_READ | FD_WRITE | FD_CLOSE);
#else
    // set non-blocking
    // (this is not necessary on Windows, because WSAEventSelect will do it automatically)
    val = 1;
    if (ioctl(socket, FIONBIO, (char *)&val) < 0){
        int err = aoo::net::socket_errno();
        LOG_ERROR("client_endpoint: couldn't set socket to non-blocking (" << err << ")");
        close();
    }
#endif

    // set TCP_NODELAY
    val = 1;
    if (setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, (char *)&val, sizeof(val)) < 0){
        LOG_WARNING("client_endpoint: couldn't set TCP_NODELAY");
        // ignore
    }

    // keepalive and user timeout
    int keepidle = 10;
    int keepinterval = 10;
    int keepcnt = 2;

    val = 1;
    if (setsockopt (socket, SOL_SOCKET, SO_KEEPALIVE, (char*) &val, sizeof (val)) < 0){
        LOG_WARNING("client_endpoint: couldn't set SO_KEEPALIVE");
        // ignore
    }
#ifdef TCP_KEEPIDLE
    if (setsockopt (socket, IPPROTO_TCP, TCP_KEEPIDLE, (char*) &keepidle, sizeof (keepidle)) < 0){
        LOG_WARNING("client_endpoint: couldn't set SO_KEEPIDLE");
        // ignore
    }
#elif defined(TCP_KEEPALIVE)
    if (setsockopt (socket, IPPROTO_TCP, TCP_KEEPALIVE, (char*) &keepidle, sizeof (keepidle)) < 0){
        LOG_WARNING("client_endpoint: couldn't set SO_KEEPALIVE");
        // ignore
    }
#endif

#ifdef TCP_KEEPINTVL
    if (setsockopt (socket, IPPROTO_TCP, TCP_KEEPINTVL, (char*) &keepinterval, sizeof (keepinterval)) < 0){
        LOG_WARNING("client_endpoint: couldn't set SO_KEEPINTVL");
        // ignore
    }
#endif

#ifdef TCP_KEEPCNT
    if (setsockopt (socket, IPPROTO_TCP, TCP_KEEPCNT, (char*) &keepcnt, sizeof (keepcnt)) < 0){
        LOG_WARNING("client_endpoint: couldn't set SO_KEEPCNT");
        // ignore
    }
#endif

#ifdef TCP_USER_TIMEOUT
    int utimeout = (keepidle + keepinterval * keepcnt - 1) * 1000;
    // attempt to set TCP_USER_TIMEOUT option
    if (setsockopt (socket, IPPROTO_TCP, TCP_USER_TIMEOUT, (char*) &utimeout, sizeof (utimeout)) < 0){
        LOG_WARNING("client_endpoint: couldn't set TCP_USER_TIMEOUT");
        // ignore
    }
#endif

    sendbuffer_.setup(65536);
    recvbuffer_.setup(65536);

    // generate random token
    //std::random_device randdev;
    //std::default_random_engine reng(randdev());
    //std::uniform_int_distribution<int64_t> uniform_dist(1); // minimum of 1, max of maxint
    //token = uniform_dist(reng);
}

client_endpoint::~client_endpoint(){
#ifdef _WIN32
    WSACloseEvent(event);
#endif
    close();
}

std::string client_endpoint::sb_user_name() const {
    return user_ ? user_->name : std::string();
}

bool client_endpoint::sb_on_stage() const {
    return user_ && user_->num_groups() > 0;
}

void client_endpoint::close(bool notify){
    if (socket >= 0){
        LOG_VERBOSE("aoo_server: close client endpoint");
        if (sb_on_stage() || sb_log_ok("close")) std::cerr << "[SRV] close client endpoint (fd=" << socket
                  << " user='" << (user_ ? user_->name : std::string("<none>"))
                  << "' notify=" << (notify ? 1 : 0) << ")\n";
        socket_close(socket);
        socket = -1;
        sb_conn_event("disconnect", addr_, user_ ? user_->name : std::string(), "", notify ? sb_close_why : std::string("reason: the hub is stopping"));

        if (user_ && notify){
            user_->on_close(*server_);
        }
    }
}

void client_endpoint::send_message(const char *msg, int32_t size){
    if (sendbuffer_.write_packet((const uint8_t *)msg, size)){
        while (true){
            uint8_t buf[1024];
            int32_t total = 0;
            // first try to send pending data
            if (!pending_send_data_.empty()){
                 std::copy(pending_send_data_.begin(), pending_send_data_.end(), buf);
                 total = (int32_t) pending_send_data_.size();
                 pending_send_data_.clear();
            } else if (sendbuffer_.read_available()){
                 total = sendbuffer_.read_bytes(buf, sizeof(buf));
            } else {
                break;
            }

            int32_t nbytes = 0;
            while (nbytes < total){
                auto res = ::send(socket, (char *)buf + nbytes, total - nbytes, 0);
                if (res >= 0){
                    nbytes += res;
                #if 0
                    LOG_VERBOSE("aoo_server: sent " << res << " bytes");
                #endif
                } else {
                    auto err = socket_errno();
                #ifdef _WIN32
                    if (err != WSAEWOULDBLOCK)
                #else
                    if (err != EWOULDBLOCK)
                #endif
                    {
                        // TODO handle error
                        if (sb_log_ok("send")) LOG_ERROR("aoo_server: send() failed (" << err << ")");
                    } else {
                        // store in pending buffer
                        pending_send_data_.assign(buf + nbytes, buf + total);
                        LOG_VERBOSE("aoo_server: send() would block");
                    }
                    return;
                }
            }
        }
        LOG_DEBUG("aoo_server: sent " << msg << " to client");
    } else {
        if (sb_log_ok("send")) LOG_ERROR("aoo_server: couldn't send " << msg << " to client");
    }
}

bool client_endpoint::receive_data(){
    // read as much data as possible until recv() would block
    while (true){
        char buffer[AOO_MAXPACKETSIZE];
        auto result = recv(socket, buffer, sizeof(buffer), 0);
        if (result == 0){
            if (sb_on_stage() || sb_log_ok("closed")) LOG_WARNING("client_endpoint: connection was closed");
            sb_close_why = sb_close_reason(0);
            return false;
        }
        if (result < 0){
            int err = socket_errno();
        #ifdef _WIN32
            if (err == WSAEWOULDBLOCK)
        #else
            if (err == EWOULDBLOCK)
        #endif
            {
            #if 0
                LOG_VERBOSE("client_endpoint: recv() would block");
            #endif
                return true;
            }
            else
            {
                // TODO handle error
                if (sb_on_stage() || sb_log_ok("recv")) LOG_ERROR("client_endpoint: recv() failed (" << err << ")");
                sb_close_why = sb_close_reason(err);
                return false;
            }
        }

        recvbuffer_.write_bytes((uint8_t *)buffer, (int32_t)result);

        // handle packets
        uint8_t buf[AOO_MAXPACKETSIZE];
        while (true){
            if (sb_drop) return false;
            auto size = recvbuffer_.read_packet(buf, sizeof(buf));
            if (size > 0){
                try {
                    osc::ReceivedPacket packet((char *)buf, size);

                    std::function<void(const osc::ReceivedBundle&)> dispatchBundle
                            = [&](const osc::ReceivedBundle& bundle){
                        auto it = bundle.ElementsBegin();
                        while (it != bundle.ElementsEnd()){
                            if (it->IsMessage()){
                                osc::ReceivedMessage msg(*it);
                                handle_message(msg);
                            } else if (it->IsBundle()){
                                osc::ReceivedBundle bundle2(*it);
                                dispatchBundle(bundle2);
                            } else {
                                // ignore
                            }
                            ++it;
                        }
                    };

                    if (packet.IsMessage()){
                        osc::ReceivedMessage msg(packet);
                        handle_message(msg);
                    } else if (packet.IsBundle()){
                        osc::ReceivedBundle bundle(packet);
                        dispatchBundle(bundle);
                    } else {
                        // ignore
                    }
                } catch (const osc::Exception& e){
                    if (sb_log_ok("bad")) LOG_ERROR("aoo_server: exception in client_endpoint::receive_data: " << e.what());
                }
            } else {
                break;
            }
        }
    }
}

void client_endpoint::handle_message(const osc::ReceivedMessage &msg){
    // first check main pattern
    int32_t len = (int32_t) strlen(msg.AddressPattern());
    int32_t onset = AOO_MSG_DOMAIN_LEN + AOONET_MSG_SERVER_LEN;

    if ((len < onset) ||
        memcmp(msg.AddressPattern(), AOO_MSG_DOMAIN AOONET_MSG_SERVER, onset))
    {
        if (sb_log_ok("bad")) LOG_ERROR("aoo_server: received bad message " << msg.AddressPattern()
                  << " from client");
        sb_conn_event("bad-message", addr_, user_ ? user_->name : std::string(), "", std::string("pattern ") + msg.AddressPattern());   
        return;
    }

    // now compare subpattern
    auto pattern = msg.AddressPattern() + onset;
    LOG_DEBUG("aoo_server: got message " << pattern);

    try {
        if (!strcmp(pattern, AOONET_MSG_PING)){
            handle_ping(msg);
        } else if (!strcmp(pattern, AOONET_MSG_LOGIN)){
            handle_login(msg);
        } else if (!strcmp(pattern, AOONET_MSG_GROUP_JOIN)){
            handle_group_join(msg);
        } else if (!strcmp(pattern, AOONET_MSG_GROUP_LEAVE)){
            handle_group_leave(msg);
        } else if (!strcmp(pattern, AOONET_MSG_GROUP_PUBLIC)){
            handle_group_public(msg);
        } else {
            if (sb_log_ok("bad")) LOG_ERROR("aoo_server: unknown message " << msg.AddressPattern());
            sb_conn_event("bad-message", addr_, user_ ? user_->name : std::string(), "", std::string("unknown ") + msg.AddressPattern());   
        }
    } catch (const osc::Exception& e){
        if (sb_log_ok("bad")) LOG_ERROR("aoo_server: exception on handling " << msg.AddressPattern()
                  << " message: " << e.what());
        sb_conn_event("bad-message", addr_, user_ ? user_->name : std::string(), "", std::string("malformed ") + msg.AddressPattern() + ": " + e.what());   
    }
}

void client_endpoint::handle_ping(const osc::ReceivedMessage& msg){
    // send reply
    char buf[AOO_MAXPACKETSIZE];
    osc::OutboundPacketStream reply(buf, sizeof(buf));
    reply << osc::BeginMessage(AOONET_MSG_CLIENT_PING) << osc::EndMessage;

    send_message(reply.Data(), (int32_t)reply.Size());
}

void client_endpoint::handle_login(const osc::ReceivedMessage& msg)
{
    int32_t result = 0;
    std::string errmsg;

    auto it = msg.ArgumentsBegin();
    std::string username = (it++)->AsString();
    std::string password = (it++)->AsString();
    std::string public_ip = (it++)->AsString();
    int32_t public_port = (it++)->AsInt32();
    std::string local_ip = (it++)->AsString();
    int32_t local_port = (it++)->AsInt32();
    int64_t ctoken = msg.ArgumentCount() > 6 ? (it++)->AsInt64() : 0;
    // The hub's own member logging in again after a LAN change: its current local address, not the one it started with.
    if (!server_->sb_hub_local_ip().empty() && username == kSbHubUser && addr_.name().rfind("127.", 0) == 0)
        local_ip = server_->sb_hub_local_ip();
    
    if (ctoken) {
        token = ctoken;
    }
    
    server::error err;
    if (!user_ && sb_hub_name_refused(username, password)){
        errmsg = "The name \"" + username + "\" is kept for the hub. Please choose another name.";
        sb_conn_event("login-refused", addr_, username, "", "this name is kept for the hub");
    } else if (!user_){
        user_ = server_->get_user(username, password, addr_, err);
        if (user_){
            // success
            public_address = ip_address(public_ip, public_port);
            local_address = ip_address(local_ip, local_port);
            user_->endpoint = this;

            if (sb_log_ok("login")) std::cerr << "[SRV] LOGIN user='" << username
                      << "' claims public=" << public_ip << ":" << public_port
                      << " local=" << local_ip << ":" << local_port << "\n";

            LOG_VERBOSE("aoo_server: login: "
                        << "username: " << username << ", password: " << password
                        << ", public IP: " << public_ip << ", public port: " << public_port
                        << ", local IP: " << local_ip << ", local port: " << local_port << ", token: " << token);

            result = 1;

            sb_conn_event("login", addr_, username, "", "claims public " + public_ip + ":" + std::to_string(public_port));   
            server_->on_user_joined(*user_);
        } else {
            errmsg = server::error_to_string(err);
            sb_conn_event("login-refused", addr_, username, "", errmsg);   
        }
    } else {
        errmsg = "already logged in"; // shouldn't happen
        sb_conn_event("login-refused", addr_, username, "", errmsg);
    }

    // send reply
    char buf[AOO_MAXPACKETSIZE];
    osc::OutboundPacketStream reply(buf, sizeof(buf));
    reply << osc::BeginMessage(AOONET_MSG_CLIENT_LOGIN)
          << result << errmsg.c_str() << osc::EndMessage;

    send_message(reply.Data(), (int32_t)reply.Size());
}

void client_endpoint::handle_group_join(const osc::ReceivedMessage& msg)
{
    int result = 0;
    std::string errmsg;

    auto it = msg.ArgumentsBegin();
    std::string name = (it++)->AsString();
    std::string password = (it++)->AsString();

    bool is_public = false;
    if (msg.ArgumentCount() > 2) {
        is_public = (it++)->AsBool();
    }

    server::error err = server::error::none;
    if (user_){
        // The stage password: an address that sent too many wrong ones gets the same answer whatever it sends.
        // Someone who is or was on the stage from there has shown the password already.
        sb_password_limit_fn limit = nullptr;
        {
            std::lock_guard<std::mutex> lk(g_sbGroupPolicyMutex);
            if (g_sbGroupPolicyOn && !g_sbGroupPolicyOpen && name == g_sbGroupPolicyName)
                limit = g_sbPasswordLimit.load(std::memory_order_acquire);
        }
        const std::string from = addr_.name();
        const bool notChecked = limit && !sb_on_stage() && !server_->sb_was_on_stage(from, token) && limit(from.c_str(), "", -1);
        std::shared_ptr<group> grp;
        if (notChecked){
            err = server::error::wrong_password;
        } else {
            grp = server_->get_group(name, password, is_public, err);
            // No password at all is a player who has not been asked yet, not a guess.
            static const std::string none = encrypt("");
            if (limit && err == server::error::wrong_password && !password.empty() && password != none)
                limit(from.c_str(), password.c_str(), 0);
            else if (limit && grp) limit(from.c_str(), "", 1);
        }
        std::string refusal;
        if (grp){
            bool member = false;
            int others = 0;
            for (auto& u : grp->users()){
                if (!u) continue;
                if (u.get() == user_.get()) member = true;
                else if (u->name != kSbHubUser) ++others;
            }
            auto gate = g_sbJoinGate.load(std::memory_order_acquire);
            if (!member && gate){
                char why[256] = {0};
                const int verdict = gate(std::string(addr_.name()).c_str(), user_->name.c_str(), others, why, (int)sizeof(why));
                if (verdict == 2){
                    sb_close_why = "reason: the hub does not know its public address yet, the player tries again";
                    sb_drop = true;
                    return;
                }
                if (!verdict){
                    refusal = why[0] ? why : "the host does not admit you right now";
                }
            }
        }
        if (grp && !refusal.empty()){
            errmsg = refusal;
            sb_conn_event("join-refused", addr_, user_->name, name, refusal);
        } else if (grp){
            if (user_->add_group(grp)){
                grp->add_user(user_);
                if (limit) server_->sb_remember_player(from, token);
                server_->on_user_joined_group(*user_, *grp);
                result = 1;
                sb_conn_event("join", addr_, user_->name, name, "");   
            } else {
                // The client can send JOIN twice at launch (two auto-connect paths); a member asking to join
                // again is already where it wants to be -> success, not an error.
                result = 1;
            }
        } else {
            errmsg = server::error_to_string(err);
            // Tell the PLAYER which group the hub serves
            if (err == server::error::permission_denied){
                std::lock_guard<std::mutex> lk(g_sbGroupPolicyMutex);
                if (g_sbGroupPolicyOn) errmsg = "this hub is running another session right now";   // never announce which group
            }
            // Say WHY on the connection log (wrong group name vs wrong password)
            sb_conn_event("join-refused", addr_, user_->name, name,
                          notChecked ? "password not checked: too many wrong ones from this address" :
                          err == server::error::wrong_password ? "wrong password" :
                          err == server::error::permission_denied ? "refused (this hub serves another group)" : errmsg);
        }
    } else {
        errmsg = "not logged in";
        sb_conn_event("join-refused", addr_, "", name, errmsg);
    }

    // send reply
    char buf[AOO_MAXPACKETSIZE];
    osc::OutboundPacketStream reply(buf, sizeof(buf));
    reply << osc::BeginMessage(AOONET_MSG_CLIENT_GROUP_JOIN)
          << name.c_str() << result << errmsg.c_str() << osc::EndMessage;

    send_message(reply.Data(), (int32_t)reply.Size());
}

void client_endpoint::handle_group_leave(const osc::ReceivedMessage& msg){
    int result = 0;
    std::string errmsg;

    auto it = msg.ArgumentsBegin();
    std::string name = (it++)->AsString();

    if (user_){
        auto grp = server_->find_group(name);
        if (grp){
            if (user_->remove_group(*grp)){
                grp->remove_user(*user_);
                server_->on_user_left_group(*user_, *grp);
                result = 1;
                sb_conn_event("leave", addr_, user_->name, name, "");   
            } else {
                errmsg = "not a group member";
            }
        } else {
            errmsg = "couldn't find group";
        }
    } else {
        errmsg = "not logged in";
    }

    // send reply
    char buf[AOO_MAXPACKETSIZE];
    osc::OutboundPacketStream reply(buf, sizeof(buf));
    reply << osc::BeginMessage(AOONET_MSG_CLIENT_GROUP_LEAVE)
          << name.c_str() << result << errmsg.c_str() << osc::EndMessage;

    send_message(reply.Data(), (int32_t)reply.Size());
}

void client_endpoint::handle_group_public(const osc::ReceivedMessage& msg)
{
    int result = 0;
    std::string errmsg;

    auto it = msg.ArgumentsBegin();
    bool shouldWatch = (it++)->AsBool();

    server::error err;
    if (user_){
        // register interest in seeing public groups
        user_->watch_public_groups = shouldWatch;

        if (shouldWatch) {
            // send current batch
            server_->on_user_wants_public_groups(*user_);
        }
    } else {
        errmsg = "not logged in";
    }

    // send reply
    char buf[AOO_MAXPACKETSIZE];
    osc::OutboundPacketStream reply(buf, sizeof(buf));
    reply << osc::BeginMessage(AOONET_MSG_CLIENT_GROUP_PUBLIC)
          << shouldWatch << result << errmsg.c_str() << osc::EndMessage;

    send_message(reply.Data(), (int32_t)reply.Size());
}

/*///////////////////// events ////////////////////////*/

server::event::event(int32_t type, int32_t result,
                     const char * errmsg)
{
    server_event_.type = type;
    server_event_.result = result;
    server_event_.errormsg = copy_string(errmsg);
}

server::event::~event()
{
    delete server_event_.errormsg;
}

server::user_event::user_event(int32_t type, const char *name)
{
    user_event_.type = type;
    user_event_.name = copy_string(name);
}

server::user_event::~user_event()
{
    delete user_event_.name;
}

server::group_event::group_event(int32_t type,
                         const char *group, const char *user)
{
    group_event_.type = type;
    group_event_.group = copy_string(group);
    group_event_.user = copy_string(user);
}

server::group_event::~group_event()
{
    delete group_event_.group;
    delete group_event_.user;
}

} // net
} // aoo

// Read by SonobusHubServer's port check.
extern "C" uint32_t aoo_sb_fwprobe_server_hits(){
    return aoo::net::g_sbFwprobeServerHits.load(std::memory_order_relaxed);
}
extern "C" void aoo_sb_set_group_policy(const char* name, const char* pwd){   // Name == nullptr -> off
    std::lock_guard<std::mutex> lk(aoo::net::g_sbGroupPolicyMutex);
    aoo::net::g_sbGroupPolicyOn = name != nullptr;
    aoo::net::g_sbHubStage.store(name != nullptr, std::memory_order_relaxed);
    aoo::net::g_sbGroupPolicyName = name ? name : "";
    aoo::net::g_sbGroupPolicyPwd = aoo::net::encrypt(pwd ? pwd : "");   // compare like the wire: MD5 hex of the password
    aoo::net::g_sbGroupPolicyOpen = (pwd == nullptr || *pwd == 0);
}
extern "C" void aoo_sb_set_hub_member(const char* name, const char* pwd){   // the hub's own login, set before the server runs
    std::lock_guard<std::mutex> lk(aoo::net::g_sbGroupPolicyMutex);
    aoo::net::g_sbHubMemberName = name ? name : "";
    aoo::net::g_sbHubMemberPwd = pwd && *pwd ? aoo::net::encrypt(pwd) : std::string();
}
extern "C" void aoo_sb_set_conn_event_handler(aoo::net::sb_conn_event_fn fn){   // Connection log hook
    aoo::net::g_sbConnEventHandler.store(fn, std::memory_order_release);
}
extern "C" void aoo_sb_set_fwprobe_req_handler(aoo::net::sb_fwprobe_req_fn fn){
    aoo::net::g_sbFwprobeReqHandler.store(fn, std::memory_order_release);
}
extern "C" void aoo_sb_set_join_gate(aoo::net::sb_join_gate_fn fn){
    aoo::net::g_sbJoinGate.store(fn, std::memory_order_release);
}
extern "C" void aoo_sb_set_password_limit(aoo::net::sb_password_limit_fn fn){
    aoo::net::g_sbPasswordLimit.store(fn, std::memory_order_release);
}
extern "C" void aoo_sb_set_same_player(aoo::net::sb_same_player_fn fn){
    aoo::net::g_sbSamePlayer.store(fn, std::memory_order_release);
}
extern "C" void aoo_sb_set_lan_hint(const char* gatewayIp, const char* publicIp, const char* lanHost, int lanPort){
    std::lock_guard<std::mutex> lk(aoo::net::g_sbLanHintMutex);
    aoo::net::g_sbLanHintGateway = gatewayIp ? gatewayIp : "";
    aoo::net::g_sbLanHintPublic = publicIp ? publicIp : "";
    aoo::net::g_sbLanHintHost = lanHost ? lanHost : "";
    aoo::net::g_sbLanHintPort = lanPort;
}
// The hub's LAN subnet (empty = none) and local address changed while running. Applied on the server's own thread.
extern "C" void aoo_sb_set_hub_lan(const char* cidr, const char* hubLocalIp){
    {
        std::lock_guard<std::mutex> lk(aoo::net::g_sbHubLanMutex);
        aoo::net::g_sbHubLanCidr = cidr ? cidr : "";
        aoo::net::g_sbHubLanLocalIp = hubLocalIp ? hubLocalIp : "";
        aoo::net::g_sbHubLanPending = true;
    }
    if (auto s = aoo::net::g_sbServer.load(std::memory_order_acquire)) s->sb_wake();
}
// The hub's public address, found after its member logged in. Applied on the server's own thread.
extern "C" void aoo_sb_set_hub_public(const char* ip, int port){
    {
        std::lock_guard<std::mutex> lk(aoo::net::g_sbHubLanMutex);
        aoo::net::g_sbHubPublicIp = ip ? ip : "";
        aoo::net::g_sbHubPublicPort = port;
    }
    if (auto s = aoo::net::g_sbServer.load(std::memory_order_acquire)) s->sb_wake();
}
extern "C" void aoo_sb_set_share_peer_addresses(int on){   // for a stage whose players connect directly
    aoo::net::g_sbSharePeerAddresses.store(on != 0, std::memory_order_relaxed);
}
extern "C" void aoo_sb_set_stage_max_players(int n){
    aoo::net::g_sbStageMaxPlayers.store(n, std::memory_order_relaxed);
}
extern "C" void aoo_sb_set_stage_max_channels(int n){
    aoo::net::g_sbStageMaxChannels.store(n, std::memory_order_relaxed);
}
// Closes that player's connection on the server's own thread; the hub keeps them out through the join gate.
extern "C" void aoo_sb_kick_user(const char* name){
    if (!name || !*name) return;
    {
        std::lock_guard<std::mutex> lk(aoo::net::g_sbKickMutex);
        aoo::net::g_sbKickNames.push_back(name);
    }
    if (auto s = aoo::net::g_sbServer.load(std::memory_order_acquire)) s->sb_wake();
}

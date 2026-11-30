// nn::ldn (local wireless play) over IP. The game that creates a network (the hub's host, an "access point") listens
// on a TCP port (ini [Multiplayer] Port); the others ("stations") find it with Scan - a LAN broadcast plus the
// addresses in ini [Multiplayer] Join - and Connect to it. Each station keeps that one connection: the host hands
// out node numbers and addresses (169.254.x.n, the host n = 1), sends the network's NetworkInfo whenever it changes
// (players joining or leaving, the hub's advertise data), and relays the game's packets between the players
// (net.h, vsock.c). Only the host needs a reachable port.
//
// Internet hubs (ini [Multiplayer] Server, server/ in the repository): with a hub server, a created hub is also listed
// there, for players with the same matchmaking key (ini Key, empty: public) and port version, and Scan adds the
// server's hubs to the LAN's. Joining one goes through the server, which splices the player's connection to one the
// host opens for it: the same link as a direct connection, so nobody forwards a port. Game packets go by UDP through
// the server too ("MHGR" relay prefix), else through the link.
//
// Link frames: u32 size (of what follows), u8 type, payload. Structures are the SDK's (sizes and offsets below).
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "../../updater/updater.h"  // (sha256)
#include "../config.h"
#include "../hle.h"
#include "../kernel.h"
#include "../overlay.h"
#include "../settings_locale.h"
#include "net.h"

#ifdef _WIN32
typedef SOCKET hsock;
#define BADSOCK INVALID_SOCKET
#define hclose closesocket
static void hnet_init(void) {
    static int done;
    if (!done) { WSADATA w; WSAStartup(MAKEWORD(2, 2), &w); done = 1; }
}
static void hset_nonblock(hsock s, bool on) { u_long v = on; ioctlsocket(s, FIONBIO, &v); }
static void hset_timeout(hsock s, int ms) {
    DWORD v = (DWORD)ms;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&v, sizeof v);
}
#else
typedef int hsock;
#define BADSOCK (-1)
#define hclose close
static void hnet_init(void) {}
static void hset_nonblock(hsock s, bool on) {
    int f = fcntl(s, F_GETFL);
    fcntl(s, F_SETFL, on ? f | O_NONBLOCK : f & ~O_NONBLOCK);
}
static void hset_timeout(hsock s, int ms) {
    struct timeval tv = {ms / 1000, (ms % 1000) * 1000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
}
#endif

// ---- SDK structures (bytes)
#define NETINFO_SIZE 0x480
enum {
    NI_LOCAL_COMM_ID = 0x00, NI_SCENE_ID = 0x0A, NI_SESSION_ID = 0x10, NI_BSSID = 0x20, NI_SSID = 0x26,
    NI_CHANNEL = 0x48, NI_LINK_LEVEL = 0x4A, NI_NETWORK_TYPE = 0x4B, NI_SEC_PARAM = 0x50, NI_SEC_MODE = 0x60,
    NI_ACCEPT_POLICY = 0x62, NI_NODE_MAX = 0x66, NI_NODE_COUNT = 0x67, NI_NODES = 0x68, NI_ADV_SIZE = 0x26A,
    NI_ADV = 0x26C, NI_AUTH_ID = 0x478,
};
#define NODE_SIZE 0x40
enum { NODE_IP = 0x00, NODE_MAC = 0x04, NODE_ID = 0x0A, NODE_CONNECTED = 0x0B, NODE_NAME = 0x0C, NODE_LCV = 0x2E };
#define MAX_NODES 8
#define ADV_MAX 0x180
// NetworkConfig (0x20): IntentId 0x10, u16 channel, u8 node count max, u8 -, u16 local communication version
// SecurityConfig (0x44): u16 mode, u16 passphrase size, passphrase[0x40]; UserConfig (0x30): user name[0x21]
// SecurityParameter (0x20): data[0x10], session id[0x10]
// ScanFilter (0x60): NetworkId 0x20, u32 network type, bssid[6], ssid 0x22, -[0x10], u32 flags
enum { SF_LOCAL_COMM_ID = 1, SF_SESSION_ID = 2, SF_NETWORK_TYPE = 4, SF_BSSID = 8, SF_SSID = 0x10, SF_SCENE_ID = 0x20 };

enum { ST_NONE, ST_INITIALIZED, ST_ACCESS_POINT, ST_AP_CREATED, ST_STATION, ST_STATION_CONNECTED, ST_ERROR };
enum { DR_NONE, DR_BY_USER, DR_BY_SYSTEM, DR_DESTROYED_BY_USER, DR_DESTROYED_BY_SYSTEM, DR_REJECTED, DR_SIGNAL_LOST };
#define LDN_RESULT(d) MAKE_RESULT(203, d)
#define R_INVALID_STATE LDN_RESULT(32)
#define R_CONNECT_FAILURE LDN_RESULT(64)
#define R_CONNECT_NOT_FOUND LDN_RESULT(65)
#define R_CONNECT_TIMEOUT LDN_RESULT(66)
#define R_CONNECT_REJECTED LDN_RESULT(67)
#define R_VERSION_TOO_LOW LDN_RESULT(113)
#define R_VERSION_TOO_HIGH LDN_RESULT(114)
#define R_TOO_MANY_PLAYERS LDN_RESULT(144)

// ---- link protocol
// Version 4 plays with 3: the link frames are the same (4 adds only what the hub server does: session codes, join by
// code, friends), so a host takes a hello of either, a LAN probe of either is answered in its own version, and a
// station says to each host the version that host speaks (from the hub server's list; 3 for a host found on the LAN
// or by address, which every host of 3 or 4 takes). The hub server lists 3 and 4 together.
#define PROTO_MAGIC "MHGL"
#define PROTO_VERSION 4
#define PROTO_MIN 3
static bool link_version_ok(uint16_t v) { return v >= PROTO_MIN && v <= PROTO_VERSION; }
enum { F_HELLO = 1, F_INFO, F_WELCOME, F_REFUSE, F_PACKET, F_DESTROY, F_AUX };  // F_AUX: the port's own messages (emsync.c, hle/hpscale.c)
typedef struct {
    char magic[4];
    uint16_t version;
    uint8_t scan_only, pad;
    uint16_t lcv;
    uint8_t mac[6];
    char name[0x21];
    uint8_t pad2[3];
} Hello;
#define MAX_FRAME (0x10000 + 64)

// The game's packets go by UDP when it gets through (Pia, the game's network library, expects datagrams: over TCP
// one lost packet would hold up everything behind it): datagrams "MHGD" + token + kind [+ VPacket + data] between
// a station and the host's port. A station says hello every 2 s (keeping NAT mappings open), the host answers;
// without UDP (blocked, not forwarded) or after 15 s without any, the packets go through the TCP link instead.
#define UDP_MAGIC "MHGD"
enum { U_DATA = 0, U_HELLO, U_HELLO_ACK };
typedef struct { char magic[4]; uint32_t token; uint8_t kind, pad[3]; } UHdr;
#define UDP_MAX_PAYLOAD 8192
#define UDP_SILENCE_NS 15000000000ull

// The hub server (server/server.go has the protocol): control frames like the link's; requests start with a header
// "MHGS", u16 LOBBY_PROTO, u16 PROTO_VERSION, room[16] (the matchmaking key's hash).
#define LOBBY_PROTO 1
#define LOBBY_PORT 39510
#define LOBBY_HEADER 24
enum { S_LIST = 1, S_HOST, S_ATTACH, S_JOIN, S_UPDATE, S_PING, S_FIND, S_PRESENCE, S_HUBS = 16, S_HOSTED, S_INCOMING,
       S_SPLICED, S_ERROR, S_HUBS4, S_FRIENDS };
enum { SE_NOT_FOUND = 1, SE_NO_ANSWER, SE_BUSY, SE_VERSION, SE_BAD_REQUEST, SE_CODE_TAKEN };
// Session codes (link version 4): 8 characters of Crockford's base 32 that a host picks for its network and sends
// with its HOST; the hub server finds the hub by it (FIND) and lets a player join with it from any room. Friend codes:
// the first 10 bytes of SHA-256("MHGURecomp friend:" + this install's secret), shown as 16 of the same characters.
#define CODE_LEN 8
#define CODE_ALPHABET "0123456789ABCDEFGHJKMNPQRSTVWXYZ"
#define FRIEND_LEN 10
#define FRIEND_SECRET 32
#define LOBBY_PING_NS 15000000000ull
#define RELAY_MAGIC "MHGR"
#define RELAY_PREFIX 16  // magic, u32 pair, u64 secret

typedef struct {
    hsock s;
    pthread_t th;
    bool alive, has_thread;
    uint32_t ip;
    uint32_t token;               // UDP: identifies the station's datagrams
    struct sockaddr_in uaddr;     // host side: where the station's datagrams come from
    volatile bool udp_up;
    volatile uint64_t udp_rx_ns;  // last datagram from the other end
    uint32_t relay_pair;          // through the hub server (0: direct): its pair id and our secret for UDP
    uint64_t relay_secret;
    pthread_mutex_t wmu;  // Initialized once. Hold it while writing or closing the socket.
} Link;

static struct {
    pthread_mutex_t mu;
    int state, reason;
    uint8_t info[NETINFO_SIZE];
    uint32_t own_ip, subnet;
    uint8_t mac[6];
    uint8_t adv[ADV_MAX];
    uint32_t adv_size;
    int accept_policy;
    uint16_t lcv;
    KEvent *ev;
    uint32_t ev_r;
    // host
    hsock listen_s, disc_s;
    pthread_t host_th;
    bool hosting;
    int port;  // [Multiplayer] Port as it was when this hub started (a Save changes the next hub's, not this one's)
    Link nodes[MAX_NODES];  // [0] unused (the host itself)
    // station
    Link up;
    hsock us;  // UDP socket connected to the host
    pthread_t uth;
    volatile bool uth_run;
    // host: the hub's listing on the hub server
    pthread_t lobby_th;
    volatile bool lobby_run, lobby_dirty;  // dirty: the NetworkInfo changed, send it
    struct sockaddr_in lobby_addr;
    char code[CODE_LEN + 1];         // host: the network's session code (made with it; "" without a network)
    volatile bool code_listed;       // the hub server took it (an older server lists the hub without one)
    char joined_code[CODE_LEN + 1];  // station: the session code of the hub joined through the hub server ("": none known)
} L = {.mu = PTHREAD_MUTEX_INITIALIZER, .listen_s = BADSOCK, .disc_s = BADSOCK, .us = BADSOCK,
       .nodes = {[0 ... MAX_NODES - 1] = {.wmu = PTHREAD_MUTEX_INITIALIZER}}, .up = {.wmu = PTHREAD_MUTEX_INITIALIZER}};

static void link_reset(Link *l) {
    // Recreating a network must keep the mutex and its Windows event alive.
    pthread_mutex_lock(&l->wmu);
    memset(l, 0, offsetof(Link, wmu));
    pthread_mutex_unlock(&l->wmu);
}

// Scan results: where each found network's host is (hub: on the hub server at addr, 0: the host's own address).
// ver: the link version to say to its host; code: its session code (hub server, version 4), "" when not known.
#define MAX_FOUND 32
static struct { uint8_t bssid[6], session[16]; struct sockaddr_in addr; uint64_t hub; uint16_t ver;
                char code[CODE_LEN + 1]; } found[MAX_FOUND];
static int nfound;

static void signal_change(void) {
    if (!L.ev) return;
    pthread_mutex_lock(&g_klock);
    kernel_signal(L.ev);
    pthread_mutex_unlock(&g_klock);
}

static void rand_bytes(void *p, size_t n) {
    for (size_t i = 0; i < n; i++) ((uint8_t *)p)[i] = (uint8_t)arc4random();
}
static const char *ipstr(uint32_t ip) {
    static __thread char b[2][20];
    static __thread int k;
    char *s = b[k++ & 1];
    snprintf(s, 20, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
    return s;
}
static uint8_t *node_at(uint8_t *info, int i) { return info + NI_NODES + i * NODE_SIZE; }
static uint16_t rd16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void wr16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static void wr32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

// A NetworkInfo from the network (LAN, hub server, host), before the game sees it: the game trusts it as it came from
// the system. Counts and sizes in range, strings terminated, node ids = their index (free entries all zero, as ours).
static bool info_sane(uint8_t *info) {
    uint8_t max = info[NI_NODE_MAX], n = info[NI_NODE_COUNT];
    if (info[NI_SSID] > 32 || max < 1 || max > MAX_NODES || n < 1 || n > max || rd16(info + NI_ADV_SIZE) > ADV_MAX)
        return false;
    info[NI_SSID + 0x21] = 0;
    for (int i = 0; i < MAX_NODES; i++) {
        uint8_t *nd = node_at(info, i);
        if (!nd[NODE_CONNECTED]) { memset(nd, 0, NODE_SIZE); continue; }
        nd[NODE_CONNECTED] = 1;
        nd[NODE_ID] = (uint8_t)i;
        nd[NODE_NAME + 0x20] = 0;
    }
    return true;
}

#define ONCE(...) do { static int once_; if (!once_++) LOG(__VA_ARGS__); } while (0)

// A thread that ends by itself, nobody waiting for it. Detached threads leak a handle each in winpthreads (14.0), and
// under Hunter Search some start every beacon (the hub's listing, the search's list request): so they are created
// joinable, and each start first joins those that said they are done (a join of a thread that has ended returns at
// once). False: not started.
#define SPAWN_MAX 64
typedef struct { void *(*fn)(void *); void *arg; int slot; } SpawnArg;
static pthread_mutex_t spawn_mu = PTHREAD_MUTEX_INITIALIZER;
static struct { pthread_t th; bool used, done; } spawned[SPAWN_MAX];
static void *spawn_main(void *p) {
    SpawnArg a = *(SpawnArg *)p;
    free(p);
    void *r = a.fn(a.arg);
    if (a.slot >= 0) __atomic_store_n(&spawned[a.slot].done, true, __ATOMIC_RELEASE);
    return r;
}
static bool spawn(void *(*fn)(void *), void *arg) {
    SpawnArg *a = malloc(sizeof *a);
    if (!a) return false;
    a->fn = fn, a->arg = arg, a->slot = -1;
    pthread_mutex_lock(&spawn_mu);
    for (int i = 0; i < SPAWN_MAX; i++) {
        if (spawned[i].used && __atomic_load_n(&spawned[i].done, __ATOMIC_ACQUIRE)) {
            pthread_join(spawned[i].th, NULL);
            spawned[i].used = false;
        }
        if (!spawned[i].used && a->slot < 0) a->slot = i;
    }
    pthread_t th;
    bool ok;
    if (a->slot >= 0) {  // (all 64 still running: detached after all)
        spawned[a->slot].used = true, spawned[a->slot].done = false;
        ok = !pthread_create(&spawned[a->slot].th, NULL, spawn_main, a);
        if (!ok) spawned[a->slot].used = false;
    } else if ((ok = !pthread_create(&th, NULL, spawn_main, a))) {
        pthread_detach(th);
    }
    pthread_mutex_unlock(&spawn_mu);
    if (!ok) free(a);
    return ok;
}

// ---- frames
// Why this thread's last send_all / recv_all / frame_recv failed, for the log: "no answer" alone can't tell a server
// that hung up at once (its per-address connection cap, or something between that resets the connection) from a reply
// that never came (packets lost).
static __thread char io_fail[64];
static __thread bool io_hung_up;  // ...and it was the other end closing the connection
static void io_failed(bool sending, int k) {
    io_hung_up = k == 0;
    if (k == 0) {
        snprintf(io_fail, sizeof io_fail, "the other end hung up");
        return;
    }
#ifdef _WIN32
    int e = WSAGetLastError();
    bool timeout = e == WSAETIMEDOUT, reset = e == WSAECONNRESET || e == WSAECONNABORTED;
#else
    int e = errno;
    bool timeout = e == EAGAIN || e == EWOULDBLOCK, reset = e == ECONNRESET || e == EPIPE;
#endif
    snprintf(io_fail, sizeof io_fail, "%s%s (error %d)", sending ? "sending: " : "",
             timeout ? "nothing came in time" : reset ? "connection reset" : "socket error", e);
}
// What a request's failed answer was (n, type: frame_recv's), with the time it took
static const char *reply_why(int n, uint8_t type, uint64_t asked_ns) {
    static __thread char why[112];
    int ms = (int)((plat_now_ns() - asked_ns) / 1000000);
    if (n < 0) snprintf(why, sizeof why, "%s, after %d ms", io_fail[0] ? io_fail : "failed", ms);
    else snprintf(why, sizeof why, "an unexpected reply (type %u, %d bytes), after %d ms", type, n, ms);
    return why;
}
static bool send_all(hsock s, const void *b, size_t n) {
    for (const char *p = b; n;) {
        int k = send(s, p, (int)n, 0);
        if (k <= 0) return io_failed(true, k), false;
        p += k, n -= (size_t)k;
    }
    return true;
}
static bool recv_all(hsock s, void *b, size_t n) {
    for (char *p = b; n;) {
        int k = recv(s, p, (int)n, 0);
        if (k <= 0) return io_failed(false, k), false;
        p += k, n -= (size_t)k;
    }
    return true;
}
static bool frame_send(hsock s, uint8_t type, const void *a, uint32_t alen, const void *b, uint32_t blen) {
    uint8_t h[5];
    uint32_t size = 1 + alen + blen;
    memcpy(h, &size, 4);
    h[4] = type;
    return send_all(s, h, 5) && (!alen || send_all(s, a, alen)) && (!blen || send_all(s, b, blen));
}
static bool link_send(Link *l, uint8_t type, const void *a, uint32_t alen, const void *b, uint32_t blen) {
    pthread_mutex_lock(&l->wmu);
    bool ok = l->alive && frame_send(l->s, type, a, alen, b, blen);
    pthread_mutex_unlock(&l->wmu);
    return ok;
}
// -1: closed / error; else the payload size (buf holds MAX_FRAME bytes)
static int frame_recv(hsock s, uint8_t *type, uint8_t *buf) {
    uint32_t size;
    if (!recv_all(s, &size, 4)) return -1;
    if (size < 1 || size > MAX_FRAME + 1) {
        io_hung_up = false;
        snprintf(io_fail, sizeof io_fail, "a bad frame (size %u)", size);
        return -1;
    }
    if (!recv_all(s, type, 1)) return -1;
    return recv_all(s, buf, size - 1) ? (int)size - 1 : -1;
}
static void link_close(Link *l) {  // (caller: not holding L.mu if l has a thread to join)
    pthread_mutex_lock(&l->wmu);
    if (l->alive) {
        l->alive = false;
        shutdown(l->s, 2);
        hclose(l->s);
    }
    pthread_mutex_unlock(&l->wmu);
}

static hsock connect_to(const struct sockaddr_in *a, int timeout_ms) {
    hsock s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == BADSOCK) return BADSOCK;
    hset_nonblock(s, true);
    connect(s, (const struct sockaddr *)a, sizeof *a);
    fd_set w, e;
    FD_ZERO(&w);
    FD_ZERO(&e);
    FD_SET(s, &w);
    FD_SET(s, &e);
    struct timeval tv = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
    int err = 1;
    socklen_t el = sizeof err;
    if (select((int)s + 1, NULL, &w, &e, &tv) <= 0 || !FD_ISSET(s, &w) ||
        getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&err, &el) || err) {
        hclose(s);
        return BADSOCK;
    }
    hset_nonblock(s, false);
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
    return s;
}

// Through the hub server, a datagram starts with "MHGR", the pair and our secret; the server passes on the rest.
static uint32_t relay_prefix(uint8_t *buf, const Link *l) {
    if (!l->relay_pair) return 0;
    memcpy(buf, RELAY_MAGIC, 4);
    wr32(buf + 4, l->relay_pair);
    memcpy(buf + 8, &l->relay_secret, 8);
    return RELAY_PREFIX;
}
// The host tells the server where its end of a relayed link is (until the station's datagrams come through).
static void relay_register(hsock s, const Link *l) {
    uint8_t buf[RELAY_PREFIX];
    sendto(s, (const char *)buf, (int)relay_prefix(buf, l), 0, (const struct sockaddr *)&l->uaddr, sizeof l->uaddr);
}

// "host[:port]" (port: def without one) -> its IPv4 address
static bool resolve_host(const char *text, int def, struct sockaddr_in *out) {
    char host[256];
    int port = def;
    snprintf(host, sizeof host, "%s", text);
    char *colon = strrchr(host, ':');
    if (colon) { *colon = 0; port = atoi(colon + 1); }
    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (port < 1 || port > 65535 || getaddrinfo(host, NULL, &hints, &res) || !res) return false;
    *out = *(struct sockaddr_in *)res->ai_addr;
    out->sin_port = htons((uint16_t)port);
    freeaddrinfo(res);
    return true;
}

// One datagram on link l: header [+ packet]. to = NULL: s is connected (a station's socket).
static bool udp_send(hsock s, const struct sockaddr_in *to, const Link *l, uint8_t kind, const VPacket *p,
                     const void *data, uint32_t len) {
    uint8_t buf[RELAY_PREFIX + sizeof(UHdr) + sizeof(VPacket) + UDP_MAX_PAYLOAD];
    if (len > UDP_MAX_PAYLOAD) return false;
    UHdr h = {{0}, l->token, kind, {0}};
    memcpy(h.magic, UDP_MAGIC, 4);
    uint32_t n = relay_prefix(buf, l);
    memcpy(buf + n, &h, sizeof h);
    n += sizeof h;
    if (p) {
        memcpy(buf + n, p, sizeof *p);
        n += sizeof *p;
        if (len) memcpy(buf + n, data, len);
        n += len;
    }
    int k = to ? sendto(s, (const char *)buf, (int)n, 0, (const struct sockaddr *)to, sizeof *to)
               : send(s, (const char *)buf, (int)n, 0);
    return k == (int)n;
}

// Game packet gaps, for the log: Pia's connection check ends a session after a few seconds without packets, with
// nothing from this layer, and the game says "Connection lost". These say which way the packets stopped: the game
// sending none (its loop stalled: a long load, a hitch) or none arriving. rx by node (a station: [0] = the host).
#define GAP_LOG_NS 2000000000ull
static uint64_t gap_tx, gap_rx[MAX_NODES];
static void gap_note(uint64_t *last, const char *what, int node) {
    uint64_t now = plat_now_ns(), prev = __atomic_exchange_n(last, now, __ATOMIC_RELAXED);
    if (!prev || now - prev < GAP_LOG_NS) return;
    if (node < 0) LOG("[ldn] the game sent no packets for %.1f s\n", (double)(now - prev) / 1e9);
    else LOG("[ldn] %s%.0d: no packets for %.1f s\n", what, node, (double)(now - prev) / 1e9);
}
static double gap_since(const uint64_t *last) {
    uint64_t t = __atomic_load_n(last, __ATOMIC_RELAXED);
    return t ? (double)(plat_now_ns() - t) / 1e9 : -1;
}

static Hello make_hello(bool scan_only, const uint8_t *user_name, uint16_t version) {  // version: the host's (see PROTO_MIN)
    Hello h = {0};
    memcpy(h.magic, PROTO_MAGIC, 4);
    h.version = version;
    h.scan_only = scan_only;
    h.lcv = L.lcv;
    memcpy(h.mac, L.mac, 6);
    if (user_name) memcpy(h.name, user_name, 0x20);
    return h;
}

// ---- the virtual network's packets (vsock.c -> here)
uint32_t ldn_own_ip(void) { return L.own_ip; }
uint32_t ldn_broadcast_ip(void) { return L.subnet ? L.subnet | 0xFF : 0xFFFFFFFFu; }
bool ldn_net_up(void) { return L.state == ST_AP_CREATED || L.state == ST_STATION_CONNECTED; }
bool ldn_hosting(void) { return L.state == ST_AP_CREATED; }

static bool udp_usable(const Link *l) { return l->udp_up && plat_now_ns() - l->udp_rx_ns < UDP_SILENCE_NS; }

// Host: deliver to the host's own sockets and/or forward to the stations (from: the sending node, 0 = the host).
static void host_route(int from, const VPacket *p, const void *data, uint32_t len) {
    bool all = p->dst_ip == ldn_broadcast_ip() || p->dst_ip == 0xFFFFFFFFu;
    if (all || p->dst_ip == L.own_ip) vsock_deliver(p, data, len);
    for (int i = 1; i < MAX_NODES; i++) {
        Link *l = &L.nodes[i];
        if (i == from || !l->alive || !(all || l->ip == p->dst_ip)) continue;
        hsock ds = L.disc_s;
        if (!(ds != BADSOCK && udp_usable(l) && udp_send(ds, &l->uaddr, l, U_DATA, p, data, len)))
            link_send(l, F_PACKET, p, sizeof *p, data, len);
    }
}

void ldn_send(const VPacket *p, const void *data, uint32_t len) {
    if (L.state == ST_AP_CREATED) { gap_note(&gap_tx, NULL, -1); host_route(0, p, data, len); return; }
    if (L.state != ST_STATION_CONNECTED) return;
    bool all = p->dst_ip == ldn_broadcast_ip() || p->dst_ip == 0xFFFFFFFFu;
    if (all || p->dst_ip == L.own_ip) vsock_deliver(p, data, len);  // (a broadcast reaches the sender too)
    if (p->dst_ip == L.own_ip) return;
    gap_note(&gap_tx, NULL, -1);
    hsock us = L.us;
    if (!(us != BADSOCK && udp_usable(&L.up) && udp_send(us, NULL, &L.up, U_DATA, p, data, len)))
        link_send(&L.up, F_PACKET, p, sizeof *p, data, len);
}

// The port's own messages to every other game in the network (reliable, in order: the TCP link).
void ldn_send_aux(const void *data, uint32_t len) {
    if (L.state == ST_AP_CREATED) {
        for (int i = 1; i < MAX_NODES; i++)
            if (L.nodes[i].alive) link_send(&L.nodes[i], F_AUX, data, len, NULL, 0);
    } else if (L.state == ST_STATION_CONNECTED) {
        link_send(&L.up, F_AUX, data, len, NULL, 0);
    }
}

// ---- MHGU_LDN_LAG=<ms>: received packets wait that long before they go on (testing high ping: set it on both
// ends, the round trip grows by twice the value). Kept in arrival order by one delivery thread.
typedef struct Delayed { struct Delayed *next; uint64_t due; int from; VPacket p; uint32_t len; uint8_t data[]; } Delayed;
static Delayed *lag_head, *lag_tail;
static pthread_mutex_t lag_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t lag_cv = PTHREAD_COND_INITIALIZER;

static void *lag_thread(void *arg) {
    (void)arg;
    pthread_mutex_lock(&lag_mu);
    for (;;) {
        while (!lag_head) pthread_cond_wait(&lag_cv, &lag_mu);
        Delayed *d = lag_head;
        uint64_t now = plat_now_ns();
        if (now < d->due) {
            pthread_mutex_unlock(&lag_mu);
            plat_sleep_until_ns(d->due);
            pthread_mutex_lock(&lag_mu);
            continue;
        }
        lag_head = d->next;
        if (!lag_head) lag_tail = NULL;
        pthread_mutex_unlock(&lag_mu);
        if (d->from > 0) host_route(d->from, &d->p, d->data, d->len);
        else vsock_deliver(&d->p, d->data, d->len);
        free(d);
        pthread_mutex_lock(&lag_mu);
    }
    return NULL;
}

// A packet from the link: from = the sending station (host side) or 0 (a station: from the host).
// MHGU_LDN_LOSS=<percent>: that share of the received game packets is dropped (testing a lossy connection).
static void link_received(int from, const VPacket *p, const void *data, uint32_t len) {
    static int lag_ms = -1, loss_pct;
    if (lag_ms < 0) {
        const char *e = getenv("MHGU_LDN_LAG");
        lag_ms = e ? atoi(e) : 0;
        if (lag_ms > 0) {
            pthread_t t;
            pthread_create(&t, NULL, lag_thread, NULL);
            LOG("[ldn] MHGU_LDN_LAG: received packets are held back %d ms\n", lag_ms);
        }
        if ((e = getenv("MHGU_LDN_LOSS")) && atoi(e) > 0) {
            loss_pct = atoi(e);
            LOG("[ldn] MHGU_LDN_LOSS: dropping %d%% of the received packets\n", loss_pct);
        }
    }
    if (from >= 0 && from < MAX_NODES) gap_note(&gap_rx[from], from ? "node " : "the host", from);
    if (loss_pct && (int)(arc4random() % 100) < loss_pct) return;
    if (lag_ms <= 0) {
        if (from > 0) host_route(from, p, data, len);
        else vsock_deliver(p, data, len);
        return;
    }
    Delayed *d = malloc(sizeof *d + len);
    if (!d) return;
    d->next = NULL, d->due = plat_now_ns() + (uint64_t)lag_ms * 1000000ull, d->from = from, d->p = *p, d->len = len;
    memcpy(d->data, data, len);
    pthread_mutex_lock(&lag_mu);
    if (lag_tail) lag_tail->next = d; else lag_head = d;
    lag_tail = d;
    pthread_cond_signal(&lag_cv);
    pthread_mutex_unlock(&lag_mu);
}

// ---- host
static void push_info_locked(int except) {  // to every station (and the hub server's list): the network changed
    for (int i = 1; i < MAX_NODES; i++)
        if (i != except && L.nodes[i].alive) link_send(&L.nodes[i], F_INFO, L.info, NETINFO_SIZE, NULL, 0);
    L.lobby_dirty = true;
}

// A station's connection: accepted here, or opened to the hub server for a player it announced (relay_pair != 0).
typedef struct { hsock s; struct sockaddr_in from; uint32_t relay_pair; uint64_t relay_secret; } Accepted;

static void *station_thread(void *arg) {
    Accepted acc = *(Accepted *)arg;
    free(arg);
    static __thread uint8_t buf[MAX_FRAME];
    uint8_t type;
    hset_timeout(acc.s, 5000);
    int n = frame_recv(acc.s, &type, buf);
    Hello h;
    if (n < (int)sizeof h || type != F_HELLO) { hclose(acc.s); return NULL; }
    memcpy(&h, buf, sizeof h);
    if (memcmp(h.magic, PROTO_MAGIC, 4) || !link_version_ok(h.version)) {
        uint32_t r = R_CONNECT_REJECTED;
        frame_send(acc.s, F_REFUSE, &r, 4, NULL, 0);
        hclose(acc.s);
        return NULL;
    }
    pthread_mutex_lock(&L.mu);
    if (h.scan_only || L.state != ST_AP_CREATED) {
        uint8_t info[NETINFO_SIZE];
        memcpy(info, L.info, sizeof info);
        bool up = L.state == ST_AP_CREATED;
        pthread_mutex_unlock(&L.mu);
        if (up) frame_send(acc.s, F_INFO, info, sizeof info, NULL, 0);
        hclose(acc.s);
        return NULL;
    }
    uint32_t refuse = 0;
    int slot = 0;
    if (h.lcv < L.lcv) refuse = R_VERSION_TOO_LOW;
    else if (h.lcv > L.lcv) refuse = R_VERSION_TOO_HIGH;
    else if (L.accept_policy == 1) refuse = R_CONNECT_REJECTED;  // RejectAll
    else if (L.info[NI_NODE_COUNT] >= L.info[NI_NODE_MAX]) refuse = R_TOO_MANY_PLAYERS;
    else {
        for (slot = 1; slot < MAX_NODES && (L.nodes[slot].alive || L.nodes[slot].has_thread); slot++) {}
        if (slot >= MAX_NODES || slot >= L.info[NI_NODE_MAX]) refuse = R_TOO_MANY_PLAYERS;
    }
    if (refuse) {
        pthread_mutex_unlock(&L.mu);
        frame_send(acc.s, F_REFUSE, &refuse, 4, NULL, 0);
        hclose(acc.s);
        LOG("[ldn] refused a player%s (result %#x)\n", acc.relay_pair ? " through the hub server" : "", refuse);
        return NULL;
    }
    Link *l = &L.nodes[slot];
    l->s = acc.s, l->ip = L.subnet | (uint32_t)(slot + 1), l->alive = true, l->has_thread = true;
    l->th = pthread_self();
    l->token = arc4random() | 1, l->udp_up = false, l->udp_rx_ns = 0;
    l->relay_pair = acc.relay_pair, l->relay_secret = acc.relay_secret;
    l->uaddr = acc.from;  // (relayed: the server, whose UDP port is its TCP port)
    if (l->relay_pair && L.disc_s != BADSOCK) relay_register(L.disc_s, l);
    uint8_t *nd = node_at(L.info, slot);
    memset(nd, 0, NODE_SIZE);
    wr32(nd + NODE_IP, l->ip);
    memcpy(nd + NODE_MAC, h.mac, 6);
    nd[NODE_ID] = (uint8_t)slot;
    nd[NODE_CONNECTED] = 1;
    memcpy(nd + NODE_NAME, h.name, 0x20);
    wr16(nd + NODE_LCV, h.lcv);
    L.info[NI_NODE_COUNT]++;
    uint8_t welcome[8 + NETINFO_SIZE] = {(uint8_t)slot};  // node, -, -, -, u32 UDP token, NetworkInfo
    wr32(welcome + 4, l->token);
    memcpy(welcome + 8, L.info, NETINFO_SIZE);
    link_send(l, F_WELCOME, welcome, sizeof welcome, NULL, 0);
    push_info_locked(slot);
    pthread_mutex_unlock(&L.mu);
    hset_timeout(acc.s, 0);
    LOG("[ldn] %.32s joined %s as %s (node %d)\n", h.name, acc.relay_pair ? "through the hub server" : "from the LAN / by address",
        ipstr(l->ip), slot);
    signal_change();

    while ((n = frame_recv(acc.s, &type, buf)) >= 0) {
        if (type == F_PACKET && n >= (int)sizeof(VPacket)) {
            VPacket p;
            memcpy(&p, buf, sizeof p);
            p.src_ip = l->ip;  // (a station speaks for itself only)
            link_received(slot, &p, buf + sizeof p, (uint32_t)n - sizeof p);
        } else if (type == F_AUX && n > 0) {  // to the host's own game and on to the other stations
            emsync_aux_received(buf, (uint32_t)n);
            hpscale_aux_received(buf, (uint32_t)n);
            hitsync_aux_received(buf, (uint32_t)n);
            partsync_aux_received(buf, (uint32_t)n);
            friends_aux_received(buf, (uint32_t)n);
            for (int i = 1; i < MAX_NODES; i++)
                if (i != slot && L.nodes[i].alive) link_send(&L.nodes[i], F_AUX, buf, (uint32_t)n, NULL, 0);
        }
    }

    pthread_mutex_lock(&L.mu);
    bool was = l->alive;
    link_close(l);
    if (was && L.state == ST_AP_CREATED) {
        memset(node_at(L.info, slot), 0, NODE_SIZE);
        if (L.info[NI_NODE_COUNT] > 1) L.info[NI_NODE_COUNT]--;
        push_info_locked(0);
    }
    l->has_thread = false;
    pthread_mutex_unlock(&L.mu);
    LOG("[ldn] node %d (%s) left (its last game packet %.1f s ago)\n", slot, ipstr(l->ip), gap_since(&gap_rx[slot]));
    __atomic_store_n(&gap_rx[slot], 0, __ATOMIC_RELAXED);
    vsock_peer_gone(l->ip);
    signal_change();
    return NULL;
}

// Accepts stations and answers LAN discovery probes until the listening sockets close.
static void *host_thread(void *arg) {
    (void)arg;
    uint64_t next_register = 0;
    for (;;) {
        hsock ls = L.listen_s, ds = L.disc_s;
        if (ls == BADSOCK) break;
        uint64_t now = plat_now_ns();
        if (ds != BADSOCK && now >= next_register) {  // relayed links: until UDP from the station gets through
            next_register = now + 1000000000ull;
            for (int i = 1; i < MAX_NODES; i++)
                if (L.nodes[i].alive && L.nodes[i].relay_pair && !udp_usable(&L.nodes[i])) relay_register(ds, &L.nodes[i]);
        }
        fd_set r;
        FD_ZERO(&r);
        FD_SET(ls, &r);
        if (ds != BADSOCK) FD_SET(ds, &r);
        struct timeval tv = {0, 200000};
        int k = select((int)(ls > ds || ds == BADSOCK ? ls : ds) + 1, &r, NULL, NULL, &tv);
        if (!L.hosting) break;
        if (k <= 0) continue;
        if (FD_ISSET(ls, &r)) {
            Accepted *a = calloc(1, sizeof *a);
            socklen_t al = sizeof a->from;
            a->s = accept(ls, (struct sockaddr *)&a->from, &al);
            if (a->s == BADSOCK) { free(a); continue; }
            int one = 1;
            setsockopt(a->s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
            if (!spawn(station_thread, a)) { hclose(a->s); free(a); }
        }
        if (ds != BADSOCK && FD_ISSET(ds, &r)) {
            static uint8_t probe[sizeof(UHdr) + sizeof(VPacket) + UDP_MAX_PAYLOAD];
            struct sockaddr_in from;
            socklen_t fl = sizeof from;
            int n = recvfrom(ds, (char *)probe, sizeof probe, 0, (struct sockaddr *)&from, &fl);
            if (n >= (int)sizeof(UHdr) && !memcmp(probe, UDP_MAGIC, 4)) {  // a station's datagram
                UHdr h;
                memcpy(&h, probe, sizeof h);
                int slot = 1;
                while (slot < MAX_NODES && !(L.nodes[slot].alive && L.nodes[slot].token == h.token)) slot++;
                if (slot == MAX_NODES) continue;
                Link *l = &L.nodes[slot];
                l->uaddr = from;  // (NAT may change it: the latest wins)
                l->udp_rx_ns = plat_now_ns();
                if (h.kind == U_HELLO) {
                    if (!l->udp_up) LOG("[ldn] node %d: game packets go by UDP\n", slot);
                    l->udp_up = true;
                    udp_send(ds, &from, l, U_HELLO_ACK, NULL, NULL, 0);
                } else if (h.kind == U_DATA && n >= (int)(sizeof h + sizeof(VPacket))) {
                    VPacket p;
                    memcpy(&p, probe + sizeof h, sizeof p);
                    p.src_ip = l->ip;
                    link_received(slot, &p, probe + sizeof h + sizeof p, (uint32_t)n - sizeof h - sizeof p);
                }
                continue;
            }
            if (n >= 6 && !memcmp(probe, PROTO_MAGIC, 4) && link_version_ok(rd16(probe + 4))) {
                uint8_t reply[8 + NETINFO_SIZE];
                memcpy(reply, PROTO_MAGIC, 4);
                wr16(reply + 4, rd16(probe + 4));  // (in the asker's version: a game of 3 drops any other)
                wr16(reply + 6, (uint16_t)L.port);
                pthread_mutex_lock(&L.mu);
                memcpy(reply + 8, L.info, NETINFO_SIZE);
                pthread_mutex_unlock(&L.mu);
                sendto(ds, (const char *)reply, sizeof reply, 0, (struct sockaddr *)&from, fl);
            }
        }
    }
    return NULL;
}

// ---- the hub server (internet hubs)
// ini Server: empty = the default server (LDN_DEFAULT_SERVER, config.h), "Off" = none. Its name into out
// (LOBBY_NAME bytes); false: no internet hubs. Server and Key are live settings (config_live_ldn): a change applies
// from the next search, join or connection to the server on.
#define LOBBY_NAME sizeof g_config.ldn_server
static bool lobby_server_of(const char *s, char *out) {
    if ((s[0] | 0x20) == 'o' && (s[1] | 0x20) == 'f' && (s[2] | 0x20) == 'f' && !s[3]) s = "";
    else if (!*s) s = LDN_DEFAULT_SERVER;
    snprintf(out, LOBBY_NAME, "%s", s);
    return *out;
}
static bool lobby_server(char *out) {
    char s[LOBBY_NAME];
    config_live_ldn(s, sizeof s, NULL, 0);
    return lobby_server_of(s, out);
}

// A request's header. The room is a hash of the matchmaking key (key NULL: ini Key; spaces around it ignored): hubs
// are listed only for players whose key matches, all of them without one. The server never sees the key itself.
static bool lobby_header(uint8_t *h, const char *key) {
    static const char salt[] = "MHGURecomp matchmaking key:";
    char live[sizeof g_config.ldn_key];
    if (!key) config_live_ldn(NULL, 0, live, sizeof live), key = live;
    memcpy(h, "MHGS", 4);
    wr16(h + 4, LOBBY_PROTO);
    wr16(h + 6, PROTO_VERSION);
    memset(h + 8, 0, 16);
    const char *k = key;
    while (*k == ' ') k++;
    size_t n = strlen(k);
    while (n && k[n - 1] == ' ') n--;
    if (!n) return false;
    Sha256 s;
    char hex[65];
    sha256_init(&s);
    sha256_update(&s, salt, sizeof salt - 1);
    sha256_update(&s, k, n);
    sha256_hex(&s, hex);
    for (int i = 0; i < 16; i++) {
        unsigned v;
        sscanf(hex + 2 * i, "%2x", &v);
        h[8 + i] = (uint8_t)v;
    }
    return true;
}

static const char *lobby_error(uint32_t code) {
    switch (code) {
    case SE_NOT_FOUND: return "the hub is gone";
    case SE_NO_ANSWER: return "the host did not answer";
    case SE_BUSY: return "the server is busy (too many hubs or requests from this address)";
    case SE_VERSION: return "the server speaks another protocol version";
    default: return "refused";
    }
}
static int lobby_state(uint32_t code) {  // a server's error as a HUB_* state (net.h)
    return code == SE_VERSION ? HUB_VERSION : code == SE_BUSY ? HUB_BUSY : HUB_REFUSED;
}

// What the player sees of the hub server: its last known state, for the settings menu (ldn_hub_status), and a notice
// on screen (overlay_notice) when it fails: hosting (the hub is not listed online), searching (only the LAN's hubs
// are found) or joining. Hosting notices come when the state changes; a search's every time, but not twice within
// 10 s. Texts in UI_TEXT are translated as the settings menu's (settings_locale.h,
// tests/test_settings_locale.py).
#define UI_TEXT(s) s
enum { NOTE_HOST, NOTE_SEARCH, NOTE_JOIN };
static pthread_mutex_t hub_mu = PTHREAD_MUTEX_INITIALIZER;
static struct { int state, ms, hubs; char server[LOBBY_NAME], key[sizeof g_config.ldn_key]; uint32_t check; } hub_now;
static int note_last[3];  // HUB_*: HUB_UNKNOWN and HUB_ONLINE are fine
static uint64_t note_at[3];

static void hub_set_locked(const char *srv, const char *key, int state, int ms, int hubs) {
    hub_now.state = state, hub_now.ms = ms, hub_now.hubs = hubs;
    snprintf(hub_now.server, sizeof hub_now.server, "%s", srv);
    snprintf(hub_now.key, sizeof hub_now.key, "%s", key);
}

static void hub_report(int what, const char *srv, int state, int ms, int hubs) {
    char key[sizeof g_config.ldn_key];
    config_live_ldn(NULL, 0, key, sizeof key);
    uint64_t now = plat_now_ns();
    pthread_mutex_lock(&hub_mu);
    if (hub_now.state != HUB_CHECKING && what != NOTE_JOIN) hub_set_locked(srv, key, state, ms, hubs);
    bool show = state == HUB_ONLINE ? what == NOTE_HOST && note_last[what] > HUB_ONLINE
                                    : what == NOTE_JOIN || note_last[what] != state || now - note_at[what] > 10000000000ull;
    note_last[what] = state;
    if (show) note_at[what] = now;
    pthread_mutex_unlock(&hub_mu);
    if (!show) return;
    const char *title;
    switch (state) {
    case HUB_ONLINE: title = UI_TEXT("Connected to the hub server %s"); break;
    case HUB_NOT_FOUND: title = UI_TEXT("Hub server %s not found"); break;
    case HUB_UNREACHABLE: title = UI_TEXT("Can't reach the hub server %s"); break;
    case HUB_LOST: title = UI_TEXT("Lost the connection to the hub server %s"); break;
    case HUB_BUSY: title = UI_TEXT("The hub server %s is busy"); break;
    case HUB_VERSION: title = UI_TEXT("The hub server %s runs another version"); break;
    case HUB_REFUSED: title = UI_TEXT("The hub server %s refused the request"); break;
    default: title = UI_TEXT("The hub server %s did not answer"); break;
    }
    static const char *const next[] = {UI_TEXT("Your hub is not listed online. Trying again..."),
                                       UI_TEXT("Only hubs on your local network are shown."),
                                       UI_TEXT("Could not join the hub.")};
    int lang = config_language();
    char line[LOBBY_NAME + 128];
    snprintf(line, sizeof line, settings_text(lang, title), srv);
    const char *text = state == HUB_ONLINE ? UI_TEXT("Your hub is listed online again.") : next[what];
    char join[sizeof g_config.ldn_join];
    config_live_ldn_join(join, sizeof join);
    if (what == NOTE_SEARCH && join[0]) text = UI_TEXT("Only hubs on your local network and Join addresses are shown.");
    overlay_notice(line, settings_text(lang, text));
}

static void friends_poke(void);  // (friends: what we do changed, tell them soon)

// Host: one thread per created network keeps it listed and opens a connection for each player the server announces.
// Threads of a network that is gone (lobby_gen moved on) end by themselves; nobody waits for them.
static volatile uint32_t lobby_gen;
typedef struct { uint32_t gen; struct sockaddr_in addr; uint64_t ticket; } LobbyTicket;

static bool lobby_wait(uint32_t gen, int ms) {  // false: the network is gone
    for (uint64_t end = plat_now_ns() + (uint64_t)ms * 1000000ull; plat_now_ns() < end && lobby_gen == gen;)
        plat_sleep_until_ns(plat_now_ns() + 100000000ull);
    return lobby_gen == gen;
}

static void *lobby_attach_thread(void *arg) {
    LobbyTicket t = *(LobbyTicket *)arg;
    free(arg);
    static __thread uint8_t buf[MAX_FRAME];
    hsock s = connect_to(&t.addr, 3000);
    if (s == BADSOCK) return NULL;
    uint8_t req[LOBBY_HEADER + 8], type;
    lobby_header(req, NULL);
    memcpy(req + LOBBY_HEADER, &t.ticket, 8);
    hset_timeout(s, 5000);
    int n;
    if (!frame_send(s, S_ATTACH, req, sizeof req, NULL, 0) || (n = frame_recv(s, &type, buf)) < 12 || type != S_SPLICED ||
        lobby_gen != t.gen) {
        LOG("[ldn] a player's connection through the hub server failed\n");
        hclose(s);
        return NULL;
    }
    Accepted *a = calloc(1, sizeof *a);
    a->s = s, a->from = t.addr, a->relay_pair = rd32(buf), a->relay_secret = rd64(buf + 4);
    return station_thread(a);
}

// A new session code (CODE_ALPHABET has 32 characters: arc4random % 32 is even)
static void code_new(char *out) {
    for (int i = 0; i < CODE_LEN; i++) out[i] = CODE_ALPHABET[arc4random() % 32];
    out[CODE_LEN] = 0;
}

static void *lobby_thread(void *arg) {
    uint32_t gen = (uint32_t)(uintptr_t)arg;
    static __thread uint8_t buf[MAX_FRAME];
    uint8_t req[LOBBY_HEADER + NETINFO_SIZE + CODE_LEN], type = 0;
    bool with_code = true;  // false: the server is older than version 4 (it took the HOST only without a code)
    int taken = 0;          // codes refused as taken in a row (a new one is tried at once, 3 times)
    while (lobby_gen == gen) {
        char srv[LOBBY_NAME];
        struct sockaddr_in addr;
        hsock s = BADSOCK;
        if (!lobby_server(srv)) break;
        bool named = resolve_host(srv, LOBBY_PORT, &addr);
        if (named) s = connect_to(&addr, 3000);
        if (s == BADSOCK) {
            LOG("[ldn] hub server %s %s%s: this hub is not listed online (trying again in 30 s)\n", srv,
                named ? "unreachable at " : "not found", named ? inet_ntoa(addr.sin_addr) : "");
            if (lobby_gen == gen) hub_report(NOTE_HOST, srv, named ? HUB_UNREACHABLE : HUB_NOT_FOUND, -1, -1);
            if (!lobby_wait(gen, 30000)) break;
            continue;
        }
        bool keyed = lobby_header(req, NULL);
        pthread_mutex_lock(&L.mu);
        // (the network may have closed while we connected - Hunter Search closes one every ~10 s: lobby_host_stop
        // moves lobby_gen on before it clears the code under L.mu, so this sees one or the other. A listing of a closed
        // network, or one without its code, is never sent: the server takes a protocol 4 listing without a code for a
        // game that only claims 4.)
        if (lobby_gen != gen || (with_code && !L.code[0])) {
            pthread_mutex_unlock(&L.mu);
            hclose(s);
            break;
        }
        memcpy(req + LOBBY_HEADER, L.info, NETINFO_SIZE);
        memcpy(req + LOBBY_HEADER + NETINFO_SIZE, L.code, CODE_LEN);
        bool coded = with_code && L.code[0];
        L.lobby_dirty = false;
        pthread_mutex_unlock(&L.mu);
        hset_timeout(s, 5000);
        int n = -1;
        uint64_t asked = plat_now_ns();
        if (frame_send(s, S_HOST, req, coded ? sizeof req : sizeof req - CODE_LEN, NULL, 0)) n = frame_recv(s, &type, buf);
        if (n < 8 || type != S_HOSTED) {
            bool error = n >= 4 && type == S_ERROR;
            uint32_t code = error ? rd32(buf) : 0;
            hclose(s);
            if (coded && code == SE_CODE_TAKEN) {  // another hub holds it: a new one (at once the first 3 times)
                pthread_mutex_lock(&L.mu);
                if (lobby_gen == gen) code_new(L.code);
                pthread_mutex_unlock(&L.mu);
                LOG("[ldn] hub server %s: that session code is taken, trying a new one\n", srv);
                if (++taken <= 3) continue;
            }
            if (coded && code == SE_BAD_REQUEST) {  // a server older than version 4: listed without a code
                with_code = false;
                LOG("[ldn] hub server %s is older than this game: the hub is listed without a session code\n", srv);
                continue;
            }
            LOG("[ldn] hub server %s (%s): can't list this hub (%s%s); trying again in 30 s\n", srv,
                inet_ntoa(addr.sin_addr), error ? lobby_error(code) : "no answer: ", error ? "" : reply_why(n, type, asked));
            if (lobby_gen == gen) hub_report(NOTE_HOST, srv, error ? lobby_state(rd32(buf)) : HUB_NO_ANSWER, -1, -1);
            if (!lobby_wait(gen, 30000)) break;
            continue;
        }
        LOG("[ldn] hub listed on the hub server %s: %s%s\n", srv,
            keyed ? "players with the same matchmaking key see it" : "public, every player sees it",
            coded ? ", with its session code" : "");
        L.code_listed = coded;
        taken = 0;
        friends_poke();
        hub_report(NOTE_HOST, srv, HUB_ONLINE, (int)((plat_now_ns() - asked) / 1000000), -1);
        uint64_t now = plat_now_ns(), last_rx = now, next_ping = now + LOBBY_PING_NS;
        while (lobby_gen == gen) {
            now = plat_now_ns();
            if (L.lobby_dirty) {
                uint8_t info[NETINFO_SIZE];
                pthread_mutex_lock(&L.mu);
                memcpy(info, L.info, NETINFO_SIZE);
                L.lobby_dirty = false;
                pthread_mutex_unlock(&L.mu);
                if (!frame_send(s, S_UPDATE, info, NETINFO_SIZE, NULL, 0)) break;
            }
            if (now >= next_ping) {
                if (!frame_send(s, S_PING, NULL, 0, NULL, 0)) break;
                next_ping = now + LOBBY_PING_NS;
            }
            if (now - last_rx > 3 * LOBBY_PING_NS) break;
            fd_set r;
            FD_ZERO(&r);
            FD_SET(s, &r);
            struct timeval tv = {0, 200000};
            if (select((int)s + 1, &r, NULL, NULL, &tv) <= 0) continue;
            if ((n = frame_recv(s, &type, buf)) < 0) break;
            last_rx = plat_now_ns();
            if (type == S_INCOMING && n >= 8) {
                LobbyTicket *t = malloc(sizeof *t);
                if (!t) continue;
                t->gen = gen, t->addr = addr, t->ticket = rd64(buf);
                if (!spawn(lobby_attach_thread, t)) free(t);
            }
        }
        hclose(s);
        L.code_listed = false;
        if (lobby_gen != gen) break;
        LOG("[ldn] lost the hub server: this hub is not listed online (trying again in 10 s)\n");
        hub_report(NOTE_HOST, srv, HUB_LOST, -1, -1);
        if (!lobby_wait(gen, 10000)) break;
    }
    return NULL;
}

static void lobby_host_start(void) {
    uint32_t gen = ++lobby_gen;
    char srv[LOBBY_NAME];
    pthread_mutex_lock(&hub_mu);
    note_last[NOTE_HOST] = HUB_ONLINE;  // (each hub tells of its own first failure)
    pthread_mutex_unlock(&hub_mu);
    if (lobby_server(srv)) spawn(lobby_thread, (void *)(uintptr_t)gen);
}
static void lobby_host_stop(void) {
    lobby_gen++;
    pthread_mutex_lock(&L.mu);
    L.code[0] = 0, L.code_listed = false;
    pthread_mutex_unlock(&L.mu);
    friends_poke();
}

// Station: the hubs the server lists for a key (NULL: ini Key). A HUB_* state; ms: the request's round trip.
#define LOBBY_LIST_MAX 24
typedef struct {
    uint8_t infos[LOBBY_LIST_MAX][NETINFO_SIZE];
    uint64_t ids[LOBBY_LIST_MAX];
    uint16_t vers[LOBBY_LIST_MAX];             // each hub's link version
    char codes[LOBBY_LIST_MAX][CODE_LEN + 1];  // and session code ("": none)
    int n, state, ms;
    struct sockaddr_in addr;
    char server[LOBBY_NAME];
    char why[136];  // HUB_NO_ANSWER: the address asked and what came instead (reply_why)
} LobbyList;

// A HUBS (u64 id, NetworkInfo each) or HUBS4 (u64 id, u16 link version, code[8], NetworkInfo) answer into r. A server
// older than version 4 answers HUBS, of hubs of our version only.
static void lobby_hubs(const uint8_t *buf, int n, uint8_t type, LobbyList *r) {
    const uint32_t entry = type == S_HUBS4 ? 8 + 2 + CODE_LEN + NETINFO_SIZE : 8 + NETINFO_SIZE;
    uint32_t count = rd32(buf);
    r->n = 0;
    for (uint32_t i = 0; i < count && r->n < LOBBY_LIST_MAX && 4 + (i + 1) * entry <= (uint32_t)n; i++) {
        const uint8_t *e = buf + 4 + i * entry;
        // (the server lists the protocols it pools: one older than PROTO_MIN can't be played with; to one newer than
        // ours we say ours, and its host decides, as ours does for 3)
        if (type == S_HUBS4 && rd16(e + 8) < PROTO_MIN) continue;
        r->ids[r->n] = rd64(e);
        r->vers[r->n] = PROTO_VERSION, r->codes[r->n][0] = 0;
        if (type == S_HUBS4) {
            uint16_t v = rd16(e + 8);
            r->vers[r->n] = v > PROTO_VERSION ? PROTO_VERSION : v;
            char raw[CODE_LEN + 1];
            memcpy(raw, e + 10, CODE_LEN), raw[CODE_LEN] = 0;  // (zeros: no code; anything else not a code: none)
            if (!raw[0] || strlen(raw) != CODE_LEN || !ldn_code_normalize(raw, r->codes[r->n])) r->codes[r->n][0] = 0;
            e += 2 + CODE_LEN;
        }
        memcpy(r->infos[r->n++], e + 8, NETINFO_SIZE);
    }
}

static int lobby_list(const char *srv, const char *key, int connect_ms, LobbyList *r) {
    static __thread uint8_t buf[MAX_FRAME];
    r->n = 0, r->ms = -1, r->why[0] = 0;
    if (!resolve_host(srv, LOBBY_PORT, &r->addr)) return HUB_NOT_FOUND;
    hsock s = connect_to(&r->addr, connect_ms);
    if (s == BADSOCK) {
        snprintf(r->why, sizeof r->why, "at %s", inet_ntoa(r->addr.sin_addr));
        return HUB_UNREACHABLE;
    }
    uint8_t req[LOBBY_HEADER], type = 0;
    lobby_header(req, key);
    hset_timeout(s, 2000);
    uint64_t asked = plat_now_ns();
    int n = frame_send(s, S_LIST, req, sizeof req, NULL, 0) ? frame_recv(s, &type, buf) : -1;
    r->ms = (int)((plat_now_ns() - asked) / 1000000);
    hclose(s);
    if (n >= 4 && type == S_ERROR) return lobby_state(rd32(buf));
    if (n < 4 || (type != S_HUBS && type != S_HUBS4)) {
        snprintf(r->why, sizeof r->why, "at %s, %s", inet_ntoa(r->addr.sin_addr), reply_why(n, type, asked));
        return HUB_NO_ANSWER;
    }
    lobby_hubs(buf, n, type, r);
    return HUB_ONLINE;
}

// Scan's request for the server's list runs in a thread of its own while the LAN is searched, and Scan waits for it
// SCAN_LIST_WAIT_MS at most. The game's network thread is the one that scans (Hunter Search scans every ~10 s, by
// itself) and the game waits for that thread before it travels: a request that never ends - a name lookup that hangs,
// for which no timeout of ours applies - must not hold it. A late answer is dropped; while one is still out, later
// scans search the LAN only, so a lookup that never returns leaves one thread behind, not one per scan.
#define SCAN_LIST_WAIT_MS 4000
typedef struct {
    LobbyList r;  // (r.server set by Scan)
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool done;
    struct timespec deadline;
    int refs;  // Scan and the thread: the last to let go frees it
} ScanList;
static int scan_lists_out;  // requests whose thread has not ended

static void scan_list_release(ScanList *s) {
    pthread_mutex_lock(&s->mu);
    bool last = --s->refs == 0;
    pthread_mutex_unlock(&s->mu);
    if (!last) return;
    pthread_cond_destroy(&s->cv);
    pthread_mutex_destroy(&s->mu);
    free(s);
}

static void *lobby_list_thread(void *arg) {
    ScanList *s = arg;
    LobbyList *r = &s->r;
    r->state = lobby_list(r->server, NULL, 1500, r);
    pthread_mutex_lock(&s->mu);
    s->done = true;
    pthread_cond_signal(&s->cv);
    pthread_mutex_unlock(&s->mu);
    __atomic_store_n(&scan_lists_out, 0, __ATOMIC_RELEASE);
    scan_list_release(s);
    return NULL;
}

// A list request for this scan (NULL: no server, or an earlier request is still out).
static ScanList *scan_list_start(void) {
    ScanList *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    if (!lobby_server(s->r.server)) { free(s); return NULL; }
    int idle = 0;
    if (!__atomic_compare_exchange_n(&scan_lists_out, &idle, 1, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        free(s);
        return NULL;
    }
    if (pthread_mutex_init(&s->mu, NULL)) goto failed;
    if (pthread_cond_init(&s->cv, NULL)) {
        pthread_mutex_destroy(&s->mu);
        goto failed;
    }
    clock_gettime(CLOCK_REALTIME, &s->deadline);
    s->deadline.tv_sec += SCAN_LIST_WAIT_MS / 1000;
    s->refs = 2;
    if (!spawn(lobby_list_thread, s)) {
        pthread_cond_destroy(&s->cv);
        pthread_mutex_destroy(&s->mu);
        goto failed;
    }
    return s;

failed:
    __atomic_store_n(&scan_lists_out, 0, __ATOMIC_RELEASE);
    free(s);
    return NULL;
}

// true: the list came in time (s->r holds it)
static bool scan_list_wait(ScanList *s) {
    pthread_mutex_lock(&s->mu);
    while (!s->done)
        if (pthread_cond_timedwait(&s->cv, &s->mu, &s->deadline)) break;  // (timed out: done is read once more below)
    bool done = s->done;
    pthread_mutex_unlock(&s->mu);
    if (!done)
        LOG("[ldn] hub server %s: no list after %d s: only LAN / Join hubs are given to the game this time\n",
            s->r.server, SCAN_LIST_WAIT_MS / 1000);
    return done;
}

// The settings menu's check (net.h): the server and key being edited, in a thread of its own.
typedef struct { uint32_t check; char server[LOBBY_NAME], key[sizeof g_config.ldn_key]; } HubCheck;

static void *hub_check_thread(void *arg) {
    HubCheck *c = arg;
    LobbyList *r = malloc(sizeof *r);
    int state = r ? lobby_list(c->server, c->key, 3000, r) : HUB_UNKNOWN;
    int ms = r ? r->ms : -1, hubs = state == HUB_ONLINE ? r->n : -1;
    pthread_mutex_lock(&hub_mu);
    if (hub_now.check == c->check) hub_set_locked(c->server, c->key, state, ms, hubs);
    pthread_mutex_unlock(&hub_mu);
    LOG("[ldn] hub server check: %s: state %d, %d ms, %d hub(s) for this key%s%s\n", c->server, state, ms, hubs,
        r && r->why[0] ? ": " : "", r ? r->why : "");
    free(r);
    free(c);
    return NULL;
}

void ldn_hub_check(const char *server, const char *key) {
    HubCheck *c = calloc(1, sizeof *c);
    if (!c) return;
    hnet_init();
    bool on = lobby_server_of(server, c->server);
    snprintf(c->key, sizeof c->key, "%s", key);
    pthread_mutex_lock(&hub_mu);
    c->check = ++hub_now.check;
    hub_set_locked(c->server, c->key, on ? HUB_CHECKING : HUB_OFF, -1, -1);
    pthread_mutex_unlock(&hub_mu);
    if (on && spawn(hub_check_thread, c)) return;
    if (on) {
        pthread_mutex_lock(&hub_mu);
        hub_set_locked(c->server, c->key, HUB_UNKNOWN, -1, -1);
        pthread_mutex_unlock(&hub_mu);
    }
    free(c);
}

int ldn_hub_status(const char *server, const char *key, int *ms, int *hubs) {
    char name[LOBBY_NAME];
    if (!lobby_server_of(server, name)) return HUB_OFF;
    pthread_mutex_lock(&hub_mu);
    // (the server's state holds whatever the key; the hub count only for the key it was for)
    int state = strcmp(hub_now.server, name) ? HUB_UNKNOWN : hub_now.state;
    if (ms) *ms = hub_now.ms;
    if (hubs) *hubs = strcmp(hub_now.key, key) ? -1 : hub_now.hubs;
    pthread_mutex_unlock(&hub_mu);
    return state;
}

// Joining a listed hub: the server asks its host to connect and splices the two. 0, else an nn::ldn result.
// code: the hub's session code when known (a found hub's, an invite's): with it the server lets us join from any room.
static uint32_t lobby_join(const struct sockaddr_in *addr, uint64_t hub, const char *hub_code, hsock *out, uint32_t *pair,
                           uint64_t *secret) {
    static uint8_t buf[MAX_FRAME];
    char srv[LOBBY_NAME];
    if (!lobby_server(srv)) snprintf(srv, sizeof srv, "%s", inet_ntoa(addr->sin_addr));
    hsock s = connect_to(addr, 3000);
    if (s == BADSOCK) {
        LOG("[ldn] can't reach the hub server\n");
        hub_report(NOTE_JOIN, srv, HUB_UNREACHABLE, -1, -1);
        return R_CONNECT_TIMEOUT;
    }
    uint8_t req[LOBBY_HEADER + 8 + CODE_LEN], type = 0;
    lobby_header(req, NULL);
    memcpy(req + LOBBY_HEADER, &hub, 8);
    bool coded = hub_code && strlen(hub_code) == CODE_LEN;
    if (coded) memcpy(req + LOBBY_HEADER + 8, hub_code, CODE_LEN);
    hset_timeout(s, 12000);  // (the server waits up to 10 s for the host)
    uint64_t asked = plat_now_ns();
    int n = frame_send(s, S_JOIN, req, coded ? sizeof req : sizeof req - CODE_LEN, NULL, 0) ? frame_recv(s, &type, buf) : -1;
    if (n >= 12 && type == S_SPLICED) {
        *out = s, *pair = rd32(buf), *secret = rd64(buf + 4);
        return 0;
    }
    hclose(s);
    uint32_t code = n >= 4 && type == S_ERROR ? rd32(buf) : 0;
    LOG("[ldn] joining through the hub server (%s) failed: %s%s\n", inet_ntoa(addr->sin_addr),
        code ? lobby_error(code) : "no answer: ", code ? "" : reply_why(n, type, asked));
    if (code == SE_NO_ANSWER) {  // (a hub that is gone: the game says so itself)
        int lang = config_language();
        overlay_notice(settings_text(lang, UI_TEXT("Could not join the hub.")),
                       settings_text(lang, UI_TEXT("The host did not answer through the hub server.")));
    } else if (code != SE_NOT_FOUND) {
        hub_report(NOTE_JOIN, srv, code ? lobby_state(code) : HUB_NO_ANSWER, -1, -1);
    }
    return code == SE_NOT_FOUND ? R_CONNECT_NOT_FOUND : code == SE_BUSY ? R_CONNECT_REJECTED : R_CONNECT_TIMEOUT;
}

// ---- session codes (link version 4)
// A code as typed: case, spaces and dashes don't matter, and Crockford's look-alikes are read as they're meant (O as
// 0, I and L as 1). false: not 8 of the alphabet's characters.
bool ldn_code_normalize(const char *in, char *out) {
    int n = 0;
    for (; *in; in++) {
        char ch = *in;
        if (ch == ' ' || ch == '-') continue;
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
        if (ch == 'O') ch = '0';
        if (ch == 'I' || ch == 'L') ch = '1';
        if (!strchr(CODE_ALPHABET, ch) || n == CODE_LEN) return false;
        out[n++] = ch;
    }
    out[n] = 0;
    return n == CODE_LEN;
}

static void code_shown(const char *code, char *out, size_t size) {  // "ABCD-EFGH"
    snprintf(out, size, "%.4s-%.4s", code, code + 4);
}

// The code of the hub we're in, for sharing: ours when hosting one the hub server listed with it, else the one we
// joined through the hub server. A Hunter Search network (it lasts seconds) has none worth sharing.
static bool hunt_search(const uint8_t *info);
bool ldn_session_code(char *out, size_t size) {
    char code[CODE_LEN + 1] = "";
    pthread_mutex_lock(&L.mu);
    if (!hunt_search(L.info)) {
        if (L.state == ST_AP_CREATED && L.code_listed) snprintf(code, sizeof code, "%s", L.code);
        else if (L.state == ST_STATION_CONNECTED) snprintf(code, sizeof code, "%s", L.joined_code);
    }
    pthread_mutex_unlock(&L.mu);
    if (!code[0]) return false;
    code_shown(code, out, size);
    return true;
}

// A Hunter Search network, not a hub (server/server.go huntSearch): room for 2, 0xFF at advertise byte 0x1C (hubs have
// 1). The 8 bytes before it, at 0x14, are the host's account id (ldn_account_id), not a constant.
static bool hunt_search(const uint8_t *info) {
    const uint8_t *adv = info + NI_ADV;
    return info[NI_NODE_MAX] == 2 && rd16(info + NI_ADV_SIZE) > 0x1C && adv[0x1C] == 0xFF;
}

// Join by code (invites): the hub a session code names, found on the hub server (FIND) and put first in the game's
// searches for INVITE_KEEP_NS, so the player picks it in Join Hub; joining it sends the code, which the server lets in
// from any room. One invite at a time: a new code replaces the last.
#define INVITE_KEEP_NS 600000000000ull  // 10 minutes
static pthread_mutex_t invite_mu = PTHREAD_MUTEX_INITIALIZER;
static struct {
    int state;  // LDN_INVITE_*
    uint32_t gen;
    char code[CODE_LEN + 1], server[LOBBY_NAME];
    struct sockaddr_in addr;
    uint64_t hub, at;
    uint16_t ver;
    uint8_t info[NETINFO_SIZE];
} invite;

static void *invite_thread(void *arg) {
    uint32_t gen = (uint32_t)(uintptr_t)arg;
    static __thread uint8_t buf[MAX_FRAME];
    char code[CODE_LEN + 1], srv[LOBBY_NAME];
    pthread_mutex_lock(&invite_mu);
    snprintf(code, sizeof code, "%s", invite.code);
    snprintf(srv, sizeof srv, "%s", invite.server);
    pthread_mutex_unlock(&invite_mu);
    int state = LDN_INVITE_FAILED;
    struct sockaddr_in addr;
    LobbyList *r = NULL;
    if (resolve_host(srv, LOBBY_PORT, &addr)) {
        hsock s = connect_to(&addr, 3000);
        if (s != BADSOCK) {
            uint8_t req[LOBBY_HEADER + CODE_LEN], type;
            lobby_header(req, NULL);
            memcpy(req + LOBBY_HEADER, code, CODE_LEN);
            hset_timeout(s, 4000);
            uint64_t asked = plat_now_ns();
            int n = frame_send(s, S_FIND, req, sizeof req, NULL, 0) ? frame_recv(s, &type, buf) : -1;
            hclose(s);
            if (n >= 4 && type == S_HUBS4 && (r = malloc(sizeof *r))) {
                lobby_hubs(buf, n, type, r);
                state = r->n == 1 && info_sane(r->infos[0]) ? LDN_INVITE_READY : LDN_INVITE_NOT_FOUND;
            } else if (n >= 4 && type == S_ERROR) {
                state = rd32(buf) == SE_BUSY ? LDN_INVITE_FAILED : LDN_INVITE_OLD_SERVER;
            } else {  // a server older than version 4 hangs up on FIND at once; one that runs out the time is just slow
                state = plat_now_ns() - asked < 3000000000ull ? LDN_INVITE_OLD_SERVER : LDN_INVITE_FAILED;
            }
        }
    }
    LOG("[ldn] session code %s on %s: %s\n", code, srv,
        state == LDN_INVITE_READY ? "found" : state == LDN_INVITE_NOT_FOUND ? "no such hub" :
        state == LDN_INVITE_OLD_SERVER ? "the hub server doesn't know session codes" : "no answer");
    pthread_mutex_lock(&invite_mu);
    bool mine = invite.gen == gen;
    if (mine) {
        invite.state = state, invite.addr = addr, invite.at = plat_now_ns();
        if (state == LDN_INVITE_READY) {
            invite.hub = r->ids[0], invite.ver = r->vers[0];
            memcpy(invite.info, r->infos[0], NETINFO_SIZE);
        }
    }
    pthread_mutex_unlock(&invite_mu);
    free(r);
    if (!mine) return NULL;
    int lang = config_language();
    if (state == LDN_INVITE_READY)
        overlay_notice(settings_text(lang, UI_TEXT("Hub found")),
                       settings_text(lang, UI_TEXT("Search for hubs in Join Hub: it is first in the list.")));
    else if (state == LDN_INVITE_NOT_FOUND)
        overlay_notice(settings_text(lang, UI_TEXT("No hub has that code")),
                       settings_text(lang, UI_TEXT("It may have closed, or be on another hub server.")));
    else
        overlay_notice(settings_text(lang, UI_TEXT("Could not look up the code")),
                       settings_text(lang, state == LDN_INVITE_OLD_SERVER ? UI_TEXT("The hub server is older than this game.")
                                                                          : UI_TEXT("The hub server did not answer.")));
    return NULL;
}

bool ldn_join_code(const char *typed, const char *server) {
    char code[CODE_LEN + 1], srv[LOBBY_NAME];
    if (!ldn_code_normalize(typed, code)) return false;
    if (server && *server) snprintf(srv, sizeof srv, "%s", server);
    else if (!lobby_server(srv)) return false;
    hnet_init();
    pthread_mutex_lock(&invite_mu);
    uint32_t gen = ++invite.gen;
    invite.state = LDN_INVITE_SEARCHING;
    snprintf(invite.code, sizeof invite.code, "%s", code);
    snprintf(invite.server, sizeof invite.server, "%s", srv);
    pthread_mutex_unlock(&invite_mu);
    if (!spawn(invite_thread, (void *)(uintptr_t)gen)) {
        pthread_mutex_lock(&invite_mu);
        if (invite.gen == gen) invite.state = LDN_INVITE_FAILED;
        pthread_mutex_unlock(&invite_mu);
    }
    return true;
}

int ldn_invite_state(char *code, size_t size) {
    pthread_mutex_lock(&invite_mu);
    int state = invite.state;
    if (state == LDN_INVITE_READY && plat_now_ns() - invite.at > INVITE_KEEP_NS) state = invite.state = LDN_INVITE_NONE;
    if (code) code_shown(invite.code, code, size);
    pthread_mutex_unlock(&invite_mu);
    return state;
}

// For Discord: "code@server" of the hub we're in (empty: none to share).
bool ldn_join_secret(char *out, size_t size) {
    char code[16], srv[LOBBY_NAME];
    if (!ldn_session_code(code, sizeof code) || !lobby_server(srv)) return false;
    snprintf(out, size, "%s@%s", code, srv);
    return true;
}

// A join secret from Discord (someone's "Join"): only for our own hub server, so that a made-up one can't send the
// game to a server the player never chose.
void ldn_join_from_secret(const char *secret) {
    char code[CODE_LEN + 1], srv[LOBBY_NAME], mine[LOBBY_NAME], part[32];
    const char *at = strchr(secret, '@');
    if (!at || (size_t)(at - secret) >= sizeof part) return;
    memcpy(part, secret, (size_t)(at - secret)), part[at - secret] = 0;
    snprintf(srv, sizeof srv, "%s", at + 1);
    if (!ldn_code_normalize(part, code)) return;
    int lang = config_language();
    if (!lobby_server(mine) || strcmp(mine, srv)) {
        LOG("[ldn] Discord join: the hub is on another hub server (%s)\n", srv);
        char line[LOBBY_NAME + 128];
        snprintf(line, sizeof line, settings_text(lang, UI_TEXT("That hub is on the hub server %s")), srv);
        overlay_notice(line, settings_text(lang, UI_TEXT("Set the same hub server in Multiplayer to join it.")));
        return;
    }
    LOG("[ldn] Discord join: session code %s\n", code);
    ldn_join_code(code, NULL);
}

// ---- friends (link version 4)
// This install's identity is a random secret in the save folder (friends-id.bin: it goes with the saves, never in the
// settings file people share); its friend code is SHA-256("MHGURecomp friend:" + secret), the first 10 bytes, shown
// as 16 characters. friends.txt beside it lists the friends: a code and a name a line. A thread tells the hub server
// every FRIENDS_POLL_NS (and soon after we start or stop hosting, join or leave) what we do and the hunter name our
// requests show, and hears which friends are online that list us back, and who lists us that we don't list: friend
// requests. Adding a player is the request; accepting is adding them back. A rejected request stays out until the game
// restarts (F.rejected), unless we add that player ourselves. In a hub, the games of version 4 tell each other their
// friend codes and hunter names (F_AUX 0xE9 hellos), so a hunter there is added with a click. ini FriendRequests Off:
// no requests shown, no hellos sent (adding by code still works).
#define FRIENDS_POLL_NS 30000000000ull
#define FRIENDS_GAP_NS 5000000000ull  // (the least between two requests: a hosted or joined hub may change fast)
#define HELLO_EVERY_NS 60000000000ull  // a hub's hellos also again this often (and whenever its players change)
#define FRIEND_REQUESTS_MAX 8
#define FRIENDS_REMOVED_MAX 64  // (the server takes this many in a PRESENCE; full: the oldest goes)
#define HUNTERS_MAX (MAX_NODES - 1)
#define FRIEND_MAGIC 0xE9u  // aux message (emsync.c 0xE5, hpscale.c 0xE6, hitsync.c 0xE7, partsync.c 0xE8)
static pthread_mutex_t friends_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t friends_cv = PTHREAD_COND_INITIALIZER;
static struct {
    bool loaded, started, poked, polled;
    uint8_t secret[FRIEND_SECRET], id[FRIEND_LEN];
    int n, server_state;
    LdnFriend list[LDN_FRIENDS_MAX];
    uint8_t ids[LDN_FRIENDS_MAX][FRIEND_LEN];
    // requests now (from the last answer), the ones rejected this session, and when each player's request last got a
    // notice (friend_request_noted)
    int nreq;
    LdnRequest req[FRIEND_REQUESTS_MAX];
    uint8_t req_ids[FRIEND_REQUESTS_MAX][FRIEND_LEN];
    int nrejected, ntold;
    uint8_t rejected[64][FRIEND_LEN], told[64][FRIEND_LEN];
    uint64_t told_ns[64];
    // the players removed from the friends (friends.txt "removed" lines): their requests aren't shown until they are
    // added again, and the hub server is told, so their games drop us too (an old listing of theirs is no request)
    int nremoved;
    uint8_t removed[FRIENDS_REMOVED_MAX][FRIEND_LEN];
    char removed_names[FRIENDS_REMOVED_MAX][33];
    // the hub's hunters that said hello: by their address in the network
    int nhunters;
    struct { uint32_t ip; uint8_t id[FRIEND_LEN]; char name[33]; } hunters[HUNTERS_MAX];
} F = {.server_state = HUB_UNKNOWN};

static bool id_in(const uint8_t (*set)[FRIEND_LEN], int n, const uint8_t *id) {
    for (int i = 0; i < n; i++)
        if (!memcmp(set[i], id, FRIEND_LEN)) return true;
    return false;
}
static void id_add(uint8_t (*set)[FRIEND_LEN], int *n, int max, const uint8_t *id) {  // (full: the oldest goes)
    if (id_in((const uint8_t (*)[FRIEND_LEN])set, *n, id)) return;
    if (*n == max) memmove(set[0], set[1], (size_t)(max - 1) * FRIEND_LEN), (*n)--;
    memcpy(set[(*n)++], id, FRIEND_LEN);
}
// A notice for a friend request: when it is new since the last answer (sent, sent again, or its sender back online),
// but not twice within FRIEND_NOTE_AGAIN_NS from the same player, so nobody can fill the screen with them (friends_mu held)
#define FRIEND_NOTE_AGAIN_NS 600000000000ull
static bool friend_request_noted(const uint8_t *id) {
    uint64_t now = plat_now_ns();
    for (int i = 0; i < F.ntold; i++)
        if (!memcmp(F.told[i], id, FRIEND_LEN)) {
            if (now - F.told_ns[i] < FRIEND_NOTE_AGAIN_NS) return false;
            F.told_ns[i] = now;
            return true;
        }
    if (F.ntold == 64) {  // (full: the oldest goes)
        memmove(F.told[0], F.told[1], 63 * FRIEND_LEN);
        memmove(&F.told_ns[0], &F.told_ns[1], 63 * sizeof F.told_ns[0]);
        F.ntold--;
    }
    memcpy(F.told[F.ntold], id, FRIEND_LEN);
    F.told_ns[F.ntold++] = now;
    return true;
}
static bool friend_removed_del(const uint8_t *id);
static bool friend_drop_locked(const uint8_t *id);
static void friends_save_locked(void);
static void id_remove(uint8_t (*set)[FRIEND_LEN], int *n, const uint8_t *id) {
    for (int i = 0; i < *n; i++)
        if (!memcmp(set[i], id, FRIEND_LEN)) {
            memmove(set[i], set[i + 1], (size_t)(*n - i - 1) * FRIEND_LEN);
            (*n)--;
            return;
        }
}

static void friends_file(char *out, size_t size, const char *name) {
    const char *dir = getenv("MHGU_SAVE_DIR");
    snprintf(out, size, "%s/%s", dir && *dir ? dir : g_save_dir, name);
}

static void friend_text(const uint8_t *id, char *out) {  // 10 bytes -> 16 characters, 5 bits each (most significant first)
    for (int i = 0; i < 16; i++) {
        int v = 0;
        for (int b = 0; b < 5; b++) {
            int k = i * 5 + b;
            v = v << 1 | (id[k / 8] >> (7 - k % 8) & 1);
        }
        out[i] = CODE_ALPHABET[v];
    }
    out[16] = 0;
}

static bool friend_parse(const char *typed, uint8_t *id) {  // the 16 characters (as ldn_code_normalize reads them)
    uint8_t v[16];
    int n = 0;
    for (; *typed && n <= 16; typed++) {
        char ch = *typed;
        if (ch == ' ' || ch == '-') continue;
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 'a' + 'A');
        if (ch == 'O') ch = '0';
        if (ch == 'I' || ch == 'L') ch = '1';
        const char *p = strchr(CODE_ALPHABET, ch);
        if (!p || !ch || n == 16) return false;
        v[n++] = (uint8_t)(p - CODE_ALPHABET);
    }
    if (n != 16) return false;
    memset(id, 0, FRIEND_LEN);
    for (int i = 0; i < 16; i++)
        for (int b = 0; b < 5; b++)
            if (v[i] >> (4 - b) & 1) id[(i * 5 + b) / 8] |= (uint8_t)(0x80 >> ((i * 5 + b) % 8));
    return true;
}

static void friend_shown(const char *text, char *out, size_t size) {  // "ABCD-EFGH-JKMN-PQRS"
    snprintf(out, size, "%.4s-%.4s-%.4s-%.4s", text, text + 4, text + 8, text + 12);
}

static void friends_save_locked(void) {
    char path[512], tmp[520];
    friends_file(path, sizeof path, "friends.txt");
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(tmp, "w");
    if (!f) { LOG("[ldn] can't write %s\n", tmp); return; }
    fprintf(f, "# MHGURecomp friends: a friend code and a name a line (the settings menu's Network page edits it)\n");
    for (int i = 0; i < F.n; i++) {
        char t[17];
        friend_text(F.ids[i], t);
        fprintf(f, "%s %s\n", t, F.list[i].name);
    }
    // ("removed" lines: players taken out of the friends; older games skip them, not being codes)
    for (int i = 0; i < F.nremoved; i++) {
        char t[17];
        friend_text(F.removed[i], t);
        fprintf(f, "removed %s %s\n", t, F.removed_names[i]);
    }
    if (fclose(f) || (remove(path), rename(tmp, path))) LOG("[ldn] can't write %s\n", path);
}

static void friends_load_locked(void) {
    if (F.loaded) return;
    F.loaded = true;
    char path[512];
    friends_file(path, sizeof path, "friends-id.bin");
    FILE *f = fopen(path, "rb");
    bool have = f && fread(F.secret, 1, FRIEND_SECRET, f) == FRIEND_SECRET;
    if (f) fclose(f);
    if (!have) {  // a new identity: made once, then kept with the saves
        rand_bytes(F.secret, FRIEND_SECRET);
        mkdir(getenv("MHGU_SAVE_DIR") && *getenv("MHGU_SAVE_DIR") ? getenv("MHGU_SAVE_DIR") : g_save_dir, 0755);  // (a new install)
        if ((f = fopen(path, "wb"))) {
            fwrite(F.secret, 1, FRIEND_SECRET, f);
            fclose(f);
            LOG("[ldn] a friend code made for this install (%s)\n", path);
        } else {
            LOG("[ldn] can't write %s: the friend code lasts until the game closes\n", path);
        }
    }
    Sha256 s;
    char hex[65];
    sha256_init(&s);
    sha256_update(&s, "MHGURecomp friend:", 18);
    sha256_update(&s, F.secret, FRIEND_SECRET);
    sha256_hex(&s, hex);
    for (int i = 0; i < FRIEND_LEN; i++) {
        unsigned v;
        sscanf(hex + 2 * i, "%2x", &v);
        F.id[i] = (uint8_t)v;
    }
    friends_file(path, sizeof path, "friends.txt");
    if (!(f = fopen(path, "r"))) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char *e = line + strlen(line);
        while (e > line && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ')) *--e = 0;
        char *sp = strchr(line, ' ');
        if (line[0] == '#' || !line[0]) continue;
        if (sp) *sp = 0;
        else sp = e - 1;  // (a code without a name: sp + 1 is the empty string at the end)
        uint8_t id[FRIEND_LEN];
        if (!strcmp(line, "removed")) {  // removed CODE name
            char *code = sp + 1, *nsp = strchr(code, ' ');
            if (nsp) *nsp = 0;
            if (friend_parse(code, id) && memcmp(id, F.id, FRIEND_LEN) && F.nremoved < FRIENDS_REMOVED_MAX &&
                !id_in((const uint8_t (*)[FRIEND_LEN])F.removed, F.nremoved, id)) {
                snprintf(F.removed_names[F.nremoved], sizeof F.removed_names[0], "%s", nsp ? nsp + 1 : "");
                memcpy(F.removed[F.nremoved++], id, FRIEND_LEN);
            }
            continue;
        }
        if (F.n >= LDN_FRIENDS_MAX || !friend_parse(line, id) || !memcmp(id, F.id, FRIEND_LEN)) continue;
        LdnFriend *fr = &F.list[F.n];
        memset(fr, 0, sizeof *fr);
        char t[17];
        friend_text(id, t);
        friend_shown(t, fr->code, sizeof fr->code);
        snprintf(fr->name, sizeof fr->name, "%s", sp[1] ? sp + 1 : fr->code);  // (no name: the code, as when added)
        fr->state = LDN_FRIEND_UNKNOWN;
        memcpy(F.ids[F.n++], id, FRIEND_LEN);
    }
    fclose(f);
}

static void friends_poke(void) {
    pthread_mutex_lock(&friends_mu);
    F.poked = true;
    pthread_cond_signal(&friends_cv);
    pthread_mutex_unlock(&friends_mu);
}

// What we do, for the friends: hosting a hub (with its code once listed with one), in a hub joined through the hub
// server (its code when we know it), or just in the game. Hunter Search networks don't count.
static uint8_t friends_my_state(char *code) {
    uint8_t state = 0;
    memset(code, 0, CODE_LEN);
    pthread_mutex_lock(&L.mu);
    if (!hunt_search(L.info)) {
        if (L.state == ST_AP_CREATED) {
            state = 1;
            if (L.code_listed) memcpy(code, L.code, CODE_LEN);
        } else if (L.state == ST_STATION_CONNECTED && L.up.relay_pair) {
            state = 2;
            memcpy(code, L.joined_code, strlen(L.joined_code) == CODE_LEN ? CODE_LEN : 0);
        }
    }
    pthread_mutex_unlock(&L.mu);
    return state;
}

static pthread_mutex_t hunter_name_mu = PTHREAD_MUTEX_INITIALIZER;
static char hunter_name[33];

void ldn_hunter_name_update(void) {
    static uint64_t next;
    uint64_t now = plat_now_ns();
    if (now < next) return;
    next = now + 1000000000ull;

    // MHGU 1.4.0: sGameControl's local slot, sPlayer's slots, and the player's data/name.
    uint32_t control = LD32(0x1a8ca48u), players = LD32(0x1a85b58u);
    if (control < 0x08000000u || control >= 0xf0000000u || players < 0x08000000u || players >= 0xf0000000u) return;
    uint32_t slot = LD32(control + 0x30u);
    if (slot >= 4) return;
    uint32_t player = LD32(players + 0x1cu + 4u * slot);
    if (player < 0x08000000u || player >= 0xf0000000u || (player & 3u)) return;
    uint32_t data = LD32(player + 0x13c4u);
    if (data < 0x08000000u || data >= 0xf0000000u || (data & 3u)) return;
    char name[33] = {0};
    memcpy(name, G2H(data + 0x514u), 32);
    if (!name[0]) return;
    pthread_mutex_lock(&hunter_name_mu);
    memcpy(hunter_name, name, sizeof name);
    pthread_mutex_unlock(&hunter_name_mu);
}

// The name our friend requests and hellos show: the hunter's, without anything that isn't plain text (at most 32 bytes).
static size_t friends_my_name(char *out) {
    char name[33];
    pthread_mutex_lock(&hunter_name_mu);
    memcpy(name, hunter_name, sizeof name);
    pthread_mutex_unlock(&hunter_name_mu);
    size_t n = 0;
    for (const char *p = name; *p && n < 32; p++)
        if ((unsigned char)*p >= 0x20 && *p != 0x7F) out[n++] = *p;
    out[n] = 0;
    return n;
}

// A friend hello into the hub (to every other game; version 3 games drop it): u8 magic, u8 1, u8 name length, u8 0,
// u32 our address in the network, friend code[10], name. Sent when the hub's players change and every
// HELLO_EVERY_NS; not in crossplay (no F_AUX there) nor with FriendRequests Off. Also forgets hunters who left.
static void friends_hello_tick(void) {
    static uint64_t sig, next;
    bool up = ldn_net_up();
    uint64_t s = 0;
    uint32_t own = 0;
    uint32_t ips[MAX_NODES] = {0};
    int nips = 0;
    if (up) {
        pthread_mutex_lock(&L.mu);
        own = L.own_ip;
        for (int i = 0; i < MAX_NODES; i++) {
            const uint8_t *nd = node_at(L.info, i);
            if (!nd[NODE_CONNECTED]) continue;
            ips[nips++] = rd32(nd + NODE_IP);
            s = s * 1000003u + rd32(nd + NODE_IP);
        }
        pthread_mutex_unlock(&L.mu);
        s = s * 31 + own;
    }
    pthread_mutex_lock(&friends_mu);  // (hunters no longer in the hub, or every one when there is none)
    for (int i = 0; i < F.nhunters;) {
        bool in = false;
        for (int k = 0; k < nips; k++) in |= ips[k] == F.hunters[i].ip && ips[k] != own;
        if (in) { i++; continue; }
        memmove(&F.hunters[i], &F.hunters[i + 1], (size_t)(F.nhunters - i - 1) * sizeof F.hunters[0]);
        F.nhunters--;
    }
    uint8_t id[FRIEND_LEN];
    memcpy(id, F.id, FRIEND_LEN);
    pthread_mutex_unlock(&friends_mu);
    uint64_t now = plat_now_ns();
    if (!up || !config_live_friend_requests() || nips < 2) { sig = 0; return; }
    if (s == sig && now < next) return;
    sig = s, next = now + HELLO_EVERY_NS;
    uint8_t m[8 + FRIEND_LEN + 32];
    char name[33];
    size_t nl = friends_my_name(name);
    m[0] = FRIEND_MAGIC, m[1] = 1, m[2] = (uint8_t)nl, m[3] = 0;
    wr32(m + 4, own);
    memcpy(m + 8, id, FRIEND_LEN);
    memcpy(m + 8 + FRIEND_LEN, name, nl);
    ldn_send_aux(m, (uint32_t)(8 + FRIEND_LEN + nl));
}

void friends_aux_received(const void *data, uint32_t len) {
    const uint8_t *m = data;
    if (len < 8 + FRIEND_LEN || m[0] != FRIEND_MAGIC || m[1] != 1 || m[2] > 32 || len < 8u + FRIEND_LEN + m[2]) return;
    uint32_t ip = rd32(m + 4);
    pthread_mutex_lock(&friends_mu);
    if (memcmp(m + 8, F.id, FRIEND_LEN)) {
        int i = 0;
        while (i < F.nhunters && F.hunters[i].ip != ip) i++;
        if (i == F.nhunters && F.nhunters < HUNTERS_MAX)
            F.nhunters++, LOG("[ldn] friends: a hunter in the hub shared their friend code (%d now)\n", F.nhunters);
        if (i < F.nhunters) {
            F.hunters[i].ip = ip;
            memcpy(F.hunters[i].id, m + 8, FRIEND_LEN);
            size_t k = 0;
            for (size_t j = 0; j < m[2]; j++)
                if (m[8 + FRIEND_LEN + j] >= 0x20 && m[8 + FRIEND_LEN + j] != 0x7F) F.hunters[i].name[k++] = (char)m[8 + FRIEND_LEN + j];
            F.hunters[i].name[k] = 0;
        }
        // A friend in our list with no name of their own (added by code alone, which names them with the code; or a
        // friends.txt line without a name) takes the hunter name their game goes by (a name the player typed stays).
        uint8_t was[FRIEND_LEN];
        char shown[33] = "";
        size_t k = 0;
        for (size_t j = 0; j < m[2]; j++)
            if (m[8 + FRIEND_LEN + j] >= 0x20 && m[8 + FRIEND_LEN + j] != 0x7F) shown[k++] = (char)m[8 + FRIEND_LEN + j];
        shown[k] = 0;
        for (int f = 0; k && f < F.n; f++) {
            LdnFriend *fr = &F.list[f];
            if (memcmp(F.ids[f], m + 8, FRIEND_LEN) || (fr->name[0] && !(friend_parse(fr->name, was) && !memcmp(was, F.ids[f], FRIEND_LEN))))
                continue;
            snprintf(fr->name, sizeof fr->name, "%s", shown);
            LOG("[ldn] friends: %s is named %s from the hub\n", fr->code, fr->name);
            friends_save_locked();
            break;
        }
    }
    pthread_mutex_unlock(&friends_mu);
}

static void *friends_thread(void *arg) {
    (void)arg;
    static uint8_t buf[MAX_FRAME];
    uint64_t last = 0;
    for (;;) {
        pthread_mutex_lock(&friends_mu);
        for (;;) {
            uint64_t now = plat_now_ns();
            if (now - last >= FRIENDS_POLL_NS || (F.poked && now - last >= FRIENDS_GAP_NS)) break;
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += 1;
            pthread_cond_timedwait(&friends_cv, &friends_mu, &ts);
            pthread_mutex_unlock(&friends_mu);
            friends_hello_tick();  // (every second: the hub's hellos)
            pthread_mutex_lock(&friends_mu);
        }
        F.poked = false;
        int n = F.n;
        uint8_t ids[LDN_FRIENDS_MAX][FRIEND_LEN], secret[FRIEND_SECRET], removed[FRIENDS_REMOVED_MAX][FRIEND_LEN];
        memcpy(ids, F.ids, sizeof ids);
        memcpy(secret, F.secret, sizeof secret);
        int nremoved = F.nremoved;
        memcpy(removed, F.removed, sizeof removed);
        pthread_mutex_unlock(&friends_mu);
        last = plat_now_ns();
        char srv[LOBBY_NAME];
        int state = HUB_UNKNOWN;
        bool requests = config_live_friend_requests();
        if (!n && !requests) continue;  // (nobody to tell, nobody to hear from)
        if (!lobby_server(srv)) state = HUB_OFF;
        uint8_t req[LOBBY_HEADER + FRIEND_SECRET + 1 + CODE_LEN + 1 + LDN_FRIENDS_MAX * FRIEND_LEN + 1 + 32 + 1 +
                    FRIENDS_REMOVED_MAX * FRIEND_LEN], type = 0;
        int got = -1;
        struct sockaddr_in addr;
        char why[160] = "";  // (for the log: why the server can't be asked)
        if (state != HUB_OFF) {
            state = HUB_NOT_FOUND;
            snprintf(why, sizeof why, ": %s not found", srv);
            if (resolve_host(srv, LOBBY_PORT, &addr)) {
                state = HUB_UNREACHABLE;
                snprintf(why, sizeof why, ": unreachable at %s", inet_ntoa(addr.sin_addr));
                hsock s = connect_to(&addr, 3000);
                if (s != BADSOCK) {
                    lobby_header(req, NULL);
                    uint8_t *p = req + LOBBY_HEADER;
                    memcpy(p, secret, FRIEND_SECRET), p += FRIEND_SECRET;
                    *p = friends_my_state((char *)p + 1), p += 1 + CODE_LEN;
                    *p++ = (uint8_t)n;
                    memcpy(p, ids, (size_t)n * FRIEND_LEN), p += n * FRIEND_LEN;
                    char name[33];
                    size_t nl = friends_my_name(name);  // (what our requests show the players we added)
                    if (nl || nremoved) *p++ = (uint8_t)nl, memcpy(p, name, nl), p += nl;
                    if (nremoved) {  // (after the name: the players we removed; a server older than that ignores them)
                        *p++ = (uint8_t)nremoved;
                        memcpy(p, removed, (size_t)nremoved * FRIEND_LEN), p += nremoved * FRIEND_LEN;
                    }
                    hset_timeout(s, 4000);
                    uint64_t asked = plat_now_ns();
                    got = frame_send(s, S_PRESENCE, req, (uint32_t)(p - req), NULL, 0) ? frame_recv(s, &type, buf) : -1;
                    hclose(s);
                    // (a server older than version 4 hangs up on PRESENCE at once, without a word. Nothing in time, a
                    // reset or anything else is the way there failing, not the server's age: "unreachable", not "too
                    // old" - a 0.20.0 player with a flaky connection was told the server was too old)
                    bool old = got < 0 && io_hung_up && plat_now_ns() - asked < 3000000000ull;
                    state = got >= 1 && type == S_FRIENDS ? HUB_ONLINE
                          : got >= 4 && type == S_ERROR   ? lobby_state(rd32(buf))
                          : old                           ? HUB_VERSION
                                                          : HUB_NO_ANSWER;
                    if (state == HUB_NO_ANSWER)
                        snprintf(why, sizeof why, ": no answer at %s: %s", inet_ntoa(addr.sin_addr),
                                 reply_why(got, type, asked));
                    else if (state != HUB_ONLINE)
                        snprintf(why, sizeof why, ": %s", got >= 4 && type == S_ERROR ? lobby_error(rd32(buf)) : "");
                }
            }
        }
        char notes[6][96];
        int nn = 0;
        pthread_mutex_lock(&friends_mu);
        if (state != F.server_state && (state == HUB_ONLINE || F.server_state == HUB_ONLINE || F.server_state == HUB_UNKNOWN))
            LOG("[ldn] friends: the hub server %s%s\n", state == HUB_ONLINE ? "answers" : state == HUB_VERSION
                ? "doesn't know friends (older than this game)" : "can't be asked now",
                state == HUB_ONLINE || state == HUB_VERSION ? "" : why);
        F.server_state = state;
        int was_req = F.nreq, was_mutual = 0, now_mutual = 0;
        for (int i = 0; i < F.n; i++) was_mutual += F.list[i].mutual && F.list[i].state != LDN_FRIEND_OFFLINE;
        if (state == HUB_ONLINE) {
            int count = buf[0];
            const int entry = FRIEND_LEN + 1 + CODE_LEN;
            for (int i = 0; i < F.n; i++) {
                LdnFriend *fr = &F.list[i];
                int was = fr->state, now = LDN_FRIEND_OFFLINE;
                fr->hub[0] = 0;
                for (int k = 0; k < count && 1 + (k + 1) * entry <= got; k++) {
                    const uint8_t *e = buf + 1 + k * entry;
                    if (memcmp(e, F.ids[i], FRIEND_LEN)) continue;
                    uint8_t st = e[FRIEND_LEN];
                    now = st == 1 ? LDN_FRIEND_HOSTING : st == 2 ? LDN_FRIEND_IN_HUB : LDN_FRIEND_ONLINE;
                    memcpy(fr->hub, e + FRIEND_LEN + 1, CODE_LEN);
                    fr->hub[CODE_LEN] = 0;
                    fr->mutual = true;  // (the server tells only friends who list us back)
                }
                fr->state = now;
                // A notice when a friend starts hosting ([Multiplayer] FriendHubNotices On), or comes online from
                // offline (FriendOnlineNotices On); none from the first answer (it only learns who is online already)
                // or for a friend still unknown.
                bool hosting = now == LDN_FRIEND_HOSTING && was != LDN_FRIEND_HOSTING;
                bool came = now != LDN_FRIEND_OFFLINE && was == LDN_FRIEND_OFFLINE;
                if (F.polled && was != LDN_FRIEND_UNKNOWN && nn < 4 && ((hosting && config_live_friend_hub_notices()) || (came && config_live_friend_online_notices())))
                    snprintf(notes[nn++], sizeof notes[0], "%c%s", hosting ? 'H' : 'O', fr->name);
            }
            // the requests after the friends: u8 r, r x (friend[10], u8 len, name); rejected ones and those with
            // FriendRequests Off are left out. One that wasn't in the last answer gets a notice (friend_request_noted).
            uint8_t before[FRIEND_REQUESTS_MAX][FRIEND_LEN];
            int nbefore = F.nreq;
            memcpy(before, F.req_ids, sizeof before);
            F.nreq = 0;
            int at = 1 + count * entry;
            int r = at < got ? buf[at++] : 0, k = 0;
            for (; k < r && at + FRIEND_LEN + 1 <= got; k++) {
                const uint8_t *e = buf + at;
                int nl = e[FRIEND_LEN];
                if (nl > 32 || at + FRIEND_LEN + 1 + nl > got) break;
                at += FRIEND_LEN + 1 + nl;
                // (not shown: rejected this session, removed from the friends until added again, a friend already)
                if (!requests || F.nreq == FRIEND_REQUESTS_MAX || id_in((const uint8_t (*)[FRIEND_LEN])F.rejected, F.nrejected, e) ||
                    id_in((const uint8_t (*)[FRIEND_LEN])F.removed, F.nremoved, e) ||
                    id_in((const uint8_t (*)[FRIEND_LEN])F.ids, F.n, e) || !memcmp(e, F.id, FRIEND_LEN))
                    continue;
                LdnRequest *q = &F.req[F.nreq];
                char t[17];
                friend_text(e, t);
                friend_shown(t, q->code, sizeof q->code);
                size_t w = 0;
                for (int j = 0; j < nl && w < 32; j++)
                    if (e[FRIEND_LEN + 1 + j] >= 0x20 && e[FRIEND_LEN + 1 + j] != 0x7F) q->name[w++] = (char)e[FRIEND_LEN + 1 + j];
                q->name[w] = 0;
                if (!w) snprintf(q->name, sizeof q->name, "%s", q->code);
                memcpy(F.req_ids[F.nreq++], e, FRIEND_LEN);
                if (!id_in((const uint8_t (*)[FRIEND_LEN])before, nbefore, e) && nn < 6 && friend_request_noted(e))
                    snprintf(notes[nn++], sizeof notes[0], "R%s", q->name);
            }
            // then (a server that knows removals, only when there are any) u8 g, g x friend[10]: friends that removed
            // us. They go from the list too (not into the removed list: a request of theirs later is a new one).
            if (k == r && at < got) {
                int g = buf[at++];
                bool changed = false;
                for (int i = 0; i < g && at + FRIEND_LEN <= got; i++, at += FRIEND_LEN)
                    for (int f = 0; f < F.n; f++)
                        if (!memcmp(F.ids[f], buf + at, FRIEND_LEN)) {
                            LOG("[ldn] friends: %s removed us: out of the friends list\n", F.list[f].name);
                            friend_drop_locked(buf + at);
                            changed = true;
                            break;
                        }
                if (changed) friends_save_locked();
            }
            F.polled = true;
            for (int i = 0; i < F.n; i++) now_mutual += F.list[i].mutual && F.list[i].state != LDN_FRIEND_OFFLINE;
            if (F.nreq != was_req) LOG("[ldn] friends: %d friend request(s)\n", F.nreq);
            if (now_mutual != was_mutual) LOG("[ldn] friends: %d of %d friend(s) online\n", now_mutual, F.n);
        }
        pthread_mutex_unlock(&friends_mu);
        int lang = config_language();
        for (int i = 0; i < nn; i++) {
            char line[160];
            const char *title = notes[i][0] == 'H' ? UI_TEXT("%s is hosting a hub")
                              : notes[i][0] == 'R' ? UI_TEXT("%s wants to be friends")
                                                   : UI_TEXT("%s is online");
            const char *text = notes[i][0] == 'H' ? UI_TEXT("To join, open Network in Settings.")
                             : notes[i][0] == 'R' ? UI_TEXT("To accept or reject, open Network in Settings.")
                                                  : UI_TEXT("Your friend is playing.");
            snprintf(line, sizeof line, settings_text(lang, title), notes[i] + 1);
            overlay_notice(line, settings_text(lang, text));
        }
    }
    return NULL;
}

void ldn_friends_start(void) {
    pthread_mutex_lock(&friends_mu);
    friends_load_locked();
    bool start = !F.started;
    F.started = true;
    pthread_mutex_unlock(&friends_mu);
    if (start) hnet_init(), spawn(friends_thread, NULL);
}

void ldn_my_friend_code(char *out, size_t size) {
    pthread_mutex_lock(&friends_mu);
    friends_load_locked();
    char t[17];
    friend_text(F.id, t);
    pthread_mutex_unlock(&friends_mu);
    friend_shown(t, out, size);
}

int ldn_friends(LdnFriend *out, int max, int *server_state) {
    pthread_mutex_lock(&friends_mu);
    friends_load_locked();
    int n = F.n < max ? F.n : max;
    memcpy(out, F.list, (size_t)n * sizeof *out);
    if (server_state) *server_state = F.server_state;
    pthread_mutex_unlock(&friends_mu);
    return n;
}

// "code name" as typed (the name may be left out). NULL: added; else why not (UI_TEXT: the menu translates it).
const char *ldn_friend_add(const char *typed) {
    char code[64], name[64] = "";
    while (*typed == ' ') typed++;
    const char *sp = strchr(typed, ' ');
    size_t cl = sp ? (size_t)(sp - typed) : strlen(typed);
    if (cl >= sizeof code) return UI_TEXT("That is not a friend code: 16 letters and digits.");
    memcpy(code, typed, cl), code[cl] = 0;
    if (sp) {
        while (*sp == ' ') sp++;
        snprintf(name, sizeof name, "%.32s", sp);
    }
    uint8_t id[FRIEND_LEN];
    if (!friend_parse(code, id)) return UI_TEXT("That is not a friend code: 16 letters and digits.");
    pthread_mutex_lock(&friends_mu);
    friends_load_locked();
    const char *why = NULL;
    if (!memcmp(id, F.id, FRIEND_LEN)) why = UI_TEXT("That is your own friend code.");
    for (int i = 0; !why && i < F.n; i++)
        if (!memcmp(id, F.ids[i], FRIEND_LEN)) why = UI_TEXT("That friend is in the list already.");
    if (!why && F.n >= LDN_FRIENDS_MAX) why = UI_TEXT("The friends list is full.");
    if (!why) {
        LdnFriend *fr = &F.list[F.n];
        memset(fr, 0, sizeof *fr);
        char t[17];
        friend_text(id, t);
        friend_shown(t, fr->code, sizeof fr->code);
        snprintf(fr->name, sizeof fr->name, "%s", *name ? name : fr->code);
        fr->state = LDN_FRIEND_UNKNOWN;
        memcpy(F.ids[F.n++], id, FRIEND_LEN);
        friend_removed_del(id);  // (a player we removed, added again: out of the removed list)
        friends_save_locked();
        // (adding a player we rejected takes them back; their request, if any, is answered by this)
        id_remove(F.rejected, &F.nrejected, id);
        for (int i = 0; i < F.nreq; i++)
            if (!memcmp(F.req_ids[i], id, FRIEND_LEN)) {
                memmove(&F.req[i], &F.req[i + 1], (size_t)(F.nreq - i - 1) * sizeof F.req[0]);
                memmove(F.req_ids[i], F.req_ids[i + 1], (size_t)(F.nreq - i - 1) * FRIEND_LEN);
                F.nreq--;
                break;
            }
    }
    pthread_mutex_unlock(&friends_mu);
    if (!why) friends_poke();
    return why;
}

// The removed list (friends_mu held): a player in (with the name they had; full: the oldest goes), or out
static void friend_removed_add(const uint8_t *id, const char *name) {
    for (int i = 0; i < F.nremoved; i++)
        if (!memcmp(F.removed[i], id, FRIEND_LEN)) return;
    if (F.nremoved == FRIENDS_REMOVED_MAX) {
        memmove(F.removed[0], F.removed[1], (FRIENDS_REMOVED_MAX - 1) * FRIEND_LEN);
        memmove(F.removed_names[0], F.removed_names[1], (FRIENDS_REMOVED_MAX - 1) * sizeof F.removed_names[0]);
        F.nremoved--;
    }
    snprintf(F.removed_names[F.nremoved], sizeof F.removed_names[0], "%s", name);
    memcpy(F.removed[F.nremoved++], id, FRIEND_LEN);
}
static bool friend_removed_del(const uint8_t *id) {
    for (int i = 0; i < F.nremoved; i++)
        if (!memcmp(F.removed[i], id, FRIEND_LEN)) {
            memmove(F.removed[i], F.removed[i + 1], (size_t)(F.nremoved - i - 1) * FRIEND_LEN);
            memmove(F.removed_names[i], F.removed_names[i + 1], (size_t)(F.nremoved - i - 1) * sizeof F.removed_names[0]);
            F.nremoved--;
            return true;
        }
    return false;
}
// friends_mu held: a friend out of the list (and saved); false: not in it
static bool friend_drop_locked(const uint8_t *id) {
    for (int i = 0; i < F.n; i++)
        if (!memcmp(id, F.ids[i], FRIEND_LEN)) {
            memmove(&F.list[i], &F.list[i + 1], (size_t)(F.n - i - 1) * sizeof F.list[0]);
            memmove(F.ids[i], F.ids[i + 1], (size_t)(F.n - i - 1) * FRIEND_LEN);
            F.n--;
            return true;
        }
    return false;
}

// Removing a friend: out of the list, into the removed list (kept in friends.txt): their request is not shown again
// (their game may still list us: that would come back as one) until we add them ourselves, and the hub server tells
// their game, which drops us too.
void ldn_friend_remove(const char *code) {
    uint8_t id[FRIEND_LEN];
    if (!friend_parse(code, id)) return;
    pthread_mutex_lock(&friends_mu);
    for (int i = 0; i < F.n; i++)
        if (!memcmp(id, F.ids[i], FRIEND_LEN)) {
            friend_removed_add(id, F.list[i].name);
            friend_drop_locked(id);
            friends_save_locked();
            break;
        }
    pthread_mutex_unlock(&friends_mu);
    friends_poke();
}

int ldn_friend_requests(LdnRequest *out, int max) {
    pthread_mutex_lock(&friends_mu);
    int n = config_live_friend_requests() ? (F.nreq < max ? F.nreq : max) : 0;
    memcpy(out, F.req, (size_t)n * sizeof *out);
    pthread_mutex_unlock(&friends_mu);
    return n;
}

// Accept: the player is added (with the name their request showed). Reject: out of the requests until the game
// restarts (or until we add them ourselves).
void ldn_friend_request_answer(const char *code, bool accept) {
    uint8_t id[FRIEND_LEN];
    if (!friend_parse(code, id)) return;
    char name[33] = "";
    pthread_mutex_lock(&friends_mu);
    for (int i = 0; i < F.nreq; i++)
        if (!memcmp(F.req_ids[i], id, FRIEND_LEN)) {
            snprintf(name, sizeof name, "%s", F.req[i].name);
            memmove(&F.req[i], &F.req[i + 1], (size_t)(F.nreq - i - 1) * sizeof F.req[0]);
            memmove(F.req_ids[i], F.req_ids[i + 1], (size_t)(F.nreq - i - 1) * FRIEND_LEN);
            F.nreq--;
            break;
        }
    if (!accept) id_add(F.rejected, &F.nrejected, 64, id);
    pthread_mutex_unlock(&friends_mu);
    if (accept) {
        char typed[64];
        snprintf(typed, sizeof typed, "%s %s", code, name);
        ldn_friend_add(typed);
    }
    LOG("[ldn] friend request %s\n", accept ? "accepted" : "rejected (until the game restarts)");
}

int ldn_hub_hunters(LdnHunter *out, int max) {
    pthread_mutex_lock(&friends_mu);
    int n = 0;
    for (int i = 0; i < F.nhunters && n < max; i++) {
        LdnHunter *h = &out[n++];
        char t[17];
        friend_text(F.hunters[i].id, t);
        friend_shown(t, h->code, sizeof h->code);
        snprintf(h->name, sizeof h->name, "%s", F.hunters[i].name[0] ? F.hunters[i].name : h->code);
        h->state = LDN_HUNTER_ADD;
        for (int k = 0; k < F.n; k++)
            if (!memcmp(F.ids[k], F.hunters[i].id, FRIEND_LEN)) h->state = F.list[k].mutual ? LDN_HUNTER_FRIEND : LDN_HUNTER_ADDED;
    }
    pthread_mutex_unlock(&friends_mu);
    return n;
}

// An account id from a friend code: SHA-256("MHGURecomp account:" + code), the first 8 bytes (little endian), never 0
// nor the id every game had before version 4 (0x1234567890abcdef). The hub's advertise data carries its host's at
// 0x14, and the game compares its friends' ids with it.
static uint64_t account_of(const uint8_t *id) {
    Sha256 s;
    char hex[65];
    sha256_init(&s);
    sha256_update(&s, "MHGURecomp account:", 19);
    sha256_update(&s, id, FRIEND_LEN);
    sha256_hex(&s, hex);
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) {
        unsigned b;
        sscanf(hex + 2 * i, "%2x", &b);
        v = v << 8 | b;
    }
    if (!v || v == 0x1234567890abcdefull) v ^= 0x8000000000000001ull;
    return v;
}

uint64_t ldn_account_id(void) {
    pthread_mutex_lock(&friends_mu);
    friends_load_locked();
    uint64_t v = account_of(F.id);
    pthread_mutex_unlock(&friends_mu);
    return v;
}

// The game's friends: those in our list the hub server has told us list us back (adding a code alone doesn't make
// someone a friend to the game: that would let them past a friends-only passcode one-sidedly). names (may be NULL):
// the names in our list.
int ldn_game_friends(uint64_t *ids, char (*names)[33], int max) {
    pthread_mutex_lock(&friends_mu);
    friends_load_locked();
    int n = 0;
    for (int i = 0; i < F.n && n < max; i++)
        if (F.list[i].mutual) {
            if (names) snprintf(names[n], sizeof names[n], "%s", F.list[i].name);
            ids[n++] = account_of(F.ids[i]);
        }
    pthread_mutex_unlock(&friends_mu);
    return n;
}
int ldn_friend_account_ids(uint64_t *out, int max) { return ldn_game_friends(out, NULL, max); }

static bool host_start(void) {
    hnet_init();
    int port = config_live_ldn_port();
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    hsock ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    bool bound = ls != BADSOCK && !bind(ls, (struct sockaddr *)&a, sizeof a);
    bool any_port = false;  // the port is taken: still hosting through the hub server, on a port of the system's choice
    char srv[LOBBY_NAME];
    bool online = lobby_server(srv);
    if (ls != BADSOCK && !bound && online) {
        a.sin_port = 0;
        any_port = bound = !bind(ls, (struct sockaddr *)&a, sizeof a);
    }
    if (!bound || listen(ls, 8)) {
        LOG("[ldn] can't listen on TCP port %d (in use by another program?): nobody can join this hub\n", port);
        if (ls != BADSOCK) hclose(ls);
        return false;
    }
    hsock ds = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (ds != BADSOCK && bind(ds, (struct sockaddr *)&a, sizeof a)) {
        a.sin_port = 0;  // (for the hub server's relay; LAN search needs the port)
        if (!online || bind(ds, (struct sockaddr *)&a, sizeof a)) { hclose(ds); ds = BADSOCK; }
        if (!any_port) LOG("[ldn] UDP port %d is in use: no LAN search (only Join addresses)\n", port);
    }
    L.listen_s = ls, L.disc_s = ds, L.hosting = true, L.port = port;
    pthread_create(&L.host_th, NULL, host_thread, NULL);
    if (any_port) LOG("[ldn] port %d is in use: hosting only through the hub server\n", port);
    else LOG("[ldn] hosting: players join this computer's address, port %d (TCP, and UDP for LAN search and game packets)\n",
             port);
    lobby_host_start();
    return true;
}

static void host_stop(uint32_t reason) {  // (caller: not holding L.mu)
    lobby_host_stop();
    __atomic_store_n(&gap_tx, 0, __ATOMIC_RELAXED);
    for (int i = 0; i < MAX_NODES; i++) __atomic_store_n(&gap_rx[i], 0, __ATOMIC_RELAXED);
    if (L.hosting) {
        L.hosting = false;
        pthread_join(L.host_th, NULL);
        hclose(L.listen_s);
        if (L.disc_s != BADSOCK) hclose(L.disc_s);
        L.listen_s = L.disc_s = BADSOCK;
    }
    for (int i = 1; i < MAX_NODES; i++) {
        Link *l = &L.nodes[i];
        if (l->alive) link_send(l, F_DESTROY, &reason, 4, NULL, 0);
        link_close(l);
    }
    for (int i = 1; i < MAX_NODES; i++)  // (their threads see the closed sockets and end)
        for (int t = 0; t < 200 && L.nodes[i].has_thread; t++) plat_sleep_until_ns(plat_now_ns() + 5000000);
}

// ---- station
static void *uplink_thread(void *arg) {
    (void)arg;
    static __thread uint8_t buf[MAX_FRAME];
    uint8_t type;
    int n, reason = DR_SIGNAL_LOST;
    while ((n = frame_recv(L.up.s, &type, buf)) >= 0) {
        if (type == F_PACKET && n >= (int)sizeof(VPacket)) {
            VPacket p;
            memcpy(&p, buf, sizeof p);
            link_received(0, &p, buf + sizeof p, (uint32_t)n - sizeof p);
        } else if (type == F_INFO && n >= NETINFO_SIZE && info_sane(buf)) {
            pthread_mutex_lock(&L.mu);
            memcpy(L.info, buf, NETINFO_SIZE);
            pthread_mutex_unlock(&L.mu);
            signal_change();
        } else if (type == F_DESTROY && n >= 4) {
            reason = (int)rd32(buf);
        } else if (type == F_AUX && n > 0) {
            emsync_aux_received(buf, (uint32_t)n);
            hpscale_aux_received(buf, (uint32_t)n);
            hitsync_aux_received(buf, (uint32_t)n);
            partsync_aux_received(buf, (uint32_t)n);
            friends_aux_received(buf, (uint32_t)n);
        }
    }
    L.uth_run = false;
    pthread_mutex_lock(&L.mu);
    bool lost = L.up.alive;  // (else: we disconnected ourselves)
    link_close(&L.up);
    if (lost && L.state == ST_STATION_CONNECTED) {
        L.state = ST_ERROR, L.reason = reason;
        LOG("[ldn] connection to the host ended (reason %d)\n", reason);
    }
    pthread_mutex_unlock(&L.mu);
    if (lost) { vsock_network_down(); signal_change(); }
    return NULL;
}

// The station's datagrams: hello (every 2 s once answered, else every 0.5 s) and the host's packets.
static void *station_udp_thread(void *arg) {
    (void)arg;
    static __thread uint8_t buf[sizeof(UHdr) + sizeof(VPacket) + UDP_MAX_PAYLOAD];
    hsock us = L.us;
    uint64_t next_hello = 0;
    hset_timeout(us, 250);
    while (L.uth_run) {
        uint64_t now = plat_now_ns();
        if (now >= next_hello) {
            udp_send(us, NULL, &L.up, U_HELLO, NULL, NULL, 0);
            next_hello = now + (L.up.udp_up ? 2000000000ull : 500000000ull);
        }
        int n = recv(us, (char *)buf, sizeof buf, 0);
        if (n < 0) { plat_sleep_until_ns(plat_now_ns() + 20000000); continue; }  // (timeout, or ICMP unreachable)
        UHdr h;
        if (n < (int)sizeof h || memcmp(buf, UDP_MAGIC, 4)) continue;
        memcpy(&h, buf, sizeof h);
        if (h.token != L.up.token) continue;
        L.up.udp_rx_ns = plat_now_ns();
        if (h.kind == U_HELLO_ACK && !L.up.udp_up) {
            L.up.udp_up = true;
            LOG("[ldn] UDP to the host works: game packets go by UDP\n");
        } else if (h.kind == U_DATA && n >= (int)(sizeof h + sizeof(VPacket))) {
            VPacket p;
            memcpy(&p, buf + sizeof h, sizeof p);
            link_received(0, &p, buf + sizeof h + sizeof p, (uint32_t)n - sizeof h - sizeof p);
        }
        if (L.up.udp_up && plat_now_ns() - L.up.udp_rx_ns > UDP_SILENCE_NS) {
            L.up.udp_up = false;
            LOG("[ldn] nothing by UDP from the host for 15 s: game packets go by TCP\n");
        }
    }
    return NULL;
}

static void station_leave(void) {  // (caller: not holding L.mu)
    if (L.up.has_thread) {
        link_close(&L.up);
        pthread_join(L.up.th, NULL);
        L.up.has_thread = false;
    }
    if (L.us != BADSOCK) {
        L.uth_run = false;
        pthread_join(L.uth, NULL);
        hclose(L.us);
        L.us = BADSOCK;
    }
    L.up.udp_up = false;
    L.joined_code[0] = 0;
    __atomic_store_n(&gap_tx, 0, __ATOMIC_RELAXED), __atomic_store_n(&gap_rx[0], 0, __ATOMIC_RELAXED);
    vsock_network_down();
    friends_poke();
}

// Hosts to ask: ini Join (comma separated host[:port]) and this computer.
static int scan_addresses(struct sockaddr_in *out, int max) {
    int n = 0;
    char list[sizeof g_config.ldn_join];
    config_live_ldn_join(list, sizeof list);  // (as saved now: a Save in the settings menu counts from the next search)
    int port = config_live_ldn_port();
    for (char *t = strtok(list, ", ;"); t && n < max; t = strtok(NULL, ", ;")) {
        if (resolve_host(t, port, &out[n])) n++;
        else LOG("[ldn] Join address \"%s\" not found\n", t);
    }
    return n;
}

// Collects the networks of hosts that answer: by address (TCP) and by LAN broadcast (UDP).
static int discover(uint8_t (*infos)[NETINFO_SIZE], struct sockaddr_in *addrs, int max) {
    hnet_init();
    int n = 0;
    static __thread uint8_t buf[MAX_FRAME];
    struct sockaddr_in targets[8];
    int nt = scan_addresses(targets, 8);
    Hello h = make_hello(true, NULL, PROTO_MIN);  // (every host of 3 or 4 answers 3)
    for (int i = 0; i < nt && n < max; i++) {
        hsock s = connect_to(&targets[i], 1500);
        if (s == BADSOCK) continue;
        hset_timeout(s, 1500);
        uint8_t type;
        int k;
        if (frame_send(s, F_HELLO, &h, sizeof h, NULL, 0) && (k = frame_recv(s, &type, buf)) >= NETINFO_SIZE && type == F_INFO) {
            memcpy(infos[n], buf, NETINFO_SIZE);
            addrs[n++] = targets[i];
        }
        hclose(s);
    }
    hsock u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (u == BADSOCK) return n;
    int one = 1;
    setsockopt(u, SOL_SOCKET, SO_BROADCAST, (const char *)&one, sizeof one);
    uint8_t probe[8];
    memcpy(probe, PROTO_MAGIC, 4);
    wr16(probe + 4, PROTO_MIN);  // (hosts of 3 and of 4 answer it)
    wr16(probe + 6, 0);
    struct sockaddr_in to = {0};
    to.sin_family = AF_INET;
    to.sin_port = htons((uint16_t)config_live_ldn_port());
    to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    sendto(u, (const char *)probe, sizeof probe, 0, (struct sockaddr *)&to, sizeof to);
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sendto(u, (const char *)probe, sizeof probe, 0, (struct sockaddr *)&to, sizeof to);
    uint64_t end = plat_now_ns() + 400000000ull;
    for (uint64_t now; (now = plat_now_ns()) < end && n < max;) {
        fd_set r;
        FD_ZERO(&r);
        FD_SET(u, &r);
        uint64_t left = (end - now) / 1000;
        struct timeval tv = {(long)(left / 1000000), (long)(left % 1000000)};
        if (select((int)u + 1, &r, NULL, NULL, &tv) <= 0) break;
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int k = recvfrom(u, (char *)buf, MAX_FRAME, 0, (struct sockaddr *)&from, &fl);
        if (k < 8 + NETINFO_SIZE || memcmp(buf, PROTO_MAGIC, 4) || !link_version_ok(rd16(buf + 4))) continue;
        bool dup = false;
        for (int i = 0; i < n; i++) dup |= !memcmp(infos[i] + NI_BSSID, buf + 8 + NI_BSSID, 6);
        if (dup) continue;
        memcpy(infos[n], buf + 8, NETINFO_SIZE);
        from.sin_port = htons(rd16(buf + 6));
        addrs[n++] = from;
    }
    hclose(u);
    return n;
}

// ---- nn::ldn

HLE_FUNC("_ZN2nn3ldn10InitializeEv", ldn_initialize) { NTRACE();
    pthread_mutex_lock(&L.mu);
    if (!L.ev) L.ev = kernel_create_event_pair(&(uint32_t){0}, &L.ev_r);
    if (L.state == ST_NONE) {
        L.state = ST_INITIALIZED, L.reason = DR_NONE;
        rand_bytes(L.mac, 6);
        L.mac[0] = (uint8_t)((L.mac[0] & 0xFC) | 0x02);  // locally administered, unicast
    }
    pthread_mutex_unlock(&L.mu);
    char join[sizeof g_config.ldn_join];
    config_live_ldn_join(join, sizeof join);  // (as saved now, like the hosting and the search)
    ONCE("[ldn] local play over IP: host port %d, join %s (state event %x)\n", config_live_ldn_port(),
         join[0] ? join : "(LAN search only)", L.ev_r);
    RET(0);
}

static void to_initialized(void) {
    int st = L.state;
    if (st == ST_AP_CREATED || st == ST_ACCESS_POINT) host_stop(DR_DESTROYED_BY_USER);
    if (st == ST_STATION_CONNECTED || st == ST_STATION || st == ST_ERROR) station_leave();
    if (st == ST_AP_CREATED) vsock_network_down();
    L.own_ip = L.subnet = 0;
}

HLE_FUNC("_ZN2nn3ldn8FinalizeEv", ldn_finalize) { NTRACE();
    to_initialized();
    L.state = ST_NONE;
    (void)c;
}
HLE_FUNC("_ZN2nn3ldn8GetStateEv", ldn_get_state) { NTRACE(); RET(L.state); }
HLE_FUNC("_ZN2nn3ldn19GetDisconnectReasonEv", ldn_get_reason) { NTRACE(); RET(L.reason); }

// AttachStateChangeEvent(SystemEventType *): the event fires on every change of the state or the network
HLE_FUNC("_ZN2nn3ldn22AttachStateChangeEventEPNS_2os15SystemEventTypeE", ldn_attach_event) { NTRACE();
    if (!L.ev) L.ev = kernel_create_event_pair(&(uint32_t){0}, &L.ev_r);
    c->r[1] = L.ev_r;
    c->r[2] = 0;  // not managed: the handle stays ours
    c->r[3] = 1;  // auto clear
    guest_call(c, guest_sym("_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE"));
}

HLE_FUNC("_ZN2nn3ldn14GetNetworkInfoEPNS0_11NetworkInfoE", ldn_get_network_info) { NTRACE();
    if (!ldn_net_up()) { RET(R_INVALID_STATE); return; }
    pthread_mutex_lock(&L.mu);
    memcpy(ARGP(0), L.info, NETINFO_SIZE);
    pthread_mutex_unlock(&L.mu);
    RET(0);
}

HLE_FUNC("_ZN2nn3ldn14GetIpv4AddressEPNS0_11Ipv4AddressEPNS0_10SubnetMaskE", ldn_get_ipv4) { NTRACE();
    if (!ldn_net_up()) { RET(R_INVALID_STATE); return; }
    if (ARG(0)) ST32(ARG(0), L.own_ip);
    if (ARG(1)) ST32(ARG(1), 0xFFFFFF00u);
    RET(0);
}

HLE_FUNC("_ZN2nn3ldn20GetSecurityParameterEPNS0_17SecurityParameterE", ldn_get_sec_param) { NTRACE();
    if (!ldn_net_up()) { RET(R_INVALID_STATE); return; }
    memcpy(ARGP(0), L.info + NI_SEC_PARAM, 0x10);
    memcpy((uint8_t *)ARGP(0) + 0x10, L.info + NI_SESSION_ID, 0x10);
    RET(0);
}

HLE_FUNC("_ZN2nn3ldn16GetNetworkConfigEPNS0_13NetworkConfigE", ldn_get_net_config) { NTRACE();
    if (!ldn_net_up()) { RET(R_INVALID_STATE); return; }
    uint8_t *o = ARGP(0);
    memset(o, 0, 0x20);
    memcpy(o, L.info, 0x10);  // IntentId
    wr16(o + 0x10, rd16(L.info + NI_CHANNEL));
    o[0x12] = L.info[NI_NODE_MAX];
    wr16(o + 0x14, L.lcv);
    RET(0);
}

// ---- access point (host)
HLE_FUNC("_ZN2nn3ldn15OpenAccessPointEv", ldn_open_ap) { NTRACE();
    if (L.state != ST_INITIALIZED) { RET(R_INVALID_STATE); return; }
    L.state = ST_ACCESS_POINT;
    signal_change();
    RET(0);
}
HLE_FUNC("_ZN2nn3ldn16CloseAccessPointEv", ldn_close_ap) { NTRACE();
    if (L.state != ST_ACCESS_POINT && L.state != ST_AP_CREATED) { RET(R_INVALID_STATE); return; }
    to_initialized();
    L.state = ST_INITIALIZED;
    signal_change();
    RET(0);
}

static uint32_t create_network(const uint8_t *cfg, const uint8_t *sec, const uint8_t *sec_param, const uint8_t *user) {
    if (L.state != ST_ACCESS_POINT) return R_INVALID_STATE;
    pthread_mutex_lock(&L.mu);
    memset(L.info, 0, NETINFO_SIZE);
    memcpy(L.info, cfg, 0x10);  // IntentId
    if (sec_param) {
        memcpy(L.info + NI_SEC_PARAM, sec_param, 0x10);
        memcpy(L.info + NI_SESSION_ID, sec_param + 0x10, 0x10);
    } else {
        rand_bytes(L.info + NI_SEC_PARAM, 0x10);
        rand_bytes(L.info + NI_SESSION_ID, 0x10);
    }
    memcpy(L.info + NI_BSSID, L.mac, 6);
    char ssid[33];
    snprintf(ssid, sizeof ssid, "MHGURecomp%08x%08x", arc4random(), arc4random());
    L.info[NI_SSID] = (uint8_t)strlen(ssid);
    memcpy(L.info + NI_SSID + 1, ssid, strlen(ssid));
    uint16_t ch = rd16(cfg + 0x10);
    wr16(L.info + NI_CHANNEL, ch ? ch : 6);
    L.info[NI_LINK_LEVEL] = 3;
    L.info[NI_NETWORK_TYPE] = 2;  // ldn
    wr16(L.info + NI_SEC_MODE, rd16(sec));
    L.info[NI_ACCEPT_POLICY] = (uint8_t)L.accept_policy;
    uint8_t max = cfg[0x12];
    L.info[NI_NODE_MAX] = max >= 1 && max <= MAX_NODES ? max : MAX_NODES;
    L.info[NI_NODE_COUNT] = 1;
    L.lcv = rd16(cfg + 0x14);
    L.subnet = 0xA9FE0000u | (uint32_t)(1 + arc4random() % 254) << 8;  // 169.254.x.0/24
    L.own_ip = L.subnet | 1;
    uint8_t *nd = node_at(L.info, 0);
    wr32(nd + NODE_IP, L.own_ip);
    memcpy(nd + NODE_MAC, L.mac, 6);
    nd[NODE_ID] = 0;
    nd[NODE_CONNECTED] = 1;
    memcpy(nd + NODE_NAME, user, 0x20);
    wr16(nd + NODE_LCV, L.lcv);
    wr16(L.info + NI_ADV_SIZE, (uint16_t)L.adv_size);
    memcpy(L.info + NI_ADV, L.adv, L.adv_size);
    uint64_t auth = ((uint64_t)arc4random() << 32) | arc4random();
    memcpy(L.info + NI_AUTH_ID, &auth, 8);
    for (int i = 0; i < MAX_NODES; i++) link_reset(&L.nodes[i]);
    code_new(L.code);  // (kept for the network's life: a code shared goes on working when the hub lists again)
    L.code_listed = false;
    pthread_mutex_unlock(&L.mu);
    host_start();
    L.state = ST_AP_CREATED;
    LOG("[ldn] network created: %s, up to %d players, version %u\n", ipstr(L.own_ip), L.info[NI_NODE_MAX], L.lcv);
    signal_change();
    return 0;
}

// CreateNetwork(const NetworkConfig &, const SecurityConfig &, const UserConfig &)
HLE_FUNC("_ZN2nn3ldn13CreateNetworkERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_10UserConfigE", ldn_create) { NTRACE();
    RET(create_network(ARGP(0), ARGP(1), NULL, ARGP(2)));
}
// CreateNetworkPrivate(config, security, SecurityParameter, user, address entry count, const AddressEntry *)
HLE_FUNC("_ZN2nn3ldn20CreateNetworkPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiPKNS0_12AddressEntryE",
         ldn_create_private) {
    RET(create_network(ARGP(0), ARGP(1), ARGP(2), ARGP(3)));
}

HLE_FUNC("_ZN2nn3ldn14DestroyNetworkEv", ldn_destroy) { NTRACE();
    if (L.state != ST_AP_CREATED) { RET(R_INVALID_STATE); return; }
    host_stop(DR_DESTROYED_BY_USER);
    vsock_network_down();
    L.state = ST_ACCESS_POINT;
    L.own_ip = L.subnet = 0;
    LOG("[ldn] network destroyed\n");
    signal_change();
    RET(0);
}

HLE_FUNC("_ZN2nn3ldn16SetAdvertiseDataEPKvj", ldn_set_advertise) { NTRACE();
    uint32_t n = ARG(1) < ADV_MAX ? ARG(1) : ADV_MAX;
    pthread_mutex_lock(&L.mu);
    memcpy(L.adv, ARGP(0), n);
    L.adv_size = n;
    if (L.state == ST_AP_CREATED) {
        wr16(L.info + NI_ADV_SIZE, (uint16_t)n);
        memset(L.info + NI_ADV, 0, ADV_MAX);
        memcpy(L.info + NI_ADV, L.adv, n);
        push_info_locked(0);
    }
    pthread_mutex_unlock(&L.mu);
    RET(0);
}

HLE_FUNC("_ZN2nn3ldn22SetStationAcceptPolicyENS0_12AcceptPolicyE", ldn_set_accept) { NTRACE();
    pthread_mutex_lock(&L.mu);
    L.accept_policy = (int)ARG(0);
    if (L.state == ST_AP_CREATED) { L.info[NI_ACCEPT_POLICY] = (uint8_t)ARG(0); push_info_locked(0); }
    pthread_mutex_unlock(&L.mu);
    RET(0);
}

// Reject(Ipv4Address): the host sends a player away
HLE_FUNC("_ZN2nn3ldn6RejectENS0_11Ipv4AddressE", ldn_reject) { NTRACE();
    uint32_t r = DR_REJECTED;
    for (int i = 1; i < MAX_NODES; i++)
        if (L.nodes[i].alive && L.nodes[i].ip == ARG(0)) {
            link_send(&L.nodes[i], F_DESTROY, &r, 4, NULL, 0);
            link_close(&L.nodes[i]);
        }
    RET(0);
}

// ---- station (joining)
HLE_FUNC("_ZN2nn3ldn11OpenStationEv", ldn_open_station) { NTRACE();
    if (L.state != ST_INITIALIZED) { RET(R_INVALID_STATE); return; }
    L.state = ST_STATION;
    signal_change();
    RET(0);
}
HLE_FUNC("_ZN2nn3ldn12CloseStationEv", ldn_close_station) { NTRACE();
    if (L.state != ST_STATION && L.state != ST_STATION_CONNECTED && L.state != ST_ERROR) { RET(R_INVALID_STATE); return; }
    to_initialized();
    L.state = ST_INITIALIZED;
    signal_change();
    RET(0);
}

static bool filter_ok(const uint8_t *info, const uint8_t *f) {
    uint32_t flags = rd32(f + 0x5C);
    if ((flags & SF_LOCAL_COMM_ID) && memcmp(info + NI_LOCAL_COMM_ID, f, 8)) return false;
    if ((flags & SF_SCENE_ID) && rd16(info + NI_SCENE_ID) != rd16(f + 0x0A)) return false;
    if ((flags & SF_SESSION_ID) && memcmp(info + NI_SESSION_ID, f + 0x10, 0x10)) return false;
    if ((flags & SF_BSSID) && memcmp(info + NI_BSSID, f + 0x24, 6)) return false;
    return true;
}

// Scan(NetworkInfo *out, int *count, int max, const ScanFilter &, int channel)
HLE_FUNC("_ZN2nn3ldn4ScanEPNS0_11NetworkInfoEPiiRKNS0_10ScanFilterEi", ldn_scan) { NTRACE();
    uint32_t out = ARG(0), pcount = ARG(1);
    int max = (int)ARG(2);
    const uint8_t *filter = ARGP(3);
    if (L.state != ST_STATION && L.state != ST_ACCESS_POINT) { RET(R_INVALID_STATE); return; }
    static uint8_t infos[MAX_FOUND][NETINFO_SIZE];
    struct sockaddr_in addrs[MAX_FOUND];
    uint64_t hubs[MAX_FOUND] = {0};
    uint16_t vers[MAX_FOUND];
    static char codes[MAX_FOUND][CODE_LEN + 1];
    for (int i = 0; i < MAX_FOUND; i++) vers[i] = PROTO_MIN, codes[i][0] = 0;  // (LAN / address hosts: 3 takes them all)
    hnet_init();  // (before the thread's first socket call)
    ScanList *list = scan_list_start();
    int n = 0, k = 0;
    // a hub found by its code (Join by code) comes first, so the player sees it at the top of Join Hub
    pthread_mutex_lock(&invite_mu);
    if (invite.state == LDN_INVITE_READY && plat_now_ns() - invite.at <= INVITE_KEEP_NS) {
        memcpy(infos[0], invite.info, NETINFO_SIZE);
        addrs[0] = invite.addr, hubs[0] = invite.hub, vers[0] = invite.ver;
        snprintf(codes[0], sizeof codes[0], "%s", invite.code);
        n = 1;
    }
    pthread_mutex_unlock(&invite_mu);
    int lan = discover(infos + n, addrs + n, 16), invited = n;
    for (int i = invited; i < invited + lan; i++) {  // (the invited hub found on the LAN too: once, the invite's way)
        if (invited && !memcmp(infos[i] + NI_BSSID, infos[0] + NI_BSSID, 6)) continue;
        if (i != n) memcpy(infos[n], infos[i], NETINFO_SIZE), addrs[n] = addrs[i];
        n++;
    }
    const LobbyList *online = list && scan_list_wait(list) ? &list->r : NULL;
    int listed = online && online->state == HUB_ONLINE ? online->n : 0;
    if (online) {  // the server's hubs after the LAN's (a hub found both ways is joined directly)
        hub_report(NOTE_SEARCH, online->server, online->state, online->ms, online->state == HUB_ONLINE ? listed : -1);
        for (int j = 0; j < listed && n < MAX_FOUND; j++) {
            bool dup = false;
            for (int i = 0; i < n; i++) dup |= !memcmp(infos[i] + NI_BSSID, online->infos[j] + NI_BSSID, 6);
            if (dup) continue;
            memcpy(infos[n], online->infos[j], NETINFO_SIZE);
            addrs[n] = online->addr;
            vers[n] = online->vers[j];
            snprintf(codes[n], sizeof codes[n], "%s", online->codes[j]);
            hubs[n++] = online->ids[j];
        }
    } else if (list) {
        hub_report(NOTE_SEARCH, list->r.server, HUB_NO_ANSWER, SCAN_LIST_WAIT_MS, -1);
    }
    if (list) scan_list_release(list);
    nfound = 0;
    for (int i = 0; i < n; i++) {
        if (!info_sane(infos[i]) || !filter_ok(infos[i], filter)) continue;
        memcpy(found[nfound].bssid, infos[i] + NI_BSSID, 6);
        memcpy(found[nfound].session, infos[i] + NI_SESSION_ID, 16);
        found[nfound].hub = hubs[i];
        found[nfound].ver = vers[i];
        snprintf(found[nfound].code, sizeof found[nfound].code, "%s", codes[i]);
        found[nfound++].addr = addrs[i];
        if (k < max) memcpy((uint8_t *)G2H(out) + (size_t)k++ * NETINFO_SIZE, infos[i], NETINFO_SIZE);
    }
    if (pcount) ST32(pcount, k);
    static int last = -1, last_online = -1, last_max = -1;
    if (nfound != last || listed != last_online || max != last_max) {
        LOG("[ldn] scan: %d network(s) found (%d listed on the hub server), %d given to the game (room for %d)\n",
            nfound, listed, k, max);
        last = nfound, last_online = listed, last_max = max;
    }
    RET(0);
}

static uint32_t connect_network(const uint8_t *info, const uint8_t *user, uint16_t lcv) {
    if (L.state != ST_STATION) return R_INVALID_STATE;
    int i = 0;
    while (i < nfound && memcmp(found[i].bssid, info + NI_BSSID, 6)) i++;
    if (i == nfound) return R_CONNECT_NOT_FOUND;
    hsock s;
    uint32_t pair = 0;
    uint64_t secret = 0;
    if (found[i].hub) {
        uint32_t r = lobby_join(&found[i].addr, found[i].hub, found[i].code, &s, &pair, &secret);
        if (r) return r;
    } else if ((s = connect_to(&found[i].addr, 3000)) == BADSOCK) {
        LOG("[ldn] can't reach the host at %s\n", inet_ntoa(found[i].addr.sin_addr));
        return R_CONNECT_TIMEOUT;
    }
    L.lcv = lcv;
    Hello h = make_hello(false, user, found[i].ver ? found[i].ver : PROTO_MIN);
    static uint8_t buf[MAX_FRAME];
    uint8_t type;
    int n;
    hset_timeout(s, 5000);
    if (!frame_send(s, F_HELLO, &h, sizeof h, NULL, 0) || (n = frame_recv(s, &type, buf)) < 4) {
        hclose(s);
        return R_CONNECT_TIMEOUT;
    }
    if (type == F_REFUSE) {
        hclose(s);
        uint32_t r = rd32(buf);
        LOG("[ldn] the host refused (result %#x)\n", r);
        return (r & 0x1FF) == 203 ? r : R_CONNECT_REJECTED;  // (an nn::ldn result only)
    }
    int node = buf[0];
    if (type != F_WELCOME || n < 8 + NETINFO_SIZE || node < 1 || node >= MAX_NODES || !info_sane(buf + 8) ||
        !node_at(buf + 8, node)[NODE_CONNECTED]) {
        hclose(s);
        return R_CONNECT_FAILURE;
    }
    hset_timeout(s, 0);
    pthread_mutex_lock(&L.mu);
    memcpy(L.info, buf + 8, NETINFO_SIZE);
    L.own_ip = rd32(node_at(L.info, node) + NODE_IP);
    L.subnet = L.own_ip & 0xFFFFFF00u;
    L.up.s = s, L.up.alive = true, L.up.ip = L.subnet | 1;
    L.up.token = rd32(buf + 4), L.up.udp_up = false, L.up.udp_rx_ns = 0;
    L.up.relay_pair = pair, L.up.relay_secret = secret;
    snprintf(L.joined_code, sizeof L.joined_code, "%s", pair ? found[i].code : "");
    L.state = ST_STATION_CONNECTED, L.reason = DR_NONE;
    pthread_mutex_unlock(&L.mu);
    L.up.has_thread = pthread_create(&L.up.th, NULL, uplink_thread, NULL) == 0;
    // UDP to the same address and port as the TCP connection (the host's hello answers tell whether it gets through)
    L.us = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (L.us != BADSOCK && !connect(L.us, (const struct sockaddr *)&found[i].addr, sizeof found[i].addr)) {
        L.uth_run = true;
        if (pthread_create(&L.uth, NULL, station_udp_thread, NULL)) { hclose(L.us); L.us = BADSOCK; }
    } else if (L.us != BADSOCK) {
        hclose(L.us);
        L.us = BADSOCK;
    }
    if (pair) LOG("[ldn] joined a hub through the hub server as %s (node %d)\n", ipstr(L.own_ip), node);
    else LOG("[ldn] joined %s's network as %s (node %d)\n", inet_ntoa(found[i].addr.sin_addr), ipstr(L.own_ip), node);
    if (found[i].hub) {  // (the invite is used: the hub stops coming first)
        pthread_mutex_lock(&invite_mu);
        if (invite.state == LDN_INVITE_READY && invite.hub == found[i].hub) invite.state = LDN_INVITE_NONE;
        pthread_mutex_unlock(&invite_mu);
    }
    friends_poke();
    signal_change();
    return 0;
}

// Connect(const NetworkInfo &, const SecurityConfig &, const UserConfig &, int version, ConnectOption)
HLE_FUNC("_ZN2nn3ldn7ConnectERKNS0_11NetworkInfoERKNS0_14SecurityConfigERKNS0_10UserConfigEiNS0_13ConnectOptionE", ldn_connect) { NTRACE();
    RET(connect_network(ARGP(0), ARGP(2), (uint16_t)ARG(3)));
}
HLE_FUNC("_ZN2nn3ldn7ConnectERKNS0_11NetworkInfoERKNS0_14SecurityConfigERKNS0_10UserConfigEi", ldn_connect2) { NTRACE();
    RET(connect_network(ARGP(0), ARGP(2), (uint16_t)ARG(3)));
}
// ConnectPrivate(config, security, SecurityParameter, user, int version, ConnectOption): a network known by its
// session id (from the scan list)
static uint32_t connect_private(Cpu *c) {
    const uint8_t *session = (const uint8_t *)ARGP(2) + 0x10;
    for (int i = 0; i < nfound; i++)
        if (!memcmp(found[i].session, session, 0x10)) {
            uint8_t info[NETINFO_SIZE] = {0};
            memcpy(info + NI_BSSID, found[i].bssid, 6);
            return connect_network(info, ARGP(3), (uint16_t)STK(0));
        }
    LOG("[ldn] ConnectPrivate: no scanned network has that session\n");
    return R_CONNECT_NOT_FOUND;
}
HLE_FUNC("_ZN2nn3ldn14ConnectPrivateERKNS0_13NetworkConfigERKNS0_14SecurityConfigERKNS0_17SecurityParameterERKNS0_10UserConfigEiNS0_13ConnectOptionE",
         ldn_connect_private) {
    RET(connect_private(c));
}

HLE_FUNC("_ZN2nn3ldn10DisconnectEv", ldn_disconnect) { NTRACE();
    if (L.state != ST_STATION_CONNECTED && L.state != ST_ERROR) { RET(R_INVALID_STATE); return; }
    if (L.state == ST_STATION_CONNECTED)
        LOG("[ldn] the game ended its connection to the host: its last game packet sent %.1f s ago, received %.1f s ago\n",
            gap_since(&gap_tx), gap_since(&gap_rx[0]));
    station_leave();    L.state = ST_STATION, L.reason = DR_BY_USER;
    L.own_ip = L.subnet = 0;
    signal_change();
    RET(0);
}

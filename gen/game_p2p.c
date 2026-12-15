#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "config.h"
#include "game_p2p.h"

// One UDP mapping carries RPCN registration, SIGN v3 and virtual datagram ports.
// IP addresses stay in network order. Ports are host order except in sockaddr_in.
enum { PORT = 3658, MAX_PEERS = 64, FD_BASE = 16, CHANNELS = 16,
       PING = 0, PONG, CONNECT_PEER, ACK, CONFIRM, FINISH, FINISH_ACK };
typedef struct {
    PeerInfo info;
    uint16_t id;
    uint64_t last_rx, next_tx, challenges[8];
    unsigned sequence;
    uint32_t error;
    int changed;
} Peer;
typedef struct Packet {
    struct Packet* next;
    struct sockaddr_in from;
    uint16_t source, length;
    uint8_t bytes[];
} Packet;
typedef struct {
    int open, nonblocking;
    uint16_t vport;
    unsigned count;
    Packet *head, *tail;
} Channel;
static SRWLOCK guard = SRWLOCK_INIT;
static SOCKET udp = INVALID_SOCKET;
static struct sockaddr_in server;
static uint8_t registration[13];
static uint64_t next_registration;
static int registered;
static char self[17];
static Peer peers[MAX_PEERS];
static Channel channels[CHANNELS];
static uint8_t buffer[65536];

static void pop(Channel* c)
{
    Packet* p = c->head;
    c->head = p->next;
    if (!c->head) c->tail = NULL;
    c->count--;
    free(p);
}

static struct sockaddr_in endpoint(uint32_t ip, uint16_t port)
{
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = ip;
    a.sin_port = htons(port);
    return a;
}

static void transmit(const void* data, int size, struct sockaddr_in to)
{
    sendto(udp, data, size, 0, (const struct sockaddr*)&to, sizeof(to));
}

static uint64_t micros(void)
{
    LARGE_INTEGER now, hz;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&hz);
    return now.QuadPart / hz.QuadPart * 1000000 +
           now.QuadPart % hz.QuadPart * 1000000 / hz.QuadPart;
}

// Explicit wire offsets avoid compiler padding and unaligned uint64_t loads.
static void signal_peer(Peer* p, uint32_t cmd, uint64_t sent, uint64_t received)
{
    uint8_t msg[3 + 72] = {0, 0, 1, 'S','I','G','N', 3};
    memcpy(msg + 11, &sent, 8);
    memcpy(msg + 19, &received, 8);
    memcpy(msg + 27, &cmd, 4);
    memcpy(msg + 31, &p->info.ip, 4);
    memcpy(msg + 35, &p->info.port, 2);
    memcpy(msg + 37, self, sizeof(self));
    transmit(msg, sizeof(msg), endpoint(p->info.ip, p->info.port));
}

static void reset_room(void)
{
    for (unsigned i = 0; i < MAX_PEERS; i++)
        if (peers[i].info.status) signal_peer(&peers[i], FINISH, 0, 0);
    memset(peers, 0, sizeof(peers));
    for (unsigned i = 0; i < CHANNELS; i++)
        while (channels[i].head) pop(&channels[i]);
}

void p2p_reset(void)
{
    AcquireSRWLockExclusive(&guard);
    reset_room();
    ReleaseSRWLockExclusive(&guard);
}

void p2p_stop(void)
{
    AcquireSRWLockExclusive(&guard);
    reset_room();
    memset(channels, 0, sizeof(channels));
    if (udp != INVALID_SOCKET) closesocket(udp);
    udp = INVALID_SOCKET;
    ReleaseSRWLockExclusive(&guard);
}

static void tick(void);

void p2p_start(uintptr_t tcp, uint64_t user, const char* npid)
{
    struct sockaddr_in local;
    int n = sizeof(local);
    u_long nonblock = 1;
    const char* bind_ip = config_get("RPCN", "BindAddress");
    AcquireSRWLockExclusive(&guard);
    if (getpeername(tcp, (struct sockaddr*)&server, &n) || server.sin_family != AF_INET ||
        getsockname(tcp, (struct sockaddr*)&local, &n) ||
        (bind_ip && inet_pton(AF_INET, bind_ip, &local.sin_addr) != 1)) {
        fprintf(stderr, "[P2P] No valid IPv4 interface.\n");
        goto done;
    }
    server.sin_port = htons(3657);
    local.sin_port = htons(PORT);
    udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (udp == INVALID_SOCKET || bind(udp, (struct sockaddr*)&local, sizeof(local)) ||
        ioctlsocket(udp, FIONBIO, &nonblock)) {
        fprintf(stderr, "[P2P] Cannot open UDP 3658 (WSA %d).\n", WSAGetLastError());
        if (udp != INVALID_SOCKET) closesocket(udp);
        udp = INVALID_SOCKET;
        goto done;
    }
    strcpy_s(self, sizeof(self), npid);
    registration[0] = 1;
    memcpy(registration + 1, &user, 8);
    memcpy(registration + 9, &local.sin_addr, 4);
    next_registration = registered = 0;
    tick();
done:
    ReleaseSRWLockExclusive(&guard);
}

static Peer* find_peer(uint16_t id)
{
    for (unsigned i = 0; i < MAX_PEERS; i++)
        if (peers[i].id == id) return &peers[i];
    return NULL;
}

void p2p_join(uint16_t id, const char* npid, const uint8_t ip[4], uint16_t port)
{
    if (!id || !port || !ip[0] || ip[0] >= 224 || !npid[0]) return;
    AcquireSRWLockExclusive(&guard);
    Peer* p = find_peer(id);
    if (!p) p = find_peer(0);
    if (!p) {
        for (unsigned i = 0; i < MAX_PEERS; i++)
            if (!peers[i].info.status) { p = &peers[i]; break; }
    }
    if (p && udp != INVALID_SOCKET && _stricmp(npid, self)) {
        *p = (Peer){.id = id, .last_rx = GetTickCount64()};
        p->info.status = 1;
        p->info.port = port;
        memcpy(&p->info.ip, ip, 4);
        memcpy(p->info.npid, npid, 17);
        tick();
    }
    ReleaseSRWLockExclusive(&guard);
}

void p2p_leave(uint16_t id)
{
    AcquireSRWLockExclusive(&guard);
    Peer* p = find_peer(id);
    if (p && p->info.status) {
        p->info.status = 0;
        p->error = 0x8002a810;
        p->changed = 1;
    }
    ReleaseSRWLockExclusive(&guard);
}

int p2p_info(uint16_t id, PeerInfo* info)
{
    AcquireSRWLockShared(&guard);
    Peer* p = id ? find_peer(id) : NULL;
    if (p) *info = p->info;
    ReleaseSRWLockShared(&guard);
    return p != NULL;
}

int p2p_event(uint16_t* member, uint32_t* error)
{
    int result = 0;
    AcquireSRWLockExclusive(&guard);
    tick();
    for (unsigned i = 0; i < MAX_PEERS; i++) {
        Peer* p = &peers[i];
        if (!p->changed) continue;
        p->changed = 0;
        *member = p->id;
        *error = p->error;
        result = p->info.status == 2 ? 0x5102 : 0x5101;
        if (!p->info.status) *p = (Peer){0};
        break;
    }
    ReleaseSRWLockExclusive(&guard);
    return result;
}

static void disconnected(Peer* p, uint32_t error)
{
    p->info.status = 0;
    p->error = error;
    p->changed = 1;
}

static void receive_signal(Peer* p, uint64_t now)
{
    uint64_t sent, received, stamp = micros();
    uint32_t cmd;
    memcpy(&sent, buffer + 11, 8);
    memcpy(&received, buffer + 19, 8);
    memcpy(&cmd, buffer + 27, 4);
    switch (cmd) {
    case CONNECT_PEER:
        signal_peer(p, ACK, sent, stamp);
        break;
    case ACK:
    case PONG:
        if (!sent || stamp < sent) return;
        unsigned i = 0;
        while (i < 8 && p->challenges[i] != sent) i++;
        if (i == 8) return;
        p->challenges[i] = 0;
        p->info.rtt = (uint32_t)(stamp - sent);
        if (cmd == ACK) {
            signal_peer(p, CONFIRM, 0, received);
            memcpy(&p->info.mapped_ip, buffer + 31, 4);
            memcpy(&p->info.mapped_port, buffer + 35, 2);
            if (p->info.status == 1) {
                p->info.status = 2;
                p->changed = 1;
                p->next_tx = now + 500;
            }
        }
        break;
    case PING: signal_peer(p, PONG, sent, 0); break;
    case CONFIRM: break;
    case FINISH:
        signal_peer(p, FINISH_ACK, 0, 0);
        disconnected(p, 0x8002a810);
        break;
    default: return;
    }
    p->last_rx = now;
}

static Channel* bound(uint16_t vport)
{
    for (unsigned i = 0; i < CHANNELS; i++)
        if (channels[i].open && channels[i].vport == vport) return &channels[i];
    return NULL;
}

static void incoming(int len, struct sockaddr_in from, uint64_t now)
{
    if (len < 3) return;
    uint16_t dst, src;
    memcpy(&dst, buffer, 2);
    if (!dst && !buffer[2] && len == 9 && from.sin_addr.s_addr == server.sin_addr.s_addr &&
        from.sin_port == server.sin_port) {
        if (!registered) fprintf(stderr, "[P2P] RPCN UDP mapping confirmed.\n");
        registered = 1;
        next_registration = now + 5000;
        return;
    }
    for (unsigned i = 0; i < MAX_PEERS; i++) {
        Peer* p = &peers[i];
        if (!p->info.status || from.sin_addr.s_addr != p->info.ip ||
            ntohs(from.sin_port) != p->info.port) continue;
        if (!dst) {
            if (len == 75 && buffer[2] == 1 && !memcmp(buffer + 3, "SIGN\3\0\0\0", 8) &&
                !memcmp(buffer + 37, p->info.npid, 17)) receive_signal(p, now);
            return;
        }
        if (p->info.status != 2 || len < 6 || buffer[4] != 1 || buffer[5]) return;
        Channel* c = bound(dst);
        memcpy(&src, buffer + 2, 2);
        if (!c || !src || c->count >= 64) return;
        Packet* data = malloc(sizeof(Packet) + len - 6);
        if (!data) return;
        *data = (Packet){.from = from, .source = src, .length = (uint16_t)(len - 6)};
        memcpy(data->bytes, buffer + 6, len - 6);
        if (c->tail) c->tail->next = data;
        else c->head = data;
        c->tail = data;
        c->count++;
        return;
    }
}

static void tick(void)
{
    if (udp == INVALID_SOCKET) return;
    uint64_t now = GetTickCount64();
    for (int i = 0; i < 128; i++) {
        struct sockaddr_in from;
        int n = sizeof(from);
        int len = recvfrom(udp, (char*)buffer, sizeof(buffer), 0, (struct sockaddr*)&from, &n);
        if (len < 0) break;
        incoming(len, from, now);
    }
    if (now >= next_registration) {
        transmit(registration, sizeof(registration), server);
        next_registration = now + 500;
    }
    for (unsigned i = 0; i < MAX_PEERS; i++) {
        Peer* p = &peers[i];
        if (!p->info.status) continue;
        if (now - p->last_rx >= 15000) disconnected(p, 0x8002a811);
        else if (now >= p->next_tx) {
            uint64_t challenge = micros();
            p->challenges[p->sequence++ % 8] = challenge;
            signal_peer(p, p->info.status == 1 ? CONNECT_PEER : PING, challenge, 0);
            p->next_tx = now + (p->info.status == 1 ? 200 : 500);
        }
    }
}

void p2p_tick(void)
{
    AcquireSRWLockExclusive(&guard);
    tick();
    ReleaseSRWLockExclusive(&guard);
}

#define ARG(n) ((uint32_t)ctx->r[n])
#define VALID(a,n) ((a) && (uint64_t)(a) + (n) <= size)
#define IS(x) (!strcmp(name, x))

static void write_address(uint8_t* b, uint32_t at, struct sockaddr_in addr, uint16_t vport)
{
    memset(b + at, 0, 16);
    b[at] = 16;
    b[at + 1] = 2;
    memcpy(b + at + 2, &addr.sin_port, 2);
    memcpy(b + at + 4, &addr.sin_addr, 4);
    PPU_STH(b, at + 8, vport);
}

static int select_ports(PPUContext* ctx, uint8_t* b, uint64_t size)
{
    uint32_t nfds = ARG(3), timeout = ARG(7);
    if (nfds > 1024 || (timeout && !VALID(timeout, 16))) return -22;
    unsigned bytes = ((nfds + 31) / 32) * 4;
    for (int k = 4; k <= 6; k++) if (ARG(k) && !VALID(ARG(k), bytes)) return -14;
    uint64_t start = GetTickCount64(), wait = UINT64_MAX;
    if (timeout) {
        uint64_t sec = PPU_LD(b, timeout), us = PPU_LD(b, timeout + 8);
        if (sec > UINT32_MAX || us >= 1000000) return -22;
        wait = sec * 1000 + (us + 999) / 1000;
    }
    for (;;) {
        uint32_t ready[3] = {0};
        int count = 0;
        tick();
        for (unsigned i = FD_BASE; i < nfds && i < FD_BASE + CHANNELS; i++) {
            Channel* c = &channels[i - FD_BASE];
            uint32_t bit = 1u << i;
            for (int j = 0; j < 3; j++) {
                uint32_t set = ARG(4 + j);
                if (!set || !(PPU_LW(b, set) & bit)) continue;
                if (!c->open) return -9;
                if (j == 1 || (j == 0 && c->head)) { ready[j] |= bit; count++; }
            }
        }
        if (count || GetTickCount64() - start >= wait || udp == INVALID_SOCKET) {
            for (int j = 0; j < 3; j++) {
                uint32_t set = ARG(4 + j);
                if (!set || !bytes) continue;
                memset(b + set, 0, bytes);
                PPU_STW(b, set, ready[j]);
            }
            return count;
        }
        ReleaseSRWLockExclusive(&guard);
        Sleep(1);
        AcquireSRWLockExclusive(&guard);
    }
}

static int socket_call(const char* name, PPUContext* ctx, uint8_t* b, uint64_t size)
{
    uint32_t fd = ARG(3), addr = ARG(4), len = ARG(5);
    if (IS("socket")) {
        if (fd != 2 || addr != 6) return -43;
        for (int i = 0; i < CHANNELS; i++) {
            if (channels[i].open) continue;
            channels[i] = (Channel){.open = 1};
            return FD_BASE + i;
        }
        return -24;
    }
    if (IS("socketselect")) return select_ports(ctx, b, size);
    if (fd < FD_BASE || fd >= FD_BASE + CHANNELS) return -9;
    Channel* c = &channels[fd - FD_BASE];
    if (!c->open) return -9;
    if (IS("socketclose")) {
        while (c->head) pop(c);
        *c = (Channel){0};
        return 0;
    }
    if (IS("bind")) {
        if (len < 16 || !VALID(addr, 16) || c->vport) return -22;
        uint16_t port = PPU_LH(b, addr + 2), vport = PPU_LH(b, addr + 8);
        if (port && port != PORT) return -49;
        if (!vport) for (vport = 30000; bound(vport); vport++) {}
        if (bound(vport)) return -48;
        c->vport = vport;
        return 0;
    }
    if (IS("getsockname")) {
        if (!VALID(addr, 16) || !VALID(len, 4) || PPU_LW(b, len) < 16) return -22;
        write_address(b, addr, endpoint(0, PORT), c->vport);
        PPU_STW(b, len, 16);
        return 0;
    }
    if (IS("setsockopt") || IS("getsockopt")) {
        if (addr != 0xffff || !VALID(ARG(6), 4)) return -22;
        if (IS("setsockopt")) {
            if (ARG(7) < 4) return -22;
            if (len == 0x1100) c->nonblocking = !!PPU_LW(b, ARG(6));
            else if (len != 4 && len != 0x200 && len != 0x1001 && len != 0x1002) return -42;
        } else {
            if (!VALID(ARG(7), 4) || PPU_LW(b, ARG(7)) < 4) return -22;
            if (len != 0x1100 && len != 0x1007 && len != 0x1008) return -42;
            PPU_STW(b, ARG(6), len == 0x1100 ? c->nonblocking : len == 0x1008 ? 6 : 0);
            PPU_STW(b, ARG(7), 4);
        }
        return 0;
    }
    if (!VALID(addr, len) || !c->vport || udp == INVALID_SOCKET) return -22;
    uint32_t remote = ARG(7), alen = ARG(8);
    if (IS("sendto")) {
        if (len > 65501) return -40;
        if (alen < 16 || !VALID(remote, 16)) return -22;
        uint16_t dst = PPU_LH(b, remote + 8), port = PPU_LH(b, remote + 2);
        uint32_t ip;
        memcpy(&ip, b + remote + 4, 4);
        if (!dst) return -22;
        for (unsigned i = 0; i < MAX_PEERS; i++) {
            PeerInfo* p = &peers[i].info;
            if (p->status != 2 || p->ip != ip || p->port != port) continue;
            struct sockaddr_in to = endpoint(ip, port);
            memcpy(buffer, &dst, 2);
            memcpy(buffer + 2, &c->vport, 2);
            buffer[4] = 1;
            buffer[5] = 0;
            memcpy(buffer + 6, b + addr, len);
            int rc = sendto(udp, (char*)buffer, len + 6, 0, (struct sockaddr*)&to, sizeof(to));
            return rc < 0 ? -35 : rc - 6;
        }
        return -57;
    }
    if (!IS("recvfrom")) return -45;
    if (remote && (!VALID(remote, 16) || !VALID(alen, 4) || PPU_LW(b, alen) < 16)) return -22;
    for (;;) {
        tick();
        if (c->head) break;
        if (c->nonblocking || (ARG(6) & 0x80)) return -35;
        ReleaseSRWLockExclusive(&guard);
        Sleep(1);
        AcquireSRWLockExclusive(&guard);
        if (!c->open || udp == INVALID_SOCKET) return -9;
    }
    Packet* p = c->head;
    if (len > p->length) len = p->length;
    memcpy(b + addr, p->bytes, len);
    if (remote) {
        write_address(b, remote, p->from, p->source);
        PPU_STW(b, alen, 16);
    }
    if (!(ARG(6) & 2)) pop(c);
    return (int)len;
}

int p2p_socket(const char* name, PPUContext* ctx, uint8_t* b, uint64_t size, uint32_t error_addr)
{
    if (IS("_sys_net_errno_loc")) { ctx->r[3] = error_addr; return 1; }
    if (!IS("socket") && !IS("socketselect") && !IS("socketclose") && !IS("bind") &&
        !IS("getsockname") && !IS("setsockopt") && !IS("getsockopt") &&
        !IS("sendto") && !IS("recvfrom")) return 0;
    AcquireSRWLockExclusive(&guard);
    int rc = socket_call(name, ctx, b, size);
    ReleaseSRWLockExclusive(&guard);
    if (rc < 0 && VALID(error_addr, 4)) PPU_STW(b, error_addr, -rc);
    ctx->r[3] = rc < 0 ? UINT64_MAX : (uint64_t)rc;
    return 1;
}

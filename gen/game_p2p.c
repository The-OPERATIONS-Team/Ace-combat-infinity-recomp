#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "config.h"
#include "rpcn.h"
#include "matching_proto.h"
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
    uint32_t connection, request;
    RpcnJob* lookup;
    int activated, remote, notified, net_ready, sent_probe, got_probe;
} Peer;
typedef struct Packet {
    struct Packet* next;
    struct sockaddr_in from;
    uint16_t source, length;
    uint8_t bytes[];
} Packet;
enum { STREAM_CAP = 131072, SEGMENT = 1200, IDLE = 0, LISTENING, SYN_SENT, SYN_RECEIVED, ESTABLISHED, CLOSED };
typedef struct {
    int state, listener;
    struct sockaddr_in remote;
    uint16_t port;
    uint64_t seq, next, retry;
    unsigned retries, received, pending, flight, packets_in, packets_out;
    uint8_t rx[STREAM_CAP], tx[STREAM_CAP];
} Stream;
typedef struct {
    Stream* stream;
    int open, nonblocking;
    uint16_t vport;
    unsigned count;
    Packet *head, *tail;
} Channel;
static SRWLOCK guard = SRWLOCK_INIT;
static SOCKET udp = INVALID_SOCKET, loop_udp = INVALID_SOCKET;
static int alternate_port;
static struct sockaddr_in server;
static uint8_t registration[13];
static uint64_t next_registration;
static int registered;
static char self[17];
static Peer peers[MAX_PEERS];
static uint32_t local_ip, public_ip, serial;
static uint16_t public_port;
static struct { uint32_t id, handler, arg, extended, ext_arg; } sig;
static SignalEvent events[256];
static unsigned head, queued;

static void notify(Peer* p, unsigned code, uint32_t error)
{
    uint32_t cb = code >= 10 ? sig.extended : sig.handler;
    uint32_t arg = code >= 10 ? sig.ext_arg : sig.arg;
    if (!cb && code < 10) { cb = sig.extended; arg = sig.ext_arg; }
    if (!cb || queued == ARRAYSIZE(events)) return;
    int uses_loopback = loop_udp != INVALID_SOCKET && p->info.ip == htonl(INADDR_LOOPBACK)
                        && p->info.port == PORT;
    events[(head + queued++) % ARRAYSIZE(events)] = (SignalEvent){
        cb, sig.id, code == 2 || code == 3 ? p->request : p->connection, code, error, arg, uses_loopback};
}

int signaling_poll(SignalEvent* event)
{
    AcquireSRWLockExclusive(&guard);
    int ready = queued != 0;
    if (ready) {
        *event = events[head];
        head = (head + 1) % ARRAYSIZE(events);
        queued--;
    }
    ReleaseSRWLockExclusive(&guard);
    return ready;
}

static void clear_peer(Peer* p)
{
    rpcn_job_release(p->lookup);
    *p = (Peer){0};
}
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

static int transmit(const void* data, int size, struct sockaddr_in to)
{
    SOCKET sock = udp;
    if (loop_udp != INVALID_SOCKET && to.sin_addr.s_addr == htonl(INADDR_LOOPBACK) && ntohs(to.sin_port) == PORT) {
        sock = loop_udp;
    }
    return sendto(sock, data, size, 0, (const struct sockaddr*)&to, sizeof(to));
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

static void reset_room(int all)
{
    for (unsigned i = 0; i < MAX_PEERS; i++) {
        Peer* p = &peers[i];
        p->id = p->changed = 0;
        if (!all && p->connection) continue;
        if (p->info.status && p->info.port) signal_peer(p, FINISH, 0, 0);
        clear_peer(p);
    }
    if (all) {
        queued = 0;
        registered = public_port = local_ip = public_ip = 0;
    }
    for (unsigned i = 0; i < CHANNELS; i++)
        while (channels[i].head) pop(&channels[i]);
}

void p2p_reset(void)
{
    AcquireSRWLockExclusive(&guard);
    reset_room(0);
    ReleaseSRWLockExclusive(&guard);
}

void p2p_stop(void)
{
    AcquireSRWLockExclusive(&guard);
    reset_room(1);
    for (int i=0; i<CHANNELS; i++) free(channels[i].stream);
    memset(channels, 0, sizeof(channels));
    if (udp != INVALID_SOCKET) closesocket(udp);
    if (loop_udp != INVALID_SOCKET) closesocket(loop_udp);
    loop_udp = udp = INVALID_SOCKET;
    alternate_port = 0;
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
    local_ip = local.sin_addr.s_addr;
    struct sockaddr_in listen_addr = local;
    if (!bind_ip) listen_addr.sin_addr.s_addr = INADDR_ANY;
    int rc = bind(udp, (struct sockaddr*)&listen_addr, sizeof(listen_addr));
    if (rc && !bind_ip && WSAGetLastError() == WSAEADDRINUSE) {
        // A local RPCS3 already owns :3658. Do not shadow its wildcard bind.
        listen_addr.sin_port = 0;
        rc = bind(udp, (struct sockaddr*)&listen_addr, sizeof(listen_addr));
        alternate_port = !rc;
        if (!rc) fprintf(stderr, "[P2P] UDP 3658 busy, using a separate mapping.\n");
    }
    if (udp == INVALID_SOCKET || rc ||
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

static Peer* by_name(const char* npid)
{
    for (unsigned i = 0; i < MAX_PEERS; i++)
        if (!_stricmp(peers[i].info.npid, npid)) return &peers[i];
    return NULL;
}

static Peer* vacant(void)
{
    for (unsigned i = 0; i < MAX_PEERS; i++)
        if (!peers[i].id && !peers[i].connection) return &peers[i];
    return NULL;
}

void p2p_join(uint16_t id, const char* npid, const uint8_t ip[4], uint16_t port)
{
    if (!id || !port || !ip[0] || ip[0] >= 224 || !npid[0]) return;
    AcquireSRWLockExclusive(&guard);
    Peer* p = by_name(npid);
    if (!p) p = vacant();
    if (p && udp != INVALID_SOCKET && _stricmp(npid, self)) {
        rpcn_job_release(p->lookup);
        p->lookup = NULL;
        p->id = id;
        p->error = 0;
        // Reconfirm after JoinRoom: a pre-join probe can complete before
        // the host has received its new-member notification.
        p->changed = 0;
        memset(p->challenges,0,sizeof(p->challenges));
        {
            p->last_rx = GetTickCount64();
            p->next_tx = 0;
            p->info.status = 1;
            p->info.port = port;
            memcpy(&p->info.ip, ip, 4);
            if (loop_udp != INVALID_SOCKET && p->info.ip == local_ip) p->info.ip=htonl(INADDR_LOOPBACK);
            memcpy(p->info.npid, npid, 17);
        }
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
        if (!p->id || !p->changed) continue;
        p->changed = 0;
        *member = p->id;
        *error = p->error;
        result = p->info.status == 2 ? 0x5102 : 0x5101;
        if (!p->info.status) { p->id = 0; if (!p->connection) clear_peer(p); }
        break;
    }
    ReleaseSRWLockExclusive(&guard);
    return result;
}

static void disconnected(Peer* p, uint32_t error)
{
    p->info.status = 0;
    p->error = error;
    if (p->activated) notify(p, 0, error);
    if (p->remote) notify(p, 11, error);
    if (p->request && !p->net_ready) { p->net_ready = -1; notify(p, 2, error); }
    p->notified = p->remote = 0;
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
        if (!p->remote && p->connection) {
            fprintf(stderr,"[SIGN] Remote activation on conn=%u.\n",p->connection);
            p->remote = 1;
            notify(p, p->activated ? 12 : 10, 0);
        }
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
                fprintf(stderr, "[SIGN] Active conn=%u member=%u rtt=%u us.\n", p->connection, p->id, p->info.rtt);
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
        if (channels[i].open && !channels[i].stream && channels[i].vport == vport) return &channels[i];
    return NULL;
}

// RPCS3 U2S0: little-endian routing prefix, 32-byte big-endian
// stream header, checksum computed over little-endian words.
static uint16_t stream_checksum(const uint8_t* data, unsigned n)
{
    uint32_t sum = 0;
    for (unsigned i=0; i<n; i+=2)
        sum += data[i] + (i+1<n ? data[i+1]*256 : 0);
    sum = (sum >> 16) + (sum & 65535);
    return (uint16_t)~(sum + (sum >> 16));
}

static void stream_emit(Channel* c, unsigned flags, unsigned n)
{
    Stream* s = c->stream;
    uint8_t packet[38+SEGMENT] = {0};
    memcpy(packet, &s->port, 2);
    memcpy(packet+2, &c->vport, 2);
    packet[4] = 2;
    memcpy(packet+6, "U2S0", 4);
    PPU_STW(packet,10,n);
    PPU_STD(packet,14,flags == 16 ? 0 : s->seq);
    PPU_STD(packet,22,flags & 16 ? s->next : 0);
    PPU_STH(packet,30,c->vport);
    PPU_STH(packet,32,s->port);
    packet[36] = (uint8_t)flags;
    memcpy(packet+38,s->tx,n);
    PPU_STH(packet,34,stream_checksum(packet+6,32+n));
    transmit(packet,38+n,s->remote);
}

static void stream_tick(Channel* c, uint64_t now)
{
    Stream* s = c->stream;
    if (!s || now < s->retry) return;
    if (s->state == ESTABLISHED && !s->pending) return;
    if (s->state < SYN_SENT || s->state > ESTABLISHED) return;
    if (s->retries++ >= 32) {
        s->state = CLOSED;
        fprintf(stderr,"[U2S] Timeout on virtual port %u.\n",c->vport);
        return;
    }
    if (s->state != ESTABLISHED) stream_emit(c,s->state == SYN_SENT ? 2 : 18,0);
    else {
        if (!s->flight) s->flight = s->pending > SEGMENT ? SEGMENT : s->pending;
        stream_emit(c,0,s->flight);
    }
    s->retry = now + 250;
}

static void stream_input(unsigned len, struct sockaddr_in from, uint16_t dst, uint64_t now)
{
    if (len < 38 || memcmp(buffer+6,"U2S0",4) || PPU_LW(buffer,10)!=len-38 ||
        PPU_LH(buffer,32)!=dst) return;
    uint16_t src = PPU_LH(buffer,30), check = PPU_LH(buffer,34);
    PPU_STH(buffer,34,0);
    if (!src || memcmp(&src,buffer+2,2) || stream_checksum(buffer+6,len-6)!=check) return;
    uint64_t seq = PPU_LD(buffer,14), ack = PPU_LD(buffer,22);
    unsigned flags = buffer[36], n = len-38;
    int listener = -1, slot = -1;
    for (int i=0; i<CHANNELS; i++) {
        Channel* c = &channels[i];
        Stream* s = c->stream;
        if (!c->open) slot = i;
        if (!s || c->vport != dst) continue;
        if (s->state == LISTENING) listener = i;
        if (s->port != src || s->remote.sin_addr.s_addr != from.sin_addr.s_addr ||
            s->remote.sin_port != from.sin_port || s->state == CLOSED) continue;
        if (flags & 5) { fprintf(stderr,"[U2S] Remote close flags=%u.\n",flags); s->state = CLOSED; return; }
        if (s->state == SYN_SENT || s->state == SYN_RECEIVED) {
            if (flags != (s->state == SYN_SENT ? 18 : 16) || ack != s->seq+1) return;
            s->seq++;
            if (flags == 18) { s->next = seq+1; stream_emit(c,16,0); }
            s->state = ESTABLISHED;
            s->retry = s->retries = 0;
            fprintf(stderr,"[U2S] Connected %u -> %u.\n",dst,src);
        } else if (flags == 16 && s->flight && ack == s->seq+s->flight) {
            if (s->packets_out < 25) fprintf(stderr,"[U2S] ACK %u.\n",s->flight);
            s->seq = ack;
            s->pending -= s->flight;
            memmove(s->tx,s->tx+s->flight,s->pending);
            s->retry = s->flight = s->retries = 0;
        } else if (n || flags == 18) {
            // A cumulative ACK causes missing or out-of-order data to be retried.
            if (seq == s->next && n <= STREAM_CAP-s->received) {
                if (s->packets_in++ < 30) fprintf(stderr,"[U2S] Received %u bytes.\n",n);
                memcpy(s->rx+s->received,buffer+38,n);
                s->received += n;
                s->next += n;
            }
            stream_emit(c,16,0);
        }
        stream_tick(c,now);
        return;
    }
    if (flags != 2 || listener < 0 || slot < 0) return;
    Stream* s = calloc(1,sizeof(*s));
    if (!s) return;
    channels[slot] = (Channel){.open=1,.stream=s,.vport=dst,.nonblocking=channels[listener].nonblocking};
    s->listener = listener+1;
    s->state = SYN_RECEIVED;
    s->remote = from;
    s->port = src;
    s->seq = (uint32_t)micros();
    s->next = seq+1;
    stream_tick(&channels[slot],now);
}

static int accepted(int index)
{
    for (int i=0; i<CHANNELS; i++) {
        Stream* s=channels[i].stream;
        if (s && s->listener == index+1 && s->state == ESTABLISHED) return i;
    }
    return -1;
}

static void incoming(int len, struct sockaddr_in from, uint64_t now)
{
    if (len < 3) return;
    uint16_t dst, src;
    memcpy(&dst, buffer, 2);
    if (!dst && !buffer[2] && len == 9 && from.sin_addr.s_addr == server.sin_addr.s_addr &&
        from.sin_port == server.sin_port) {
        if (!registered) fprintf(stderr, "[P2P] RPCN UDP mapping confirmed.\n");
        memcpy(&public_ip, buffer + 3, 4);
        public_port = (uint16_t)(buffer[7] * 256 + buffer[8]);
        registered = 1;
        next_registration = now + 5000;
        return;
    }
    if (!dst) {
        if (len != 75 || buffer[2] != 1 || memcmp(buffer+3, "SIGN\3\0\0\0", 8) ||
            !buffer[37] || !memchr(buffer+37, 0, 17) || !_stricmp((char*)buffer+37, self)) return;
        Peer* p = by_name((char*)buffer+37);
        uint16_t from_port = ntohs(from.sin_port);
        if (p && p->info.status && p->info.ip == from.sin_addr.s_addr &&
            (p->info.port == from_port || (p->info.status == 1 && from_port))) {
            if (p->info.port != from_port) p->info.port = from_port;
            receive_signal(p, now);
        } else if (sig.id) {
            // A searching client has no room membership yet. Answer its probe
            // without allocating a slot or authorizing game datagrams.
            uint32_t cmd;
            memcpy(&cmd, buffer+27, 4);
            if (cmd == CONNECT_PEER || cmd == PING || cmd == FINISH) {
                Peer probe = {0};
                probe.info.ip = from.sin_addr.s_addr;
                probe.info.port = ntohs(from.sin_port);
                receive_signal(&probe, now);
            }
        }
        return;
    }
    for (unsigned i = 0; i < MAX_PEERS; i++) {
        Peer* p = &peers[i];
        if (!p->info.status || from.sin_addr.s_addr != p->info.ip ||
            ntohs(from.sin_port) != p->info.port) continue;
        if ((!p->id && !p->activated) || p->info.status != 2 || len < 6 || buffer[5]) return;
        if (buffer[4] == 2) { stream_input(len,from,dst,now); return; }
        if (buffer[4] != 1) return;
        Channel* c = bound(dst);
        memcpy(&src, buffer + 2, 2);
        if (!c || !src || c->count >= 64) return;
        if (!p->id && !p->got_probe++) fprintf(stderr, "[SIGN] Search RX %d bytes vport %u -> %u.\n", len-6, src, dst);
        if (p->id && p->got_probe++ < 12) fprintf(stderr,"[P2P] RX %d bytes %u -> %u\n",len-6,src,dst);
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

static int read_endpoint(PeerInfo* info, PbView msg)
{
    PbField f[3];
    if (!pb_record(msg, f, 3) || f[1].bytes.size != 4) return 0;
    const uint8_t* ip = f[1].bytes.data;
    uint64_t port = pb_unwrap(f[2]);
    if (!ip[0] || ip[0] >= 224 || !port || port > UINT16_MAX) return 0;
    memcpy(&info->ip, ip, 4);
    info->port = (uint16_t)port;
    return 1;
}

void signaling_helper(const uint8_t* data, size_t size)
{
    uint32_t n;
    PbField f[3];
    Peer temp = {0};
    if (size < 4) return;
    memcpy(&n, data, 4);
    if (n != size - 4 || !pb_record((PbView){data+4,n}, f, 3) ||
        !read_endpoint(&temp.info, f[2].bytes)) return;
    AcquireSRWLockExclusive(&guard);
    if (udp != INVALID_SOCKET) signal_peer(&temp, 7, 0, 0); // SIGN info for NAT traversal
    ReleaseSRWLockExclusive(&guard);
}

// RPCN advertises local_addr:3658 to both peers on the same public IP.
// Keep the Internet mapping, but use a distinct loopback address for a
// co-resident RPCS3 host so its reply cannot be delivered to itself.
static void local_route(void)
{
    if (!alternate_port || loop_udp != INVALID_SOCKET) return;
    struct sockaddr_in a = endpoint(htonl(INADDR_LOOPBACK+1), PORT);
    SOCKET sock = socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
    if (sock == INVALID_SOCKET) return;
    u_long nonblock=1;
    if (bind(sock,(struct sockaddr*)&a,sizeof(a)) || ioctlsocket(sock,FIONBIO,&nonblock)) {
        closesocket(sock);
        return;
    }
    // RPCN only updates local_addr when the public endpoint changes.
    // Bind the replacement before closing the original to force a new port.
    SOCKET replacement=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
    struct sockaddr_in any=endpoint(0,0);
    if (replacement==INVALID_SOCKET ||
        bind(replacement,(struct sockaddr*)&any,sizeof(any)) ||
        ioctlsocket(replacement,FIONBIO,&nonblock)) {
        closesocket(sock);
        if (replacement!=INVALID_SOCKET) closesocket(replacement);
        return;
    }
    closesocket(udp);
    udp=replacement;
    registered=0;
    loop_udp=sock;
    memcpy(registration+9,&a.sin_addr,4);
    next_registration=0;
    fprintf(stderr,"[P2P] Enabled local RPCS3 route on 127.0.0.2:3658.\n");
}

static void resolve_peer(Peer* p)
{
    const unsigned char* reply;
    size_t size;
    if (!rpcn_job_result(p->lookup, 0, &reply, &size)) return;
    uint32_t n = 0;
    if (size >= 5) memcpy(&n, reply + 1, 4);
    if (size < 5 || reply[0] || n != size - 5 ||
        !read_endpoint(&p->info, (PbView){reply+5,n})) {
        fprintf(stderr, "[SIGN] RPCN lookup failed conn=%u code=%d.\n",
                p->connection, size ? reply[0] : -1);
        disconnected(p, 0x8002a80f);
    } else {
        if (p->info.ip == local_ip) {
            local_route();
            if (loop_udp != INVALID_SOCKET) p->info.ip=htonl(INADDR_LOOPBACK);
        }
        fprintf(stderr, "[SIGN] Resolved conn=%u local=%d port=%u.\n",
                p->connection, p->info.ip == local_ip, p->info.port);
    }
    rpcn_job_release(p->lookup);
    p->lookup = NULL;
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
    for (int i=0; i<CHANNELS; i++) stream_tick(&channels[i],now);
    for (int i=0; loop_udp != INVALID_SOCKET && i<128; i++) {
        struct sockaddr_in from;
        int n=sizeof(from);
        int len=recvfrom(loop_udp,(char*)buffer,sizeof(buffer),0,(struct sockaddr*)&from,&n);
        if (len<0) break;
        if (ntohl(from.sin_addr.s_addr)!=INADDR_LOOPBACK || ntohs(from.sin_port)!=PORT) continue;
        incoming(len,from,now);
    }
    if (now >= next_registration) {
        transmit(registration, sizeof(registration), server);
        next_registration = now + 500;
    }
    for (unsigned i = 0; i < MAX_PEERS; i++) {
        Peer* p = &peers[i];
        if (p->lookup) resolve_peer(p);
        if (!p->info.status) continue;
        if (p->info.status == 2) {
            if (p->activated && !p->notified) { notify(p, 1, 0); p->notified = 1; }
            if (p->request && !p->net_ready) { p->net_ready = 1; notify(p, 3, 0); }
        }
        if (now - p->last_rx >= 15000) disconnected(p, 0x8002a811);
        else if (!p->lookup && p->info.port && now >= p->next_tx) {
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
                Stream* s = c->stream;
                int read = s ? s->received || s->state == CLOSED || (s->state == LISTENING && accepted(i - FD_BASE)>=0) : c->head != NULL;
                int write = !s || (s->state == ESTABLISHED && s->pending < STREAM_CAP) || s->state == CLOSED;
                if ((j==0 && read) || (j==1 && write) || (j==2 && s && s->state==CLOSED)) {
                    ready[j] |= bit;
                    count++;
                }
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
        if (fd != 2 || (addr != 6 && addr != 10)) return -43;
        for (int i = 0; i < CHANNELS; i++) {
            if (channels[i].open) continue;
            Stream* stream = addr == 10 ? calloc(1,sizeof(Stream)) : NULL;
            if (addr == 10 && !stream) return -12;
            channels[i] = (Channel){.open = 1,.stream=stream};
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
        if (c->stream && c->stream->state == ESTABLISHED) stream_emit(c,1,0);
        free(c->stream);
        *c = (Channel){0};
        return 0;
    }
    if (IS("bind")) {
        if (len < 16 || !VALID(addr, 16) || c->vport) return -22;
        uint16_t port = PPU_LH(b, addr + 2), vport = PPU_LH(b, addr + 8);
        if (c->stream) {
            c->vport = port ? port : (uint16_t)(31000+fd);
            return 0;
        }
        if (port && port != PORT) return -49;
        if (!vport) for (vport = 30000; bound(vport); vport++) {}
        if (bound(vport)) return -48;
        c->vport = vport;
        fprintf(stderr,"[P2P] bound %u to vport %u.\n",fd,vport);
        return 0;
    }
    if (IS("getsockname")) {
        if (!VALID(addr, 16) || !VALID(len, 4) || PPU_LW(b, len) < 16) return -22;
        if (c->stream) write_address(b,addr,endpoint(0,c->vport),PORT);
        else write_address(b, addr, endpoint(0, PORT), c->vport);
        PPU_STW(b, len, 16);
        return 0;
    }
    if (IS("setsockopt") || IS("getsockopt")) {
        if (addr != 0xffff || !VALID(ARG(6), 4)) return -22;
        if (IS("setsockopt")) {
            if (ARG(7) < 4) return -22;
            if (len == 0x1100) c->nonblocking = !!PPU_LW(b, ARG(6));
            else if (len != 0x1000 && len != 0x2000 && len != 4 && len != 0x200 && len != 0x1001 && len != 0x1002) return -42;
        } else {
            if (!VALID(ARG(7), 4) || PPU_LW(b, ARG(7)) < 4) return -22;
            if (len != 0x1100 && len != 0x1007 && len != 0x1008) return -42;
            PPU_STW(b, ARG(6), len == 0x1100 ? c->nonblocking : len == 0x1008 ? (c->stream ? 10 : 6) : 0);
            PPU_STW(b, ARG(7), 4);
        }
        return 0;
    }
    if (c->stream) {
        Stream* s=c->stream;
        tick();
        if (IS("listen")) {
            if (!c->vport || s->state != IDLE) return -22;
            s->state = LISTENING;
            return 0;
        }
        if (IS("accept")) {
            int i=accepted(fd-FD_BASE);
            if (i<0) return -35;
            Stream* child=channels[i].stream;
            if (addr) {
                if (!VALID(addr,16) || !VALID(len,4) || PPU_LW(b,len)<16) return -22;
                write_address(b,addr,endpoint(child->remote.sin_addr.s_addr,child->port),ntohs(child->remote.sin_port));
                PPU_STW(b,len,16);
            }
            child->listener=0;
            return FD_BASE+i;
        }
        if (IS("connect")) {
            if (len<16 || !VALID(addr,16) || s->state != IDLE) return -22;
            uint32_t ip;
            memcpy(&ip,b+addr+4,4);
            uint16_t port=PPU_LH(b,addr+8);
            if (!port) port=PORT;
            s->port=PPU_LH(b,addr+2);
            if (!s->port) return -49;
            int known=0;
            for (int i=0;i<MAX_PEERS;i++)
                if (peers[i].info.status==2 && peers[i].info.ip==ip && peers[i].info.port==port) known=1;
            if (!known) return -57;
            if (!c->vport) c->vport=(uint16_t)(31000+fd);
            s->remote=endpoint(ip,port);
            s->state=SYN_SENT;
            s->seq=(uint32_t)micros();
            fprintf(stderr,"[U2S] Connecting %u -> %u via UDP %u.\n",c->vport,s->port,port);
            stream_tick(c,GetTickCount64());
            return 0;
        }
        if (IS("shutdown")) {
            if (s->state==ESTABLISHED) stream_emit(c,1,0);
            s->state=CLOSED;
            return 0;
        }
        if (!VALID(addr,len)) return -14;
        if (IS("send") || IS("sendto")) {
            if (s->state==CLOSED) return -54;
            if (s->state!=ESTABLISHED && s->state!=SYN_SENT) return -57;
            if (len>STREAM_CAP-s->pending) return -35;
            if (s->packets_out++ < 30) fprintf(stderr,"[U2S] Sending %u bytes.\n",len);
            memcpy(s->tx+s->pending,b+addr,len);
            s->pending+=len;
            stream_tick(c,GetTickCount64());
            return len;
        }
        if (IS("recv") || IS("recvfrom")) {
            if (!s->received) return s->state==CLOSED ? 0 : -35;
            if (len>s->received) len=s->received;
            memcpy(b+addr,s->rx,len);
            if (!(ARG(6)&2)) {
                s->received-=len;
                memmove(s->rx,s->rx+len,s->received);
            }
            return len;
        }
        return -45;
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
            if ((!peers[i].id && !peers[i].activated) || p->status != 2 || p->ip != ip || p->port != port) continue;
            struct sockaddr_in to = endpoint(ip, port);
            memcpy(buffer, &dst, 2);
            memcpy(buffer + 2, &c->vport, 2);
            buffer[4] = 1;
            buffer[5] = 0;
            memcpy(buffer + 6, b + addr, len);
            if (!peers[i].id && !peers[i].sent_probe++) fprintf(stderr, "[SIGN] Search TX %u bytes vport %u -> %u.\n", len, c->vport, dst);
            if (peers[i].id && peers[i].sent_probe++ < 12) fprintf(stderr,"[P2P] TX %u bytes %u -> %u\n",len,c->vport,dst);
            int rc = transmit(buffer,len+6,to);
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
    if (IS("inet_addr")) {
        uint32_t addr = ARG(3);
        struct in_addr in;
        if (!addr || addr >= size || !memchr(b + addr, 0, size - addr < 64 ? (size_t)(size - addr) : 64) ||
            inet_pton(AF_INET, (const char*)(b + addr), &in) != 1) {
            ctx->r[3] = 0xffffffffu;
        } else {
            uint32_t ip;
            memcpy(&ip, &in.s_addr, 4);
            ctx->r[3] = __builtin_bswap32(ip);
        }
        return 1;
    }
    if (!IS("socket") && !IS("socketselect") && !IS("socketclose") && !IS("bind") &&
        !IS("getsockname") && !IS("setsockopt") && !IS("getsockopt") &&
        !IS("connect") && !IS("listen") && !IS("accept") && !IS("shutdown") &&
        !IS("send") && !IS("recv") && !IS("sendto") && !IS("recvfrom")) return 0;
    AcquireSRWLockExclusive(&guard);
    int rc = socket_call(name, ctx, b, size);
    if (rc < 0 && rc != -35) {
        static unsigned logged;
        if (logged++ < 16) fprintf(stderr, "[P2P] %s error %d fd=%u size=%u.\n",name,rc,ARG(3),ARG(5));
    }
    ReleaseSRWLockExclusive(&guard);
    if (rc < 0 && VALID(error_addr, 4)) PPU_STW(b, error_addr, -rc);
    ctx->r[3] = rc < 0 ? UINT64_MAX : (uint64_t)rc;
    return 1;
}

// ACI uses one legacy NP context alongside its Matching2 context. A search
// connection is keyed by NPID until JoinRoom supplies its member ID.
static uint32_t net_info(uint8_t* b, uint64_t size, uint32_t at, const PeerInfo* peer)
{
    if (!VALID(at, 4)) return 0x8002a815;
    uint32_t len = PPU_LW(b, at);
    if ((len != 24 && len != 28) || !VALID(at, len)) return 0x8002a815;
    memset(b + at + 4, 0, len - 4);
    memcpy(b + at + 4, peer ? (const void*)&peer->ip : registration+9, 4);
    memcpy(b + at + 8, peer ? &peer->ip : &public_ip, 4);
    // Like RPCS3, approximate NAT type for a reachable IPv4 mapping.
    PPU_STW(b, at+12, peer || registered ? 2 : 0);
    PPU_STW(b, at+20, peer || registered ? 1 : 0);
    if (len == 28) PPU_STH(b, at+24, peer ? peer->port : PORT);
    return 0;
}

static void detach(Peer* p)
{
    if (!p->id) {
        if (p->info.status && p->info.port) signal_peer(p, FINISH, 0, 0);
        clear_peer(p);
    } else {
        p->connection = p->request = 0;
        p->activated = p->notified = p->remote = p->net_ready = 0;
    }
}

static uint32_t signal_call(const char* name, PPUContext* ctx, uint8_t* b, uint64_t size)
{
    const uint32_t invalid = 0x8002a815;
    uint32_t a = ARG(4), out = ARG(5);
    if (IS("CreateCtx")) {
        if (!VALID(ARG(3), 36) || !VALID(ARG(6), 4)) return invalid;
        if (sig.id) return 0x8002a812;
        sig.id = ++serial;
        sig.handler = a;
        sig.arg = out;
        PPU_STW(b, ARG(6), sig.id);
        return 0;
    }
    if (!sig.id || ARG(3) != sig.id) return 0x8002a805;
    if (IS("DestroyCtx")) {
        for (unsigned i = 0; i < MAX_PEERS; i++)
            if (peers[i].connection) detach(&peers[i]);
        memset(&sig, 0, sizeof(sig));
        queued = 0;
        return 0;
    }
    if (IS("AddExtendedHandler")) {
        sig.extended = a;
        sig.ext_arg = out;
        return 0;
    }
    if (IS("GetLocalNetInfo")) return net_info(b, size, a, NULL);
    int request = IS("GetPeerNetInfo");
    if (request || IS("ActivateConnection")) {
        if (!VALID(a, 36) || !VALID(out, 4) || !b[a] || !memchr(b+a, 0, 17)) return invalid;
        const char* npid = (const char*)b+a;
        if (!_stricmp(npid, self)) return 0x8002a816;
        if (udp == INVALID_SOCKET) return 0x8002a80f;
        Peer* p = by_name(npid);
        if (!p) p = vacant();
        if (!p) return 0x8002a817;
        if (request && p->request) return 0x8002a814;
        if (!p->info.status) {
            RpcnJob* job = rpcn_submit(27, npid, strlen(npid)+1, 256);
            if (!job) return 0x8002a80f;
            clear_peer(p);
            p->lookup = job;
            p->last_rx = GetTickCount64();
            p->info.status = 1;
            strcpy_s(p->info.npid, sizeof(p->info.npid), npid);
        }
        if (!p->connection) p->connection = ++serial;
        if (request) {
            p->request = ++serial;
            p->net_ready = 0;
        } else p->activated = 1;
        PPU_STW(b, out, request ? p->request : p->connection);
        return 0;
    }
    int result = IS("GetPeerNetInfoResult");
    for (unsigned i = 0; i < MAX_PEERS; i++) {
        Peer* p = &peers[i];
        if (!a || (result ? p->request : p->connection) != a) continue;
        if (result) {
            if (!p->net_ready) return 0x8002a813;
            uint32_t rc = p->net_ready < 0 ? 0x8002a80b : net_info(b, size, out, &p->info);
            if (rc != invalid) {
                p->request = 0;
                if (!p->activated) detach(p);
            }
            return rc;
        }
        if (IS("GetConnectionStatus")) {
            if (!VALID(out, 4) || (ARG(6) && !VALID(ARG(6), 4)) ||
                (ARG(7) && !VALID(ARG(7), 2))) return invalid;
            PPU_STW(b, out, p->info.status);
            if (ARG(6)) memcpy(b+ARG(6), &p->info.ip, 4);
            if (ARG(7)) PPU_STH(b, ARG(7), p->info.port);
            return 0;
        }
        if (IS("DeactivateConnection") || IS("TerminateConnection")) {
            p->activated = p->notified = 0;
            if (!p->request) detach(p);
            return 0;
        }
        return invalid;
    }
    return result ? 0x8002a807 : 0x8002a80e;
}

int signaling_hle(const char* name, PPUContext* ctx, uint8_t* b, uint64_t size)
{
    static const char prefix[] = "sceNpSignaling";
    if (strncmp(name, prefix, sizeof(prefix)-1) || !rpcn_enabled()) return 0;
    AcquireSRWLockExclusive(&guard);
    uint32_t rc = signal_call(name+sizeof(prefix)-1, ctx, b, size);
    if (!IS("sceNpSignalingGetConnectionStatus"))
        fprintf(stderr, "[SIGN] %s id=%u rc=%08x.\n", name+sizeof(prefix)-1, ARG(4), rc);
    ctx->r[3] = (uint64_t)(int64_t)(int32_t)rc;
    ReleaseSRWLockExclusive(&guard);
    return 1;
}

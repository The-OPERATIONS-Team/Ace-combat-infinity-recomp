#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "game_matching.h"
#include "game_p2p.h"
#include "matching_proto.h"
#include "rpcn.h"

enum {
    SERVER_LIST = 12, WORLD_LIST, CREATE_ROOM, JOIN_ROOM, LEAVE_ROOM, SEARCH_ROOM,
    EXTERNAL_LIST, SET_EXTERNAL, GET_INTERNAL, SET_INTERNAL, GET_MEMBER, SET_MEMBER,
    SET_USER, EXTERNAL_MEMBERS = 62, SERVER_INFO = 256,
    INVALID = 0x8002230a, CONTEXT_MISSING = 0x80022306, NOT_STARTED = 0x80022308,
    SIGNED_OUT = 0x80022334, NOT_SUPPORTED = 0x8002232e,
    BUFFER_SMALL = 0x8002231b, CONNECTION_CLOSED = 0x80022322,
    QUEUE_FULL = 0x8002231f, EVENT_MISSING = 0x80022339, REQUEST_MISSING = 0x80022330,
    ABORTED = 0x8002232f, SERVER_FAILURE = 0x80022b05,
    MAX_REQUESTS = 32, MAX_SERVERS = 256, MAX_ITEMS = 64,
    PACKET_CAP = 32768, REPLY_CAP = 131072, POINTER_CAP = 4096
};

typedef struct {
    uint8_t* bytes;
    uint32_t pointers[POINTER_CAP];
    uint32_t size, count;
    int error;
} EventData;

typedef struct {
    MatchingEvent event;
    unsigned command, server;
    RpcnJob* job;
    EventData data;
    int used, delivered;
} Request;

typedef struct {
    uint16_t id, servers[MAX_SERVERS];
    uint32_t started, callback, argument, context_event, context_error;
    uint32_t room_callback, room_argument, request_callback, request_argument;
    uint32_t signal_callback, signal_argument;
    uint16_t app_request_id;
    uint64_t room;
    unsigned server_count;
    uint32_t sole_world;
    RpcnJob* discovery;
    char title[12], npid[RPCN_NPID_SIZE];
} Context;

static SRWLOCK lock = SRWLOCK_INIT;
static Context context;

// The game resolves a signaling member against the last room snapshot before
// using its address. Keep no pointers into the short-lived event arena.
typedef struct {
    uint16_t id;
    uint8_t member[80], attribute[24], payload[64];
    uint32_t length;
} LocalMember;
static LocalMember members_cache[MAX_ITEMS];

static LocalMember* cached_member(uint16_t id)
{
    for (unsigned i = 0; i < MAX_ITEMS; i++)
        if (members_cache[i].id == id) return &members_cache[i];
    return NULL;
}

static void cache_member(uint8_t* bytes, uint32_t at)
{
    uint16_t id = PPU_LH(bytes, at + 56);
    LocalMember* m = cached_member(id);
    if (!m) m = cached_member(0);
    if (!m || !id) return;
    *m = (LocalMember){.id = id};
    memcpy(m->member, bytes + at, 80);
    PPU_STW(m->member, 0, 0);
    memset(m->member + 40, 0, 8);
    PPU_STW(m->member, 60, 0);
    memset(m->member + 72, 0, 8);
    uint32_t attr = PPU_LW(bytes, at + 72);
    if (!attr || PPU_LH(bytes, attr + 8) != 0x59) return;
    uint32_t len = PPU_LW(bytes, attr + 16);
    if (len > sizeof(m->payload)) return;
    memcpy(m->attribute, bytes + attr, 24);
    memcpy(m->payload, bytes + PPU_LW(bytes, attr + 12), len);
    m->length = len;
}

static void cache_room(uint8_t* bytes, uint32_t at)
{
    memset(members_cache, 0, sizeof(members_cache));
    uint32_t first = PPU_LW(bytes, at + 36);
    for (unsigned i = 0; i < PPU_LW(bytes, at + 40); i++)
        cache_member(bytes, first + i * 80);
}
static Request requests[MAX_REQUESTS];
static uint32_t next_request = 1, next_key = 0x1000;
static uint16_t next_context = 1;

static int range(uint64_t size, uint32_t addr, uint32_t length)
{
    return addr && (uint64_t)addr + length <= size;
}

static uint64_t read_le(const uint8_t* bytes, unsigned size)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < size; i++) value |= (uint64_t)bytes[i] << (i * 8);
    return value;
}

static void write_le(uint8_t* bytes, uint64_t value, unsigned size)
{
    for (unsigned i = 0; i < size; i++) bytes[i] = (uint8_t)(value >> (i * 8));
}

static void clear_request(Request* request)
{
    rpcn_job_release(request->job);
    free(request->data.bytes);
    memset(request, 0, sizeof(*request));
}

static void clear_context(void)
{
    rpcn_job_release(context.discovery);
    for (unsigned i = 0; i < MAX_REQUESTS; i++) clear_request(&requests[i]);
    p2p_reset();
    context = (Context){0};
}

static int finish_discovery(int wait)
{
    if (!context.discovery) return context.started == 1;
    const uint8_t* reply;
    size_t size;
    if (!rpcn_job_result(context.discovery, wait, &reply, &size)) return 0;
    if (reply && size >= 3 && !reply[0]) {
        unsigned count = (unsigned)read_le(reply + 1, 2);
        if (count <= MAX_SERVERS && size == 3 + 2 * count) {
            context.server_count = count;
            for (unsigned i = 0; i < count; i++)
                context.servers[i] = (uint16_t)read_le(reply + 3 + i * 2, 2);
            context.started = 1;
        }
    }
    if (context.started != 1) context.started = 0;
    rpcn_job_release(context.discovery);
    context.discovery = NULL;
    context.context_event = context.started ? 0x6f02 : 0x6f01;
    context.context_error = context.started ? 0 : CONNECTION_CLOSED;
    return context.started != 0;
}

/* The guest receives a contiguous block. Pointer fields hold offsets until
   GetEventData copies the block into the caller's guest allocation. */
static uint32_t allocate(EventData* data, uint32_t size, uint32_t align)
{
    uint32_t offset = (data->size + align - 1) & ~(align - 1);
    if (!data->bytes || size > REPLY_CAP - offset) {
        data->error = 1;
        return 0;
    }
    data->size = offset + size;
    return offset;
}

static void point(EventData* data, uint32_t offset, uint32_t target)
{
    if (data->error) return;
    if (data->count == POINTER_CAP) {
        data->error = 1;
        return;
    }
    PPU_STW(data->bytes, offset, target);
    data->pointers[data->count++] = offset;
}

static uint32_t array(EventData* data, uint32_t ptr, uint32_t count_at,
                      unsigned count, uint32_t stride, uint32_t align)
{
    if (!count || data->error) return 0;
    uint32_t offset = allocate(data, count * stride, align);
    point(data, ptr, offset);
    if (!data->error) PPU_STW(data->bytes, count_at, count);
    return offset;
}

static unsigned collect(PbView view, unsigned id, PbView* items, unsigned capacity)
{
    unsigned count = 0;
    while (view.size) {
        PbField field;
        if (!pb_field(&view, &field)) return capacity + 1;
        if (field.id == id && field.wire == 2) {
            if (count == capacity) return capacity + 1;
            items[count++] = field.bytes;
        }
    }
    return count;
}

static void copy_bytes(EventData* data, uint32_t field, PbView bytes, uint32_t limit)
{
    if (!bytes.size || data->error) return;
    if (bytes.size > limit) {
        data->error = 1;
        return;
    }
    uint32_t at = allocate(data, (uint32_t)bytes.size, 4);
    point(data, field, at);
    if (!data->error) memcpy(data->bytes + at, bytes.data, bytes.size);
}

static void copy_string(EventData* data, uint32_t field, PbView str, uint32_t capacity)
{
    if (!str.size || data->error) return;
    uint32_t at = allocate(data, capacity, 4);
    point(data, field, at);
    if (!data->error) {
        size_t count = str.size < capacity - 1 ? str.size : capacity - 1;
        memcpy(data->bytes + at, str.data, count);
    }
}

static int user(EventData* data, uint32_t at, PbView msg)
{
    PbField fields[4];
    if (!pb_record(msg, fields, 4) || !fields[1].bytes.size ||
        fields[1].bytes.size >= RPCN_NPID_SIZE || data->error) return 0;
    memcpy(data->bytes + at, fields[1].bytes.data, fields[1].bytes.size);
    copy_string(data, at + 36, fields[2].bytes, 52);
    copy_string(data, at + 40, fields[3].bytes, 128);
    return !data->error;
}

enum AttrKind { INTEGER, BINARY, ROOM_BINARY, MEMBER_BINARY };

static int attrs(EventData* data, uint32_t field, PbView msg, unsigned id, enum AttrKind kind)
{
    PbView items[MAX_ITEMS];
    unsigned count = collect(msg, id, items, MAX_ITEMS);
    if (count > MAX_ITEMS) return 0;
    uint32_t stride = kind == INTEGER ? 8 : kind == BINARY ? 12 : 24;
    uint32_t at = array(data, field, field + 4, count, stride, stride == 24 ? 8 : 4);
    for (unsigned i = 0; i < count && !data->error; i++, at += stride) {
        PbField f[4], inner[3];
        if (!pb_record(items[i], f, 4)) return 0;
        uint32_t entry = at;
        PbField* values = f;
        if (kind == ROOM_BINARY || kind == MEMBER_BINARY) {
            PPU_STD(data->bytes, at, f[1].number);
            if (kind == ROOM_BINARY) {
                PPU_STH(data->bytes, at + 8, (uint16_t)pb_unwrap(f[2]));
                entry += 12;
            } else entry += 8;
            if (!pb_record(f[kind == ROOM_BINARY ? 3 : 2].bytes, inner, 3)) return 0;
            values = inner;
        }
        PPU_STH(data->bytes, entry, (uint16_t)pb_unwrap(values[1]));
        if (kind == INTEGER) PPU_STW(data->bytes, entry + 4, (uint32_t)values[2].number);
        else {
            PPU_STW(data->bytes, entry + 8, (uint32_t)values[2].bytes.size);
            copy_bytes(data, entry + 4, values[2].bytes, 1024);
        }
    }
    return !data->error;
}

static int group(EventData* data, uint32_t at, PbView msg)
{
    PbField f[6];
    if (data->error || !pb_record(msg, f, 6) || f[3].bytes.size > 8) return 0;
    data->bytes[at] = (uint8_t)pb_unwrap(f[1]);
    data->bytes[at + 1] = !!f[2].number;
    data->bytes[at + 2] = f[3].bytes.size != 0;
    if (f[3].bytes.size) memcpy(data->bytes + at + 4, f[3].bytes.data, f[3].bytes.size);
    PPU_STW(data->bytes, at + 12, (uint32_t)f[4].number);
    PPU_STW(data->bytes, at + 16, (uint32_t)f[5].number);
    return 1;
}

static int groups(EventData* data, uint32_t field, PbView msg, unsigned id)
{
    PbView items[MAX_ITEMS];
    unsigned count = collect(msg, id, items, MAX_ITEMS);
    if (count > MAX_ITEMS) return 0;
    uint32_t at = array(data, field, field + 4, count, 20, 4);
    for (unsigned i = 0; i < count; i++)
        if (!group(data, at + 20 * i, items[i])) return 0;
    return !data->error;
}

static int member(EventData* data, uint32_t at, PbView msg, int internal)
{
    PbField f[9];
    if (data->error || !pb_record(msg, f, 9) || !user(data, at + 4, f[1].bytes)) return 0;
    PPU_STD(data->bytes, at + 48, f[2].number);
    if (!internal) {
        data->bytes[at + 56] = (uint8_t)pb_unwrap(f[3]);
        return 1;
    }
    PPU_STH(data->bytes, at + 56, (uint16_t)f[3].number);
    data->bytes[at + 58] = (uint8_t)pb_unwrap(f[4]);
    if (f[5].bytes.size) {
        uint32_t at_group = allocate(data, 20, 4);
        point(data, at + 60, at_group);
        if (!group(data, at_group, f[5].bytes)) return 0;
    }
    data->bytes[at + 64] = (uint8_t)pb_unwrap(f[6]);
    PPU_STW(data->bytes, at + 68, (uint32_t)f[7].number);
    return attrs(data, at + 72, msg, 8, MEMBER_BINARY);
}

static int internal_room(EventData* data, uint32_t at, PbView msg)
{
    PbField f[12];
    PbView members[MAX_ITEMS];
    unsigned count = collect(msg, 7, members, MAX_ITEMS);
    if (data->error || count > MAX_ITEMS || !pb_record(msg, f, 12) || !f[4].number) return 0;
    PPU_STH(data->bytes, at, (uint16_t)pb_unwrap(f[1]));
    PPU_STW(data->bytes, at + 4, (uint32_t)f[2].number);
    PPU_STD(data->bytes, at + 8, f[3].number);
    PPU_STD(data->bytes, at + 16, f[4].number);
    PPU_STD(data->bytes, at + 24, f[5].number);
    PPU_STW(data->bytes, at + 32, (uint32_t)f[6].number);
    uint32_t cur = array(data, at + 36, at + 40, count, 80, 8);
    uint64_t owner = pb_unwrap(f[8]);
    for (unsigned i = 0; i < count; i++, cur += 80) {
        if (!member(data, cur, members[i], 1)) return 0;
        if (i + 1 < count) point(data, cur, cur + 80);
        if (!_stricmp((const char*)data->bytes + cur + 4, context.npid))
            point(data, at + 44, cur);
        if (PPU_LH(data->bytes, cur + 56) == owner) point(data, at + 48, cur);
    }
    if (data->error) return 0;
    PPU_STW(data->bytes, at + 60, (uint32_t)f[10].number);
    return groups(data, at + 52, msg, 9) && attrs(data, at + 64, msg, 11, ROOM_BINARY);
}

static int external_room(EventData* data, uint32_t at, PbView msg)
{
    PbField f[18];
    if (data->error || !pb_record(msg, f, 18) || !f[6].number) return 0;
    static const unsigned short_fields[][2] =
        {{4,1},{12,3},{14,4},{32,7},{34,8},{36,9},{38,10}};
    for (unsigned i = 0; i < ARRAYSIZE(short_fields); i++)
        PPU_STH(data->bytes, at + short_fields[i][0], (uint16_t)pb_unwrap(f[short_fields[i][1]]));
    PPU_STW(data->bytes, at + 8, (uint32_t)f[2].number);
    PPU_STD(data->bytes, at + 16, f[5].number);
    PPU_STD(data->bytes, at + 24, f[6].number);
    PPU_STD(data->bytes, at + 40, f[11].number);
    PPU_STW(data->bytes, at + 60, (uint32_t)f[14].number);
    if (f[12].bytes.size) {
        uint32_t owner = allocate(data, 44, 4);
        point(data, at + 48, owner);
        if (!user(data, owner, f[12].bytes)) return 0;
    }
    return groups(data, at + 52, msg, 13) &&
           attrs(data, at + 64, msg, 15, INTEGER) &&
           attrs(data, at + 72, msg, 16, BINARY) &&
           attrs(data, at + 80, msg, 17, BINARY);
}

static int list_reply(EventData* data, unsigned command, PbView view)
{
    int search = command == SEARCH_ROOM, members = command == EXTERNAL_MEMBERS;
    PbView records[MAX_ITEMS];
    unsigned count = collect(view, search ? 3 : 1, records, MAX_ITEMS);
    if (count > MAX_ITEMS) return 0;
    allocate(data, search ? 16 : 8, 4);
    if (data->error) return 0;
    if (search) {
        PbField f[4];
        if (!pb_record(view, f, 4)) return 0;
        PPU_STW(data->bytes, 0, (uint32_t)f[1].number);
        PPU_STW(data->bytes, 4, (uint32_t)f[2].number);
    }
    uint32_t stride = members ? 64 : 88;
    uint32_t at = array(data, search ? 12 : 0, search ? 8 : 4, count, stride, 8);
    for (unsigned i = 0; i < count; i++, at += stride) {
        if (members ? !member(data, at, records[i], 0) : !external_room(data, at, records[i]))
            return 0;
        if (i + 1 < count) point(data, at, at + stride);
    }
    return !data->error;
}

static uint32_t rpcn_error(unsigned code)
{
    switch (code) {
    case 0: return 0;
    case 3: return 0x80022b01;
    case 14: return 0x80022b13;
    case 15: return 0x80022b30;
    case 16: return 0x80022b19;
    case 17: return 0x80022b17;
    case 18: return 0x80022b2b;
    case 19: return 0x80022b29;
    case 20: return 0x80022b2a;
    case 21: return 0x80022b1b;
    case 22: return 0x80022b2c;
    case 23: return 0x80022b07;
    case 26: return 0x80022b1c;
    case 27: return 0x80022b08;
    default: return SERVER_FAILURE;
    }
}

static void connect_member(uint8_t* bytes, uint32_t at, PbView address)
{
    PbField f[3];
    if (!pb_record(address, f, 3) || f[1].bytes.size != 4) return;
    uint64_t port = pb_unwrap(f[2]);
    if (port && port <= UINT16_MAX)
        p2p_join(PPU_LH(bytes, at + 56), (char*)bytes + at + 4, f[1].bytes.data, (uint16_t)port);
}

static void room_peers(uint8_t* bytes, uint32_t at, PbView reply)
{
    PbView records[MAX_ITEMS];
    unsigned count = collect(reply, 2, records, MAX_ITEMS);
    uint32_t first = PPU_LW(bytes, at + 36), members = PPU_LW(bytes, at + 40);
    p2p_reset();
    cache_room(bytes, at);
    if (count > MAX_ITEMS) return;
    for (unsigned i = 0; i < count; i++) {
        PbField f[3];
        if (!pb_record(records[i], f, 3)) continue;
        uint64_t id = pb_unwrap(f[1]);
        for (unsigned j = 0; j < members; j++) {
            uint32_t cur = first + j * 80;
            if (PPU_LH(bytes, cur + 56) == id) connect_member(bytes, cur, f[2].bytes);
        }
    }
}

static uint32_t decode_reply(Request* request, const uint8_t* reply, size_t size)
{
    unsigned command = request->command;
    if (command == WORLD_LIST) context.sole_world = 0;
    if (!reply || !size) return CONNECTION_CLOSED;
    uint32_t error = rpcn_error(reply[0]);
    if (error) return error;
    if (command == SET_USER || command == SET_EXTERNAL ||
        command == SET_INTERNAL || command == SET_MEMBER) return size == 1 ? 0 : SERVER_FAILURE;

    EventData* data = &request->data;
    data->bytes = calloc(1, REPLY_CAP);
    if (!data->bytes) return 0x80022301;
    if (command == SERVER_INFO) {
        allocate(data, 4, 4);
        PPU_STH(data->bytes, 0, (uint16_t)request->server);
        data->bytes[2] = 2;
        for (unsigned i = 0; i < context.server_count; i++)
            if (context.servers[i] == request->server) data->bytes[2] = 1;
        return 0;
    }
    if (command == WORLD_LIST) {
        if (size < 5) return SERVER_FAILURE;
        uint64_t count = read_le(reply + 1, 4);
        if (count > MAX_SERVERS || size != 5 + 4 * count) return SERVER_FAILURE;
        if (context.server_count == 1 && request->server == context.servers[0] && count == 1)
            context.sole_world = (uint32_t)read_le(reply + 5, 4);
        allocate(data, 8, 4);
        uint32_t at = array(data, 0, 4, (unsigned)count, 60, 4);
        for (unsigned i = 0; i < count; i++)
            PPU_STW(data->bytes, at + i * 60, (uint32_t)read_le(reply + 5 + i * 4, 4));
        return 0;
    }
    if (command == LEAVE_ROOM) {
        if (size != 9) return SERVER_FAILURE;
        allocate(data, 8, 8);
        PPU_STD(data->bytes, 0, read_le(reply + 1, 8));
        return 0;
    }
    if (size < 5 || read_le(reply + 1, 4) != size - 5) return SERVER_FAILURE;
    PbView msg = {reply + 5, size - 5};
    if (command == SEARCH_ROOM || command == EXTERNAL_LIST || command == EXTERNAL_MEMBERS)
        return list_reply(data, command, msg) ? 0 : SERVER_FAILURE;
    if (command == CREATE_ROOM || command == JOIN_ROOM) {
        PbField response[2];
        if (!pb_record(msg, response, 2)) return SERVER_FAILURE;
        msg = response[1].bytes;
    }
    allocate(data, 4, 4);
    uint32_t at = allocate(data, command == GET_MEMBER ? 80 : 72, 8);
    point(data, 0, at);
    int valid = command == GET_MEMBER ? member(data, at, msg, 1) : internal_room(data, at, msg);
    if (valid && !data->error && (command == JOIN_ROOM || command == CREATE_ROOM))
        room_peers(data->bytes, at, (PbView){reply + 5, size - 5});
    return valid ? 0 : SERVER_FAILURE;
}

typedef struct { uint8_t* base; uint64_t size; } Guest;

static uint32_t word(Guest g, uint32_t at) { return PPU_LW(g.base, at); }
static uint64_t quad(Guest g, uint32_t at) { return PPU_LD(g.base, at); }
static uint16_t half(Guest g, uint32_t at) { return PPU_LH(g.base, at); }

static int span(Guest g, uint32_t at, uint32_t count, uint32_t stride)
{
    return !count || (count <= MAX_ITEMS && range(g.size, at, count * stride));
}

static void guest_bytes(PbWriter* w, unsigned tag, Guest g, uint32_t addr, uint32_t size)
{
    if (!size) return;
    if (!range(g.size, addr, size)) w->error = 1;
    else pb_bytes(w, tag, g.base + addr, size);
}

static void write_attr(PbWriter* w, Guest g, uint32_t at, int binary)
{
    pb_wrapped(w, 1, half(g, at));
    if (!binary) pb_number(w, 2, word(g, at + 4));
    else if (word(g, at + 8) > 1024) w->error = 1;
    else guest_bytes(w, 2, g, word(g, at + 4), word(g, at + 8));
}

/* Each guest list consists of a pointer and a 32-bit element count. */
static void write_attrs(PbWriter* w, unsigned tag, Guest g, uint32_t pair,
                        int binary, int filter)
{
    uint32_t addr = word(g, pair), count = word(g, pair + 4);
    uint32_t stride = (binary ? 12 : 8) + (filter ? 4 : 0);
    if (!span(g, addr, count, stride)) {
        w->error = 1;
        return;
    }
    for (uint32_t i = 0; i < count && !w->error; i++, addr += stride) {
        uint8_t attr[1048], cond[1080];
        PbWriter a = {attr, 0, sizeof(attr)}, f = {cond, 0, sizeof(cond)};
        write_attr(&a, g, addr + (filter ? 4 : 0), binary);
        if (!filter) pb_message(w, tag, &a);
        else {
            pb_wrapped(&f, 1, g.base[addr]);
            pb_message(&f, 2, &a);
            pb_message(w, tag, &f);
        }
    }
}

static void write_list(PbWriter* w, unsigned tag, Guest g, uint32_t pair, unsigned stride)
{
    uint32_t addr = word(g, pair), count = word(g, pair + 4);
    if (!span(g, addr, count, stride)) {
        w->error = 1;
        return;
    }
    for (uint32_t i = 0; i < count && !w->error; i++, addr += stride) {
        if (stride == 2) pb_wrapped(w, tag, half(g, addr));
        else if (stride == 8) {
            pb_varint(w, tag * 8);
            pb_varint(w, quad(g, addr));
        } else {
            const uint8_t* id = g.base + addr;
            const uint8_t* end = memchr(id, 0, RPCN_NPID_SIZE);
            if (!end || end == id) w->error = 1;
            else pb_bytes(w, tag, id, (size_t)(end - id));
        }
    }
}

static void optional_bytes(PbWriter* w, unsigned tag, Guest g, uint32_t pair)
{
    uint32_t addr = word(g, pair);
    if (addr) guest_bytes(w, tag, g, addr, 8);
}

static void presence(PbWriter* w, unsigned tag, Guest g, uint32_t at)
{
    uint32_t size = word(g, at + 16);
    if (size > 16) { w->error = 1; return; }
    if (!size) return;
    uint8_t option[24];
    PbWriter p = {option, 0, sizeof(option)};
    guest_bytes(&p, 1, g, at, size);
    pb_number(&p, 2, size);
    pb_message(w, tag, &p);
}

static void write_groups(PbWriter* w, Guest g, uint32_t addr, uint32_t count, int passwords)
{
    unsigned stride = passwords ? 3 : 16;
    if (!span(g, addr, count, stride)) { w->error = 1; return; }
    for (uint32_t i = 0; i < count; i++, addr += stride) {
        uint8_t group[32];
        PbWriter config = {group, 0, sizeof(group)};
        if (passwords) {
            pb_wrapped(&config, 1, g.base[addr]);
            pb_number(&config, 2, !!g.base[addr + 1]);
        } else {
            pb_number(&config, 1, word(g, addr));
            if (g.base[addr + 4]) pb_bytes(&config, 2, g.base + addr + 5, 8);
            pb_number(&config, 3, !!g.base[addr + 13]);
        }
        pb_message(w, passwords ? 5 : 10, &config);
    }
}

static void write_mask(PbWriter* w, unsigned tag, Guest g, uint32_t field, int repeated)
{
    uint32_t ptr = word(g, field);
    if (!ptr) return;
    if (!range(g.size, ptr, 8)) w->error = 1;
    else if (repeated) {
        pb_varint(w, tag * 8);
        pb_varint(w, quad(g, ptr));
    } else pb_number(w, tag, quad(g, ptr));
}

// Team Deathmatch can pass zero or a stale world ID on single-world RPCN.
// RPCN rejects such creates and returns no search results for that scope.
static uint32_t room_world(uint32_t world, uint64_t lobby)
{
    return !lobby && context.sole_world ? context.sole_world : world;
}

static void write_create(PbWriter* w, Guest g, uint32_t p)
{
    pb_number(w, 1, room_world(word(g, p), quad(g, p + 8)));
    pb_number(w, 2, quad(g, p + 8));
    pb_number(w, 3, word(g, p + 16));
    pb_number(w, 4, word(g, p + 20));
    write_attrs(w, 5, g, p + 24, 1, 0);
    write_attrs(w, 6, g, p + 32, 0, 0);
    write_attrs(w, 7, g, p + 40, 1, 0);
    write_attrs(w, 8, g, p + 48, 1, 0);
    optional_bytes(w, 9, g, p + 56);
    write_groups(w, g, word(g, p + 60), word(g, p + 64), 0);
    write_mask(w, 11, g, p + 68, 0);
    write_list(w, 12, g, p + 72, 36);
    write_list(w, 13, g, p + 80, 36);
    optional_bytes(w, 14, g, p + 88);
    write_attrs(w, 15, g, p + 92, 1, 0);
    pb_wrapped(w, 16, g.base[p + 100]);
    uint32_t opt = word(g, p + 104);
    // RPCN omits endpoints without a topology. Default to mesh only when
    // the game registered for signaling and omitted its options.
    if (opt || context.signal_callback) {
        if (opt && !range(g.size, opt, 8)) { w->error = 1; return; }
        uint8_t bytes[24];
        PbWriter sig = {bytes, 0, sizeof(bytes)};
        pb_wrapped(&sig, 1, opt ? g.base[opt] : 1);
        pb_wrapped(&sig, 2, opt ? g.base[opt + 1] : 0);
        pb_wrapped(&sig, 3, opt ? half(g, opt + 2) : 0);
        pb_message(w, 17, &sig);
    }
}

static void write_request(PbWriter* w, unsigned command, Guest g, uint32_t p)
{
    switch (command) {
    case CREATE_ROOM: write_create(w, g, p); break;
    case SEARCH_ROOM:
        pb_number(w, 1, (uint64_t)(int64_t)(int32_t)word(g, p));
        pb_number(w, 2, room_world(word(g, p + 4), quad(g, p + 8)));
        pb_number(w, 3, quad(g, p + 8));
        for (unsigned i = 0; i < 4; i++) pb_number(w, 4 + i, word(g, p + 16 + i * 4));
        write_attrs(w, 8, g, p + 32, 0, 1);
        write_attrs(w, 9, g, p + 40, 1, 1);
        write_list(w, 10, g, p + 48, 2);
        break;
    case JOIN_ROOM:
        pb_number(w, 1, quad(g, p));
        optional_bytes(w, 2, g, p + 8);
        optional_bytes(w, 3, g, p + 12);
        write_attrs(w, 4, g, p + 16, 1, 0);
        presence(w, 5, g, p + 24);
        pb_wrapped(w, 6, g.base[p + 44]);
        break;
    case LEAVE_ROOM:
        pb_number(w, 1, quad(g, p));
        presence(w, 2, g, p + 8);
        break;
    case EXTERNAL_LIST:
        write_list(w, 1, g, p, 8);
        write_list(w, 2, g, p + 8, 2);
        break;
    case SET_USER:
        pb_wrapped(w, 1, half(g, p));
        write_attrs(w, 2, g, p + 4, 1, 0);
        break;
    case SET_EXTERNAL:
        pb_number(w, 1, quad(g, p));
        write_attrs(w, 2, g, p + 8, 0, 0);
        write_attrs(w, 3, g, p + 16, 1, 0);
        write_attrs(w, 4, g, p + 24, 1, 0);
        break;
    case GET_INTERNAL:
        pb_number(w, 1, quad(g, p));
        write_list(w, 2, g, p + 8, 2);
        break;
    case SET_INTERNAL:
        pb_number(w, 1, quad(g, p));
        pb_number(w, 2, word(g, p + 8));
        pb_number(w, 3, word(g, p + 12));
        write_attrs(w, 4, g, p + 16, 1, 0);
        write_groups(w, g, word(g, p + 24), word(g, p + 28), 1);
        write_mask(w, 6, g, p + 32, 1);
        write_list(w, 7, g, p + 36, 2);
        break;
    case GET_MEMBER:
        pb_number(w, 1, quad(g, p));
        pb_wrapped(w, 2, half(g, p + 8));
        write_list(w, 3, g, p + 16, 2);
        break;
    case SET_MEMBER:
        pb_number(w, 1, quad(g, p));
        pb_wrapped(w, 2, half(g, p + 8));
        pb_wrapped(w, 3, g.base[p + 10]);
        write_attrs(w, 4, g, p + 24, 1, 0);
        break;
    }
}

typedef struct { const char* name; unsigned command, event, size; } Operation;

static const Operation operations[] = {
    {"GetServerInfo", SERVER_INFO, 1, 2},
    {"GetWorldInfoList", WORLD_LIST, 2, 2},
    {"GetRoomMemberDataExternalList", EXTERNAL_MEMBERS, 3, 8},
    {"SetRoomDataExternal", SET_EXTERNAL, 4, 32},
    {"GetRoomDataExternalList", EXTERNAL_LIST, 5, 16},
    {"SetUserInfo", SET_USER, 7, 12},
    {"CreateJoinRoom", CREATE_ROOM, 0x101, 112},
    {"JoinRoom", JOIN_ROOM, 0x102, 48},
    {"LeaveRoom", LEAVE_ROOM, 0x103, 32},
    {"SearchRoom", SEARCH_ROOM, 0x106, 56},
    {"SetRoomDataInternal", SET_INTERNAL, 0x109, 48},
    {"GetRoomDataInternal", GET_INTERNAL, 0x10a, 16},
    {"SetRoomMemberDataInternal", SET_MEMBER, 0x10b, 32},
    {"GetRoomMemberDataInternal", GET_MEMBER, 0x10c, 24}
};

static Request* free_request(void)
{
    for (unsigned i = 0; i < MAX_REQUESTS; i++)
        if (!requests[i].used) return &requests[i];
    return NULL;
}

static uint32_t submit(const Operation* op, Guest g, uint32_t p, uint32_t opt, uint32_t out)
{
    if (!range(g.size, p, op->size) || (out && !range(g.size, out, 4)) ||
        (opt && !range(g.size, opt, 16))) return INVALID;
    if (rpcn_status() != RPCN_ONLINE) return SIGNED_OUT;
    uint32_t callback = opt ? word(g, opt) : context.request_callback;
    if (!callback) return INVALID;
    Request* req = free_request();
    if (!req) return QUEUE_FULL;
    unsigned command = op->command;
    uint8_t packet[PACKET_CAP];
    memcpy(packet, context.title, 12);
    size_t bytes = 12;
    unsigned server = 0;
    if (command == WORLD_LIST || command == SERVER_INFO) {
        server = half(g, p);
        if (!server) return INVALID;
        write_le(packet + bytes, server, 2);
        bytes += 2;
    } else if (command == EXTERNAL_MEMBERS) {
        write_le(packet + bytes, quad(g, p), 8);
        bytes += 8;
    } else {
        PbWriter w = {packet + 16, 0, sizeof(packet) - 16};
        write_request(&w, command, g, p);
        if (w.error) return INVALID;
        write_le(packet + 12, w.size, 4);
        bytes = 16 + w.size;
    }
    RpcnJob* job = NULL;
    if (command != SERVER_INFO) {
        job = rpcn_submit(command, packet, bytes, REPLY_CAP);
        if (!job) return rpcn_status() == RPCN_ONLINE ? 0x80022301 : SIGNED_OUT;
    }
    uint16_t app_id = opt ? half(g, opt + 12) : context.app_request_id;
    uint32_t request_id = (uint32_t)app_id << 16 | (next_request++ & 0xffffu);
    if (!request_id) request_id = next_request++;
    *req = (Request){.used = 1, .command = command, .server = server, .job = job,
        .event = {.callback = callback, .argument = opt ? word(g, opt + 4) : context.request_argument, .context = context.id,
                  .request = request_id, .event = op->event}};
    if (out) PPU_STW(g.base, out, request_id);
    return 0;
}

static uint32_t create_context(Guest g, uint32_t id, uint32_t out)
{
    if (!range(g.size, id, 12) || !range(g.size, out, 2) || g.base[id + 9] ||
        g.base[id + 10] > 99) return INVALID;
    if (context.id) return 0x80022305;
    RpcnProfile profile;
    if (!rpcn_profile(&profile)) return SIGNED_OUT;
    for (unsigned i = 0; i < 9; i++) {
        unsigned c = g.base[id + i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return INVALID;
    }
    memcpy(context.title, g.base + id, 9);
    unsigned index = g.base[id + 10];
    context.title[9] = '_';
    context.title[10] = (char)('0' + index / 10);
    context.title[11] = (char)('0' + index % 10);
    memcpy(context.npid, profile.npid, sizeof(context.npid));
    context.id = next_context++;
    if (!next_context) next_context = 1;
    PPU_STH(g.base, out, context.id);
    return 0;
}

static uint32_t event_data(Guest g, uint32_t key, uint32_t out, uint32_t size, int discard)
{
    for (unsigned i = 0; i < MAX_REQUESTS; i++) {
        Request* req = &requests[i];
        if (!req->used || !req->delivered || !key || req->event.key != key) continue;
        EventData* data = &req->data;
        uint32_t result = data->size;
        if (!discard) {
            if (!out) return result;
            if (size < result) return BUFFER_SMALL;
            if (!range(g.size, out, result) || (uint64_t)out + result > UINT64_C(0x100000000))
                return INVALID;
            memcpy(g.base + out, data->bytes, result);
            for (unsigned j = 0; j < data->count; j++) {
                uint32_t at = data->pointers[j];
                PPU_STW(g.base, out + at, out + PPU_LW(data->bytes, at));
            }
        }
        clear_request(req);
        return discard ? 0 : result;
    }
    return EVENT_MISSING;
}

static uint32_t abort_request(uint32_t id)
{
    for (unsigned i = 0; i < MAX_REQUESTS; i++) {
        Request* req = &requests[i];
        if (!req->used || req->delivered || req->event.request != id) continue;
        if (req->command != SEARCH_ROOM && req->command != WORLD_LIST &&
            req->command != SERVER_INFO && req->command != EXTERNAL_LIST &&
            req->command != EXTERNAL_MEMBERS && req->command != GET_INTERNAL &&
            req->command != GET_MEMBER) return 0x8002233f;
        rpcn_job_release(req->job);
        req->job = NULL;
        req->event.error = ABORTED;
        return 0;
    }
    return REQUEST_MISSING;
}

#define ARG(n) ((uint32_t)ctx->r[n])
static uint32_t matching_call(const char* name, PPUContext* ctx, Guest g)
{
#define IS(x) (!strcmp(name, x))
    if (IS("Init2")) return 0;
    if (IS("CreateContext")) return create_context(g, ARG(4), ARG(6));
    if (!context.id || (uint16_t)ARG(3) != context.id) return CONTEXT_MISSING;
    if (IS("DestroyContext")) { clear_context(); return 0; }
    if (IS("RegisterContextCallback")) {
        context.callback = ARG(4);
        context.argument = ARG(5);
        return 0;
    }
    if (IS("ContextStartAsync")) {
        if (context.started) return 0x80022307;
        context.discovery = rpcn_submit(SERVER_LIST, context.title, 12, 3 + 2 * MAX_SERVERS);
        if (!context.discovery) return SIGNED_OUT;
        context.started = 2;
        return 0;
    }
    if (IS("ContextStop")) {
        rpcn_job_release(context.discovery);
        context.discovery = NULL;
        p2p_reset();
        context.room = 0;
        context.started = 0;
        context.server_count = 0;
        context.sole_world = 0;
        context.context_event = 0x6f03;
        context.context_error = 0;
        for (unsigned i = 0; i < MAX_REQUESTS; i++) clear_request(&requests[i]);
        return 0;
    }
    if (IS("GetEventData")) return event_data(g, ARG(4), ARG(5), ARG(6), 0);
    if (IS("ClearEventData")) return event_data(g, ARG(4), 0, 0, 1);
    if (IS("AbortRequest")) return abort_request(ARG(4));
    if (IS("RegisterRoomEventCallback")) {
        context.room_callback = ARG(4);
        context.room_argument = ARG(5);
        return 0;
    }
    if (IS("SetDefaultRequestOptParam")) {
        uint32_t opt = ARG(4);
        if (!range(g.size, opt, 16)) return INVALID;
        context.request_callback = word(g, opt);
        context.request_argument = word(g, opt + 4);
        context.app_request_id = half(g, opt + 12);
        return 0;
    }
    if (IS("GetRoomMemberDataInternalLocal")) {
        LocalMember* m = cached_member((uint16_t)ARG(5));
        if (!m || !m->id || !context.room || ctx->r[4] != context.room) return 0x80022336;
        uint32_t out = ARG(8), buf = ARG(9);
        if (ARG(7) && (ARG(7) != 1 || !range(g.size, ARG(6), 2) || half(g, ARG(6)) != 0x59))
            return INVALID;
        uint32_t needed = ARG(7) && PPU_LH(m->attribute, 8) ? 24 + m->length : 0;
        if (!out) return needed;
        if (!range(g.size, out, 80)) return INVALID;
        if (needed && (ARG(10) < needed || !range(g.size, buf, needed))) return BUFFER_SMALL;
        memcpy(g.base + out, m->member, 80);
        if (needed) {
            memcpy(g.base + buf, m->attribute, 24);
            memcpy(g.base + buf + 24, m->payload, m->length);
            PPU_STW(g.base, buf + 12, m->length ? buf + 24 : 0);
            PPU_STW(g.base, out + 72, buf);
            PPU_STW(g.base, out + 76, 1);
        }
        return 0;
    }
    if (IS("RegisterSignalingCallback")) {
        context.signal_callback = ARG(4);
        context.signal_argument = ARG(5);
        return 0;
    }
    if (IS("SignalingGetConnectionStatus") || IS("SignalingGetConnectionInfo")) {
        PeerInfo peer = {0};
        int found = context.room && context.room == ctx->r[4] && p2p_info(ARG(5), &peer);
        if (IS("SignalingGetConnectionStatus")) {
            if (!range(g.size, ARG(6), 4) || (ARG(7) && !range(g.size, ARG(7), 4)) ||
                (ARG(8) && !range(g.size, ARG(8), 2))) return INVALID;
            PPU_STW(g.base, ARG(6), peer.status);
            if (ARG(7)) memcpy(g.base + ARG(7), &peer.ip, 4);
            if (ARG(8)) PPU_STH(g.base, ARG(8), peer.port);
            return found ? 0 : 0x8002a80e;
        }
        if (!found) return 0x8002a80e;
        uint32_t out = ARG(7), code = ARG(6);
        if (!range(g.size, out, 36)) return INVALID;
        if (code == 1) PPU_STW(g.base, out, peer.rtt);
        else if (code == 2) PPU_STW(g.base, out, 100000000);
        else if (code == 6) PPU_STW(g.base, out, 0);
        else if (code == 3) {
            memset(g.base + out, 0, 36);
            memcpy(g.base + out, peer.npid, 17);
        } else if (code == 4 || code == 5) {
            memcpy(g.base + out, code == 4 ? &peer.ip : &peer.mapped_ip, 4);
            PPU_STH(g.base, out + 4, code == 4 ? peer.port : peer.mapped_port);
        } else return NOT_SUPPORTED;
        return 0;
    }
    if (context.started != 1) return NOT_STARTED;
    if (IS("GetServerIdListLocal")) {
        uint32_t count = context.server_count;
        if (ARG(5) < count) count = ARG(5);
        if (!ARG(4)) return count;
        if (count && !range(g.size, ARG(4), count * 2)) return INVALID;
        for (uint32_t i = 0; i < count; i++) PPU_STH(g.base, ARG(4) + i * 2, context.servers[i]);
        return count;
    }
    for (unsigned i = 0; i < ARRAYSIZE(operations); i++)
        if (IS(operations[i].name)) return submit(&operations[i], g, ARG(4), ARG(5), ARG(6));
    return NOT_SUPPORTED;
#undef IS
}

int game_matching_hle(const char* name, PPUContext* ctx, uint8_t* base, uint64_t size)
{
    static const char prefix[] = "sceNpMatching2";
    if (!rpcn_enabled() || strncmp(name, prefix, sizeof(prefix) - 1)) return 0;
    AcquireSRWLockExclusive(&lock);
    ctx->r[3] = (uint64_t)(int64_t)(int32_t)matching_call(name + sizeof(prefix) - 1, ctx,
                                                        (Guest){base, size});
    if ((int32_t)ctx->r[3]<0) fprintf(stderr,"[NP2] %s failed %08x.\n",name,(uint32_t)ctx->r[3]);
    ReleaseSRWLockExclusive(&lock);
    return 1;
}

static int room_notification(MatchingEvent* event)
{
    uint8_t packet[65536];
    size_t size;
    unsigned type;
    while (rpcn_room_notification(&type, packet, sizeof(packet), &size)) {
        if (!context.room) continue;
        unsigned prefix = type == 0 ? 0 : 8;
        if (size < prefix + 4 || read_le(packet + prefix, 4) != size - prefix - 4) continue;
        PbView msg = {packet + prefix + 4, size - prefix - 4};
        PbField f[6];
        if (!pb_record(msg, f, 6)) continue;
        uint64_t room = prefix ? read_le(packet, 8) : f[1].number;
        if (room != context.room) continue;
        PbView address = f[3].bytes;
        if (type == 0) {
            msg = f[2].bytes;
            if (!pb_record(msg, f, 6)) continue;
        }
        Request* req = free_request();
        if (!req) return 0;
        EventData* data = &req->data;
        data->bytes = calloc(1, REPLY_CAP);
        if (!data->bytes) return 0;
        static const unsigned events[] = {0x1101, 0x1102, 0x1104, 0x1106, 0x1107};
        int success = 1;
        if (type == 2) {
            allocate(data, 28, 4);
            data->bytes[0] = (uint8_t)pb_unwrap(f[1]);
            PPU_STW(data->bytes, 4, (uint32_t)f[2].number);
        } else if (type <= 1) {
            allocate(data, 28, 4);
            uint32_t at = allocate(data, 80, 8);
            point(data, 0, at);
            success = member(data, at, f[1].bytes, 1);
            data->bytes[4] = (uint8_t)pb_unwrap(f[2]);
        } else {
            allocate(data, type == 3 ? 36 : 24, 4);
            uint32_t at = allocate(data, type == 3 ? 72 : 80, 8);
            point(data, 0, at);
            success = type == 3 ? internal_room(data, at, f[1].bytes)
                                : member(data, at, f[1].bytes, 1);
        }
        if (!success || data->error) { clear_request(req); continue; }
        if (type <= 2 && f[3].bytes.size) {
            PbField opt[3];
            unsigned at = 8;
            if (!pb_record(f[3].bytes, opt, 3) || opt[2].number > 16 ||
                opt[1].bytes.size < opt[2].number) { clear_request(req); continue; }
            if (opt[2].number) memcpy(data->bytes + at, opt[1].bytes.data, (size_t)opt[2].number);
            PPU_STW(data->bytes, at + 16, (uint32_t)opt[2].number);
        }
        uint32_t record = PPU_LW(data->bytes, 0);
        if (type == 0 || type == 4) cache_member(data->bytes, record);
        if (type == 3) cache_room(data->bytes, record);
        if (type == 0) connect_member(data->bytes, record, address);
        if (type == 1) {
            uint16_t id = PPU_LH(data->bytes, record + 56);
            LocalMember* m = cached_member(id);
            if (m) m->id = 0;
            p2p_leave(id);
        }
        if (type == 2) { context.room = 0; p2p_reset(); }
        if (!context.room_callback) { clear_request(req); continue; }
        uint32_t key = next_key++;
        if (!next_key) next_key = 1;
        req->used = req->delivered = 1;
        req->event = (MatchingEvent){.callback = context.room_callback,
            .argument = context.room_argument, .context = context.id,
            .room = room, .event = events[type], .key = key, .size = data->size};
        *event = req->event;
        return 1;
    }
    return 0;
}

int game_matching_poll(MatchingEvent* event)
{
    AcquireSRWLockExclusive(&lock);
    if (context.discovery) finish_discovery(0);
    enum RpcnStatus session = rpcn_status();
    if (context.started == 1 && (session == RPCN_RECONNECTING || session == RPCN_FAILED)) {
        context.started = 0;
        context.server_count = 0;
        context.sole_world = 0;
        context.room = 0;
        memset(members_cache, 0, sizeof(members_cache));
        context.context_event = 0x6f03;
        context.context_error = CONNECTION_CLOSED;
    }
    if (context.context_event) {
        *event = (MatchingEvent){.callback = context.callback, .argument = context.argument,
            .context = context.id, .event = context.context_event,
            .error = context.context_error};
        context.context_event = 0;
        ReleaseSRWLockExclusive(&lock);
        return 1;
    }
    for (unsigned i = 0; i < MAX_REQUESTS; i++) {
        Request* req = &requests[i];
        if (!req->used || req->delivered) continue;
        const uint8_t local_reply[] = {0};
        const uint8_t* reply = local_reply;
        size_t size = sizeof(local_reply);
        if (req->job && !rpcn_job_result(req->job, 0, &reply, &size)) continue;
        if (!req->event.error) req->event.error = decode_reply(req, reply, size);
        if (req->command == SEARCH_ROOM && !req->event.error)
            fprintf(stderr, "[NP2] Search returned %u room(s).\n", PPU_LW(req->data.bytes, 8));
        if (req->command == JOIN_ROOM && req->event.error)
            fprintf(stderr, "[NP2] Join failed 0x%08x.\n", req->event.error);
        rpcn_job_release(req->job);
        req->job = NULL;
        if (!req->event.error && req->data.size) {
            if (req->command == CREATE_ROOM || req->command == JOIN_ROOM) {
                uint32_t at = PPU_LW(req->data.bytes, 0);
                context.room = PPU_LD(req->data.bytes, at + 16);
                fprintf(stderr, "[NP2] %s room %llu (%u members).\n",
                        req->command == JOIN_ROOM ? "Joined" : "Created",
                        (unsigned long long)context.room, PPU_LW(req->data.bytes, at + 40));
            } else if (req->command == LEAVE_ROOM) { context.room = 0; p2p_reset(); }
            req->event.key = next_key++;
            if (!next_key) next_key = 1;
            req->event.size = req->data.size;
        }
        req->delivered = 1;
        *event = req->event;
        if (!req->event.key) clear_request(req);
        ReleaseSRWLockExclusive(&lock);
        return 1;
    }
    int ready = room_notification(event);
    if (!ready && context.room && context.signal_callback) {
        uint16_t member;
        uint32_t error;
        int code = p2p_event(&member, &error);
        if (code) {
            fprintf(stderr, "[P2P] Member %u event 0x%04x error 0x%08x.\n", member, code, error);
            *event = (MatchingEvent){.callback = context.signal_callback,
                .argument = context.signal_argument, .context = context.id, .room = context.room,
                .member = member, .event = code, .error = error};
            ready = 1;
        }
    }
    ReleaseSRWLockExclusive(&lock);
    return ready;
}

#include "game_tus.h"
#include "rpcn.h"
#include "config.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    SET_VARIABLES = 38, GET_VARIABLES = 39, ADD_VARIABLE = 42,
    SET_DATA = 45, GET_DATA = 46,
    COMM_ID_SIZE = 12, NP_ID_SIZE = 36, MAX_CONTEXTS = 32, MAX_SLOTS = 64,
    DATA_MAX = 1024 * 1024, INFO_MAX = 384, INFO_SIZE = 392,
    DATA_STATUS_SIZE = 488, VARIABLE_SIZE = 120,
    INVALID = 0x8002a104u, NO_LOGIN = 0x8002a106u, TOO_MANY = 0x8002a107u,
    ABORTED = 0x8002a109u, BAD_REPLY = 0x8002a10bu, TOO_LARGE = 0x8002a10cu,
    NETWORK_ERROR = 0x8002a10fu, OUT_OF_MEMORY = 0x8002a103u,
    INVALID_ID = 0x8002a1a3u, BUSY = 0x8002a1aau,
    FORBIDDEN = 0x8002a406u, SERVER_ERROR = 0x8002a407u,
    USER_MISSING = 0x8002a42bu, DATA_MISSING = 0x8002a44au, CONFLICT = 0x8002a473u
};

typedef struct { const uint8_t* data; size_t size; } Bytes;
typedef struct { uint8_t* data; size_t size; } Encoder;
typedef struct {
    unsigned tag, wire;
    uint64_t value;
    Bytes bytes;
} Field;

typedef struct {
    Bytes owner, author, info;
    uint64_t has_data, timestamp, value, old_value;
} Status;

typedef struct {
    uint32_t id;
    char comm_id[COMM_ID_SIZE];
} Title;

typedef struct {
    uint32_t id, title;
    unsigned command;
    uint32_t slot, result, out, data_out, capacity, count;
    uint64_t variable_delta;
    char npid[RPCN_NPID_SIZE];
    RpcnJob* job;
    Status read_status;
    Bytes read_remaining;
    uint32_t read_size;
    uint8_t* upload;
    uint32_t upload_size, uploaded, upload_slot;
    char upload_npid[RPCN_NPID_SIZE];
} Transaction;

static SRWLOCK tus_lock = SRWLOCK_INIT;
static Title titles[MAX_CONTEXTS];
static Transaction transactions[MAX_CONTEXTS];
static uint32_t next_id = 1;

/* RPCN 32 uses a 12-byte communication ID followed by a sized protobuf. */
static void encode_integer(Encoder* e, uint64_t value)
{
    while (value >= 128) {
        e->data[e->size++] = (uint8_t)(value | 128);
        value >>= 7;
    }
    e->data[e->size++] = (uint8_t)value;
}

static void encode_number(Encoder* e, unsigned tag, uint64_t value)
{
    encode_integer(e, tag * 8);
    encode_integer(e, value);
}

static void encode_bytes(Encoder* e, unsigned tag, const void* data, size_t size)
{
    encode_integer(e, tag * 8 + 2);
    encode_integer(e, size);
    if (size) memcpy(e->data + e->size, data, size);
    e->size += size;
}

static int decode_integer(Bytes* src, uint64_t* value)
{
    *value = 0;
    for (unsigned shift = 0; shift < 64 && src->size; shift += 7) {
        uint8_t b = *src->data++;
        src->size--;
        if (shift == 63 && b > 1) return 0;
        *value |= (uint64_t)(b & 127) << shift;
        if (!(b & 128)) return 1;
    }
    return 0;
}

static int decode_field(Bytes* src, Field* field)
{
    uint64_t key, length;
    *field = (Field){0};
    if (!decode_integer(src, &key) || !(key >> 3) || key >> 32) return 0;
    field->tag = (unsigned)(key >> 3);
    field->wire = (unsigned)(key & 7);
    switch (field->wire) {
    case 0: return decode_integer(src, &field->value);
    case 1: length = 8; break;
    case 2: if (!decode_integer(src, &length)) return 0; break;
    case 5: length = 4; break;
    default: return 0;
    }
    if (length > src->size) return 0;
    field->bytes = (Bytes){src->data, (size_t)length};
    src->data += (size_t)length;
    src->size -= (size_t)length;
    return 1;
}

static int valid_npid(Bytes id)
{
    if (!id.size || id.size >= RPCN_NPID_SIZE) return 0;
    for (size_t i = 0; i < id.size; i++) {
        unsigned c = id.data[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-')) return 0;
    }
    return 1;
}

static int decode_status(Bytes msg, Status* status, int variable)
{
    while (msg.size) {
        Field f;
        if (!decode_field(&msg, &f)) return 0;
        if (f.tag == 1 && f.wire == 2) status->owner = f.bytes;
        if (f.tag == 2 && f.wire == 0) status->has_data = f.value;
        if (f.tag == 3 && f.wire == 0) status->timestamp = f.value;
        if (f.tag == 4 && f.wire == 2) status->author = f.bytes;
        if (f.tag == 5 && f.wire == 2 && !variable) status->info = f.bytes;
        if (f.tag == 5 && f.wire == 0 && variable) status->value = f.value;
        if (f.tag == 6 && f.wire == 0 && variable) status->old_value = f.value;
    }
    return valid_npid(status->owner) &&
           (!status->has_data || valid_npid(status->author)) && status->info.size <= INFO_MAX;
}

static int decode_data(Bytes msg, Status* status, Bytes* data)
{
    Bytes metadata = {0};
    while (msg.size) {
        Field f;
        if (!decode_field(&msg, &f)) return 0;
        if (f.tag == 1 && f.wire == 2) metadata = f.bytes;
        if (f.tag == 2 && f.wire == 2) *data = f.bytes;
    }
    return decode_status(metadata, status, 0) &&
           (status->has_data ? data->size && data->size <= DATA_MAX : !data->size);
}

static int read_npid(uint8_t* base, uint64_t size, uint32_t addr, char* npid)
{
    if (!addr || (uint64_t)addr + NP_ID_SIZE > size) return 0;
    const uint8_t* end = memchr(base + addr, 0, RPCN_NPID_SIZE);
    if (!end) return 0;
    Bytes value = {base + addr, (size_t)(end - (base + addr))};
    if (!valid_npid(value)) return 0;
    memcpy(npid, value.data, value.size + 1);
    return 1;
}

static int guest_range(uint64_t size, uint32_t addr, uint32_t length)
{
    return addr && (uint64_t)addr + length <= size;
}

static Title* find_title(uint32_t id)
{
    if (id) {
        for (size_t i = 0; i < ARRAYSIZE(titles); i++)
            if (titles[i].id == id) return &titles[i];
    }
    return NULL;
}

static Transaction* find_transaction(uint32_t id)
{
    if (id) {
        for (size_t i = 0; i < ARRAYSIZE(transactions); i++)
            if (transactions[i].id == id) return &transactions[i];
    }
    return NULL;
}

static void release_reply(Transaction* tx)
{
    rpcn_job_release(tx->job);
    tx->job = NULL;
    tx->read_remaining = (Bytes){0};
    tx->read_status = (Status){0};
}

static void clear_work(Transaction* tx)
{
    release_reply(tx);
    free(tx->upload);
    tx->upload = NULL;
    tx->uploaded = 0;
}

static uint32_t create_title(uint8_t* base, uint64_t size, uint32_t addr)
{
    if (!guest_range(size, addr, COMM_ID_SIZE) || base[addr + 9] || base[addr + 10] > 99)
        return INVALID;
    char comm_id[COMM_ID_SIZE];
    for (size_t i = 0; i < 9; i++) {
        unsigned c = base[addr + i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return INVALID;
        comm_id[i] = (char)c;
    }
    unsigned suffix = base[addr + 10];
    comm_id[9] = '_';
    comm_id[10] = (char)('0' + suffix / 10);
    comm_id[11] = (char)('0' + suffix % 10);
    for (size_t i = 0; i < ARRAYSIZE(titles); i++) {
        if (!titles[i].id) {
            titles[i].id = next_id++;
            memcpy(titles[i].comm_id, comm_id, sizeof(comm_id));
            return titles[i].id;
        }
    }
    return TOO_MANY;
}

static uint32_t create_transaction(uint32_t title)
{
    if (!find_title(title)) return INVALID_ID;
    for (size_t i = 0; i < ARRAYSIZE(transactions); i++) {
        if (!transactions[i].id) {
            transactions[i] = (Transaction){.id = next_id++, .title = title};
            return transactions[i].id;
        }
    }
    return TOO_MANY;
}

static uint32_t destroy_title(uint32_t id)
{
    Title* title = find_title(id);
    if (!title) return INVALID_ID;
    for (size_t i = 0; i < ARRAYSIZE(transactions); i++)
        if (transactions[i].title == id && transactions[i].id) return 0x8002a108u;
    title->id = 0;
    return 0;
}

static void encode_target(Encoder* e, const char* npid)
{
    uint8_t user[RPCN_NPID_SIZE + 2];
    Encoder message = {user, 0};
    encode_bytes(&message, 2, npid, strlen(npid));
    encode_bytes(e, 1, user, message.size);
}

static void encode_options(Encoder* e, unsigned tag, uint8_t* base,
                           uint32_t date, const char* author)
{
    if (date) encode_number(e, tag, PPU_LD(base, date));
    if (*author) encode_bytes(e, tag + 1, author, strlen(author));
}

static int read_options(uint8_t* base, uint64_t size, uint32_t ptr, uint32_t* date, char* author)
{
    if (!ptr) return 1;
    if (!guest_range(size, ptr, 12) || PPU_LW(base, ptr) != 12) return 0;
    *date = PPU_LW(base, ptr + 4);
    uint32_t author_ptr = PPU_LW(base, ptr + 8);
    return (!*date || guest_range(size, *date, 8)) &&
           (!author_ptr || read_npid(base, size, author_ptr, author));
}

static uint32_t queue_request(Transaction* tx, uint8_t* packet, size_t payload_size)
{
    const Title* title = find_title(tx->title);
    memcpy(packet, title->comm_id, COMM_ID_SIZE);
    for (unsigned i = 0; i < 4; i++)
        packet[COMM_ID_SIZE + i] = (uint8_t)(payload_size >> (i * 8));
    size_t capacity = tx->command == GET_DATA ? DATA_MAX + 512 : MAX_SLOTS * 96;
    tx->job = rpcn_submit(tx->command, packet, COMM_ID_SIZE + 4 + payload_size, capacity);
    tx->result = tx->job ? BUSY : (rpcn_status() == RPCN_ONLINE ? OUT_OF_MEMORY : NO_LOGIN);
    return tx->job ? 0 : tx->result;
}

static void write_status(uint8_t* base, uint32_t out, uint32_t size, const Status* status)
{
    memset(base + out, 0, size);
    memcpy(base + out, status->owner.data, status->owner.size);
    if (!status->has_data) return;
    PPU_STW(base, out + 36, 1);
    PPU_STD(base, out + 40, status->timestamp);
    uint32_t author_offset = size == VARIABLE_SIZE ? 52 : 48;
    memcpy(base + out + author_offset, status->author.data, status->author.size);
    if (size == VARIABLE_SIZE) {
        PPU_STD(base, out + 88, status->value);
        PPU_STD(base, out + 96, status->old_value);
    } else {
        PPU_STW(base, out + 96, (uint32_t)status->info.size);
        if (status->info.size)
            memcpy(base + out + 104, status->info.data, status->info.size);
    }
}

static uint32_t copy_read_data(Transaction* tx, uint8_t* base)
{
    write_status(base, tx->out, DATA_STATUS_SIZE, &tx->read_status);
    if (!tx->read_status.has_data) return DATA_MISSING;
    PPU_STW(base, tx->out + 84, tx->data_out);
    PPU_STW(base, tx->out + 88, tx->read_size);
    uint32_t copied = tx->capacity < tx->read_remaining.size ?
                      tx->capacity : (uint32_t)tx->read_remaining.size;
    if (copied) {
        memcpy(base + tx->data_out, tx->read_remaining.data, copied);
        tx->read_remaining.data += copied;
        tx->read_remaining.size -= copied;
    }
    return copied;
}

static uint32_t decode_variables(Transaction* tx, Bytes msg, uint8_t* base)
{
    Status vars[MAX_SLOTS] = {0};
    if (tx->command == ADD_VARIABLE) {
        if (!decode_status(msg, vars, 1)) return BAD_REPLY;
        /* RPCN can return the updated counter in both fields. Recover the
           previous value from the atomic addition without another request. */
        if (vars->has_data && vars->old_value == vars->value)
            vars->old_value = vars->value - tx->variable_delta;
        write_status(base, tx->out, VARIABLE_SIZE, vars);
        return 0;
    }
    size_t count = 0;
    while (msg.size) {
        Field f;
        if (!decode_field(&msg, &f)) return BAD_REPLY;
        if (f.tag != 1 || f.wire != 2) continue;
        if (count >= tx->count || !decode_status(f.bytes, &vars[count], 1)) return BAD_REPLY;
        count++;
    }
    if (count != tx->count) return BAD_REPLY;
    for (uint32_t i = 0; i < count; i++)
        write_status(base, tx->out + i * VARIABLE_SIZE, VARIABLE_SIZE, &vars[i]);
    return (uint32_t)count;
}

static uint32_t handle_reply(Transaction* tx, const uint8_t* reply, size_t size, uint8_t* base)
{
    if (!reply) return NETWORK_ERROR;
    switch (reply[0]) {
    case 0: break;
    case 3: return INVALID;
    case 23: return FORBIDDEN;
    case 24: return SERVER_ERROR;
    case 26: return USER_MISSING;
    case 32: return CONFLICT;
    default: return BAD_REPLY;
    }
    if (tx->command == SET_DATA || tx->command == SET_VARIABLES)
        return size == 1 ? 0 : BAD_REPLY;
    if (size < 5) return BAD_REPLY;
    uint32_t length = (uint32_t)reply[1] | (uint32_t)reply[2] << 8 |
                      (uint32_t)reply[3] << 16 | (uint32_t)reply[4] << 24;
    if (length != size - 5) return BAD_REPLY;
    Bytes msg = {reply + 5, length};
    if (tx->command != GET_DATA) return decode_variables(tx, msg, base);
    if (!decode_data(msg, &tx->read_status, &tx->read_remaining)) return BAD_REPLY;
    tx->read_size = (uint32_t)tx->read_remaining.size;
    return copy_read_data(tx, base);
}

static int finish_request(Transaction* tx, uint8_t* base, int wait)
{
    if (!tx->job || tx->result != BUSY) return 1;
    const uint8_t* reply;
    size_t size;
    if (!rpcn_job_result(tx->job, wait, &reply, &size)) return 0;
    tx->result = handle_reply(tx, reply, size, base);
    if (tx->command == GET_DATA || tx->command == SET_DATA)
        fprintf(stderr, "[TUS] %s slot %u result=0x%08x\n",
                tx->command == GET_DATA ? "Read" : "Write", tx->slot, tx->result);
    if (tx->result & 0x80000000u || !tx->read_remaining.size) release_reply(tx);
    return 1;
}

#define ARG(n) ((uint32_t)ctx->r[n])

static uint32_t get_data(Transaction* tx, PPUContext* ctx, uint8_t* base, uint64_t size,
                         const char* npid)
{
    if (ARG(7) != DATA_STATUS_SIZE || !guest_range(size, ARG(6), DATA_STATUS_SIZE) ||
        (ARG(9) && !guest_range(size, ARG(8), ARG(9))) || ARG(10)) return INVALID;
    int continue_read = tx->read_remaining.size && tx->slot == ARG(5) &&
                        !strcmp(tx->npid, npid);
    tx->out = ARG(6);
    tx->data_out = ARG(8);
    tx->capacity = ARG(9);
    if (continue_read) {
        tx->result = copy_read_data(tx, base);
        if (!tx->read_remaining.size) release_reply(tx);
        return 0;
    }
    clear_work(tx);
    tx->command = GET_DATA;
    tx->slot = ARG(5);
    strcpy(tx->npid, npid);
    uint8_t packet[64];
    Encoder e = {packet + COMM_ID_SIZE + 4, 0};
    encode_target(&e, npid);
    encode_number(&e, 2, tx->slot);
    return queue_request(tx, packet, e.size);
}

static uint32_t set_data(Transaction* tx, PPUContext* ctx, uint8_t* base, uint64_t size,
                         const char* npid)
{
    uint32_t total = ARG(6), chunk = ARG(7), info = ARG(9), info_length = 0, date = 0;
    uint64_t option_addr = (uint64_t)ARG(1) + 112;
    char author[RPCN_NPID_SIZE] = {0};
    if (total > DATA_MAX) return TOO_LARGE;
    if (!chunk || chunk > total || !guest_range(size, ARG(8), chunk) ||
        option_addr + 8 > size) return INVALID;
    if (info && (ARG(10) != INFO_SIZE || !guest_range(size, info, INFO_SIZE) ||
                 (info_length = PPU_LW(base, info)) > INFO_MAX)) return INVALID;
    if (!read_options(base, size, (uint32_t)PPU_LD(base, (uint32_t)option_addr), &date, author))
        return INVALID;
    if (tx->upload && (tx->upload_size != total || tx->upload_slot != ARG(5) ||
                       strcmp(tx->upload_npid, npid) || chunk > total - tx->uploaded))
        return INVALID;
    release_reply(tx);
    if (!tx->upload) {
        tx->upload = malloc(total);
        if (!tx->upload) return OUT_OF_MEMORY;
        tx->upload_size = total;
        tx->upload_slot = ARG(5);
        strcpy(tx->upload_npid, npid);
    }
    memcpy(tx->upload + tx->uploaded, base + ARG(8), chunk);
    tx->uploaded += chunk;
    tx->result = 0;
    if (tx->uploaded < total) return 0;
    uint8_t* packet = malloc((size_t)total + INFO_MAX + 128);
    if (!packet) {
        clear_work(tx);
        return OUT_OF_MEMORY;
    }
    Encoder e = {packet + COMM_ID_SIZE + 4, 0};
    tx->command = SET_DATA;
    tx->slot = ARG(5);
    encode_target(&e, npid);
    encode_number(&e, 2, tx->slot);
    encode_bytes(&e, 3, tx->upload, total);
    if (info_length) encode_bytes(&e, 4, base + info + 8, info_length);
    encode_options(&e, 5, base, date, author);
    clear_work(tx);
    uint32_t result = queue_request(tx, packet, e.size);
    free(packet);
    return result;
}

static uint32_t variables(Transaction* tx, PPUContext* ctx, uint8_t* base, uint64_t size,
                          unsigned command, const char* npid)
{
    uint8_t packet[COMM_ID_SIZE + 4 + 64 + MAX_SLOTS * 17];
    Encoder e = {packet + COMM_ID_SIZE + 4, 0};
    encode_target(&e, npid);
    uint32_t out = 0, count = 1;
    if (command == ADD_VARIABLE) {
        out = ARG(7);
        uint32_t date = 0;
        char author[RPCN_NPID_SIZE] = {0};
        if ((int32_t)ARG(5) < 0 || ARG(8) != VARIABLE_SIZE ||
            !guest_range(size, out, VARIABLE_SIZE) ||
            !read_options(base, size, ARG(9), &date, author)) return INVALID;
        encode_number(&e, 2, ARG(5));
        encode_number(&e, 3, ctx->r[6]);
        encode_options(&e, 4, base, date, author);
    } else {
        count = command == GET_VARIABLES ? ARG(8) : ARG(7);
        if (!count || count > MAX_SLOTS || !guest_range(size, ARG(5), count * 4))
            return INVALID;
        if (command == GET_VARIABLES) {
            out = ARG(6);
            if (ARG(7) != count * VARIABLE_SIZE || ARG(9) ||
                !guest_range(size, out, count * VARIABLE_SIZE)) return INVALID;
        } else if (ARG(8) || !guest_range(size, ARG(6), count * 8)) {
            return INVALID;
        }
        for (uint32_t i = 0; i < count; i++) {
            uint32_t slot = PPU_LW(base, ARG(5) + i * 4);
            if ((int32_t)slot < 0) return INVALID;
            encode_number(&e, 2, slot);
            if (command == SET_VARIABLES)
                encode_number(&e, 3, PPU_LD(base, ARG(6) + i * 8));
        }
    }
    clear_work(tx);
    tx->command = command;
    tx->count = count;
    tx->out = out;
    tx->variable_delta = command == ADD_VARIABLE ? ctx->r[6] : 0;
    return queue_request(tx, packet, e.size);
}

static uint32_t tus_operation(const char* name, PPUContext* ctx, uint8_t* base, uint64_t size)
{
#define IS(suffix) (!strcmp(name, "sceNpTus" suffix))
    if (IS("Init")) return 0;
    if (IS("Term")) {
        for (size_t i = 0; i < ARRAYSIZE(transactions); i++) clear_work(&transactions[i]);
        memset(transactions, 0, sizeof(transactions));
        memset(titles, 0, sizeof(titles));
        return 0;
    }
    if (IS("CreateTitleCtx")) return create_title(base, size, ARG(3));
    if (IS("DestroyTitleCtx")) return destroy_title(ARG(3));
    if (IS("CreateTransactionCtx")) return create_transaction(ARG(3));

    Transaction* tx = find_transaction(ARG(3));
    if (!tx) return INVALID_ID;
    if (IS("DestroyTransactionCtx") || IS("AbortTransaction")) {
        clear_work(tx);
        if (IS("DestroyTransactionCtx")) tx->id = 0;
        else tx->result = ABORTED;
        return 0;
    }
    if (IS("WaitAsync") || IS("PollAsync")) {
        if (!guest_range(size, ARG(4), 4)) return INVALID;
        if (!finish_request(tx, base, IS("WaitAsync"))) return 1;
        PPU_STW(base, ARG(4), tx->result);
        return 0;
    }
    if (tx->job && tx->result == BUSY) return BUSY;
    char npid[RPCN_NPID_SIZE];
    if (!read_npid(base, size, ARG(4), npid)) return INVALID;
    if (rpcn_status() != RPCN_ONLINE) return NO_LOGIN;

    uint32_t result;
    if (IS("GetData") || IS("GetDataAsync")) {
        if ((int32_t)ARG(5) < 0) return INVALID;
        result = get_data(tx, ctx, base, size, npid);
    } else if (IS("SetData") || IS("SetDataAsync")) {
        if ((int32_t)ARG(5) < 0) return INVALID;
        result = set_data(tx, ctx, base, size, npid);
    } else if (IS("GetMultiSlotVariableAsync")) {
        result = variables(tx, ctx, base, size, GET_VARIABLES, npid);
    } else if (IS("SetMultiSlotVariableAsync")) {
        result = variables(tx, ctx, base, size, SET_VARIABLES, npid);
    } else if (IS("AddAndGetVariableAsync")) {
        result = variables(tx, ctx, base, size, ADD_VARIABLE, npid);
    } else {
        return INVALID;
    }
    if (result || !(IS("SetData") || IS("GetData"))) return result;
    finish_request(tx, base, 1);
    return tx->result;
#undef IS
}

int game_tus_hle(const char* name, PPUContext* ctx, uint8_t* base, uint64_t size)
{
    if (!rpcn_enabled() || !config_get("GameServer", "Url")) return 0;
    AcquireSRWLockExclusive(&tus_lock);
    ctx->r[3] = (uint64_t)(int64_t)(int32_t)tus_operation(name, ctx, base, size);
    ReleaseSRWLockExclusive(&tus_lock);
    return 1;
}

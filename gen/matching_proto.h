#ifndef ACI_MATCHING_PROTO_H
#define ACI_MATCHING_PROTO_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

typedef struct { const uint8_t* data; size_t size; } PbView;
typedef struct { uint8_t* data; size_t size, capacity; int error; } PbWriter;

static inline void pb_raw(PbWriter* w, const void* data, size_t size)
{
    if (size > w->capacity - w->size) {
        w->error = 1;
        return;
    }
    if (size) memcpy(w->data + w->size, data, size);
    w->size += size;
}

static inline void pb_varint(PbWriter* w, uint64_t value)
{
    uint8_t bytes[10];
    size_t n = 0;
    while (value >= 128) {
        bytes[n++] = (uint8_t)(value | 128);
        value >>= 7;
    }
    bytes[n++] = (uint8_t)value;
    pb_raw(w, bytes, n);
}

static inline void pb_number(PbWriter* w, unsigned field, uint64_t value)
{
    if (!value) return;
    pb_varint(w, field * 8);
    pb_varint(w, value);
}

static inline void pb_bytes(PbWriter* w, unsigned field, const void* data, size_t size)
{
    pb_varint(w, field * 8 + 2);
    pb_varint(w, size);
    pb_raw(w, data, size);
}

static inline void pb_message(PbWriter* w, unsigned field, const PbWriter* msg)
{
    if (msg->error) w->error = 1;
    else pb_bytes(w, field, msg->data, msg->size);
}

static inline void pb_wrapped(PbWriter* w, unsigned field, uint32_t value)
{
    uint8_t data[8];
    PbWriter inner = {data, 0, sizeof(data)};
    pb_number(&inner, 1, value);
    pb_message(w, field, &inner);
}

static inline int pb_read_varint(PbView* view, uint64_t* value)
{
    *value = 0;
    for (unsigned shift = 0; shift < 64 && view->size; shift += 7) {
        uint8_t byte = *view->data++;
        view->size--;
        if (shift == 63 && byte > 1) return 0;
        *value |= (uint64_t)(byte & 127) << shift;
        if (!(byte & 128)) return 1;
    }
    return 0;
}

typedef struct {
    PbView bytes;
    uint64_t number;
    unsigned id, wire;
} PbField;

static inline int pb_field(PbView* view, PbField* field)
{
    uint64_t tag, count;
    *field = (PbField){0};
    if (!pb_read_varint(view, &tag) || !(tag >> 3) || tag >> 32) return 0;
    field->id = (unsigned)(tag >> 3);
    field->wire = (unsigned)(tag & 7);
    switch (field->wire) {
    case 0: return pb_read_varint(view, &field->number);
    case 1: count = 8; break;
    case 2: if (!pb_read_varint(view, &count)) return 0; break;
    case 5: count = 4; break;
    default: return 0;
    }
    if (count > view->size) return 0;
    field->bytes = (PbView){view->data, (size_t)count};
    view->data += count;
    view->size -= count;
    return 1;
}

/* Singular fields in a room record. Repeated fields are iterated separately. */
static inline int pb_record(PbView view, PbField* fields, unsigned count)
{
    memset(fields, 0, count * sizeof(*fields));
    while (view.size) {
        PbField field;
        if (!pb_field(&view, &field)) return 0;
        if (field.id < count) fields[field.id] = field;
    }
    return 1;
}

static inline uint64_t pb_unwrap(PbField field)
{
    PbField fields[2];
    return pb_record(field.bytes, fields, 2) ? fields[1].number : 0;
}

#endif

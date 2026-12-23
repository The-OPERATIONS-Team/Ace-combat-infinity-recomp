#ifndef ACI_GAME_MATCHING_H
#define ACI_GAME_MATCHING_H

#include "ppu_runtime.h"

typedef struct {
    uint32_t callback, argument, context, request, event, key, error, size;
    uint64_t room;
    uint16_t member;
} MatchingEvent;

int game_matching_hle(const char* name, PPUContext* ctx, uint8_t* base, uint64_t size);
int game_matching_poll(MatchingEvent* event);

#endif

#ifndef ACI_GAME_TUS_H
#define ACI_GAME_TUS_H

#include "ppu_runtime.h"

int game_tus_hle(const char* name, PPUContext* ctx, uint8_t* base, uint64_t size);

#endif

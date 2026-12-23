#pragma once

#include "ppu_runtime.h"

int game_http_hle(const char* name, PPUContext* ctx, uint8_t* base, uint64_t size);

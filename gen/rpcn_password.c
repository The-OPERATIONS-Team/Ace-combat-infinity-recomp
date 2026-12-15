#include "rpcn_password.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <string.h>

enum { SHA3_RATE = 136, SHA3_SIZE = 32, KECCAK_LANES = 25 };

static uint64_t rotate_left(uint64_t lane, unsigned count)
{
    return (lane << count) | (lane >> (64 - count));
}

/* Keccak-f[1600], as used by SHA3-256 in FIPS 202. */
static void keccak(uint64_t state[KECCAK_LANES])
{
    static const uint64_t round_constants[] = {
        0x0000000000000001ull, 0x0000000000008082ull, 0x800000000000808aull, 0x8000000080008000ull,
        0x000000000000808bull, 0x0000000080000001ull, 0x8000000080008081ull, 0x8000000000008009ull,
        0x000000000000008aull, 0x0000000000000088ull, 0x0000000080008009ull, 0x000000008000000aull,
        0x000000008000808bull, 0x800000000000008bull, 0x8000000000008089ull, 0x8000000000008003ull,
        0x8000000000008002ull, 0x8000000000000080ull, 0x000000000000800aull, 0x800000008000000aull,
        0x8000000080008081ull, 0x8000000000008080ull, 0x0000000080000001ull, 0x8000000080008008ull
    };
    static const unsigned rotation[] = {
         1,  3,  6, 10, 15, 21, 28, 36, 45, 55,  2, 14,
        27, 41, 56,  8, 25, 43, 62, 18, 39, 61, 20, 44
    };
    static const unsigned destination[] = {
        10,  7, 11, 17, 18,  3,  5, 16,  8, 21, 24,  4,
        15, 23, 19, 13, 12,  2, 20, 14, 22,  9,  6,  1
    };
    for (unsigned round = 0; round < ARRAYSIZE(round_constants); round++) {
        uint64_t columns[5];
        for (unsigned x = 0; x < 5; x++)
            columns[x] = state[x] ^ state[x+5] ^ state[x+10] ^ state[x+15] ^ state[x+20];
        for (unsigned x = 0; x < 5; x++) {
            uint64_t delta = columns[(x+4)%5] ^ rotate_left(columns[(x+1)%5], 1);
            for (unsigned y = 0; y < KECCAK_LANES; y += 5) state[y+x] ^= delta;
        }
        uint64_t lane = state[1];
        for (unsigned i = 0; i < ARRAYSIZE(rotation); i++) {
            unsigned at = destination[i];
            uint64_t saved = state[at];
            state[at] = rotate_left(lane, rotation[i]);
            lane = saved;
        }
        for (unsigned y = 0; y < KECCAK_LANES; y += 5) {
            memcpy(columns, state + y, sizeof(columns));
            for (unsigned x = 0; x < 5; x++)
                state[y+x] ^= ~columns[(x+1)%5] & columns[(x+2)%5];
        }
        state[0] ^= round_constants[round];
    }
}

static void absorb(uint64_t state[KECCAK_LANES], const unsigned char block[SHA3_RATE])
{
    /* The runtime targets little-endian Windows. Read unaligned lanes via memcpy. */
    for (unsigned i = 0; i < SHA3_RATE / 8; i++) {
        uint64_t lane;
        memcpy(&lane, block + i * 8, 8);
        state[i] ^= lane;
    }
    keccak(state);
}

static void sha3_finish(uint64_t state[KECCAK_LANES], const unsigned char* data, size_t size,
                        unsigned char digest[SHA3_SIZE])
{
    while (size >= SHA3_RATE) {
        absorb(state, data);
        data += SHA3_RATE;
        size -= SHA3_RATE;
    }
    unsigned char* bytes = (unsigned char*)state;
    for (size_t i = 0; i < size; i++) bytes[i] ^= data[i];
    bytes[size] ^= 0x06;
    bytes[SHA3_RATE - 1] ^= 0x80;
    keccak(state);
    memcpy(digest, state, SHA3_SIZE);
}

static void hmac(const uint64_t inner[KECCAK_LANES], const uint64_t outer[KECCAK_LANES],
                 const unsigned char* data, size_t size, unsigned char digest[SHA3_SIZE])
{
    uint64_t state[KECCAK_LANES];
    memcpy(state, inner, sizeof(state));
    sha3_finish(state, data, size, digest);
    memcpy(state, outer, sizeof(state));
    sha3_finish(state, digest, SHA3_SIZE, digest);
    SecureZeroMemory(state, sizeof(state));
}

void rpcn_derive_password(const char* password, char derived[RPCN_PASSWORD_SIZE])
{
    /* RPCN uses a single PBKDF2-HMAC-SHA3-256 block, encoded as uppercase hex. */
    static const unsigned char salt_block[] = "No matter where you go, everybody's connected.\0\0\0\1";
    static const char hex[] = "0123456789ABCDEF";
    uint64_t inner[KECCAK_LANES] = {0}, outer[KECCAK_LANES] = {0};
    unsigned char key[SHA3_RATE] = {0};
    size_t length = strlen(password);
    if (length > sizeof(key)) {
        uint64_t state[KECCAK_LANES] = {0};
        sha3_finish(state, (const unsigned char*)password, length, key);
        SecureZeroMemory(state, sizeof(state));
    } else {
        memcpy(key, password, length);
    }
    for (unsigned i = 0; i < sizeof(key); i++) key[i] ^= 0x36;
    absorb(inner, key);
    for (unsigned i = 0; i < sizeof(key); i++) key[i] ^= 0x36 ^ 0x5c;
    absorb(outer, key);
    SecureZeroMemory(key, sizeof(key));

    unsigned char next[SHA3_SIZE], digest[SHA3_SIZE];
    hmac(inner, outer, salt_block, sizeof(salt_block)-1, next);
    memcpy(digest, next, sizeof(digest));
    for (unsigned iteration = 1; iteration < 200000; iteration++) {
        hmac(inner, outer, next, sizeof(next), next);
        for (unsigned i = 0; i < SHA3_SIZE; i++) digest[i] ^= next[i];
    }
    for (unsigned i = 0; i < SHA3_SIZE; i++) {
        derived[i*2] = hex[digest[i] >> 4];
        derived[i*2+1] = hex[digest[i] & 15];
    }
    derived[RPCN_PASSWORD_SIZE-1] = '\0';
    SecureZeroMemory(next, sizeof(next));
    SecureZeroMemory(digest, sizeof(digest));
    SecureZeroMemory(inner, sizeof(inner));
    SecureZeroMemory(outer, sizeof(outer));
}

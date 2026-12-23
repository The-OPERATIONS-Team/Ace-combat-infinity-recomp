#ifndef ACI_GAME_P2P_H
#define ACI_GAME_P2P_H
#include "ppu_runtime.h"

typedef struct {
    uint32_t ip, mapped_ip, rtt;
    uint16_t port, mapped_port, status;
    char npid[17];
} PeerInfo;

void p2p_start(uintptr_t tcp, uint64_t user, const char* npid);
void p2p_stop(void);
void p2p_tick(void);
void p2p_reset(void);
void p2p_join(uint16_t id, const char* npid, const uint8_t ip[4], uint16_t port);
void p2p_leave(uint16_t id);
int p2p_event(uint16_t* member, uint32_t* error);
int p2p_info(uint16_t id, PeerInfo* info);
int p2p_socket(const char* name, PPUContext* ctx, uint8_t* base, uint64_t size, uint32_t error_addr);
typedef struct {
    uint32_t callback, context, connection, event, error, argument;
    int uses_loopback;
} SignalEvent;
int signaling_hle(const char* name, PPUContext* ctx, uint8_t* base, uint64_t size);
int signaling_poll(SignalEvent* event);
void signaling_helper(const uint8_t* data, size_t size);
#endif

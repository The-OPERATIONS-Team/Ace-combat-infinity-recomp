#include <windows.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "game_matching.h"
#include "rpcn.h"
#include "game_p2p.h"
#include "config.h"

static uint8_t guest[262144];
static unsigned ctx_id, disconnects;
static uint64_t call(const char* suffix, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    char name[96];
    snprintf(name, sizeof(name), "sceNpMatching2%s", suffix);
    PPUContext ctx = {0};
    ctx.r[3] = a; ctx.r[4] = b; ctx.r[5] = c; ctx.r[6] = d;
    assert(game_matching_hle(name, &ctx, guest, sizeof(guest)));
    return ctx.r[3];
}
static MatchingEvent event(unsigned code)
{
    for (int i = 0; i < 500; i++) {
        MatchingEvent e;
        if (game_matching_poll(&e)) {
            if (e.event == 0x5101 && code == 0x1102) {
                assert(e.error == 0x8002a810 && e.member);
                assert(++disconnects == 1);
                continue;
            }
            if (e.event != code || e.error) {
                fprintf(stderr, "Expected %x got %x error %x\n", code, e.event, e.error);
                exit(1);
            }
            printf("event %04x room %llu size %u\n", code, (unsigned long long)e.room, e.size);
            if (e.key) assert(call("GetEventData",ctx_id,e.key,0x1000, sizeof(guest)-0x1000)==e.size);
            return e;
        }
        Sleep(20);
    }
    fprintf(stderr, "No event %x\n",code);
    exit(1);
}
static void request(const char* name)
{
    uint32_t result = (uint32_t)call(name,ctx_id,0x200,0x100,0x180);
    if (result) fprintf(stderr,"%s error %x\n",name,result);
    assert(!result);
}
static int net(const char* name, unsigned a, unsigned b, unsigned c, unsigned d, unsigned e, unsigned f)
{
    PPUContext ctx = {0};
    ctx.r[3]=a; ctx.r[4]=b; ctx.r[5]=c; ctx.r[6]=d; ctx.r[7]=e; ctx.r[8]=f;
    assert(p2p_socket(name,&ctx,guest,sizeof(guest),0x700));
    return (int)ctx.r[3];
}

static unsigned signal_ctx;
static uint32_t signal_call(const char* op, unsigned a, unsigned b, unsigned c)
{
    PPUContext ctx = {0};
    ctx.r[3]=signal_ctx; ctx.r[4]=a; ctx.r[5]=b; ctx.r[6]=c; ctx.r[7]=0x930;
    assert(signaling_hle(op,&ctx,guest,sizeof(guest)));
    return (uint32_t)ctx.r[3];
}

static unsigned probe_owner(unsigned owner)
{
    assert(owner && !signal_call("sceNpSignalingActivateConnection",owner,0x910,0));
    unsigned id=PPU_LW(guest,0x910);
    assert(id && !signal_call("sceNpSignalingGetConnectionStatus",id,0x914,0x918));
    SignalEvent e={0};
    for (int i=0; i<250 && !signaling_poll(&e); i++) Sleep(20);
    assert(e.event==1 && e.connection==id && e.context==signal_ctx && e.callback==8 && e.argument==9);
    assert(!signal_call("sceNpSignalingGetConnectionStatus",id,0x914,0x918));
    assert(PPU_LW(guest,0x914)==2 && PPU_LW(guest,0x918)==0x7f000002 && PPU_LH(guest,0x930)==3658);
    assert(!signal_call("sceNpSignalingGetPeerNetInfo",owner,0x920,0));
    e=(SignalEvent){0};
    for (int i=0; i<250 && !signaling_poll(&e); i++) Sleep(20);
    assert(e.event==3 && e.connection==PPU_LW(guest,0x920));
    PPU_STW(guest,0x940,28);
    assert(!signal_call("sceNpSignalingGetPeerNetInfoResult",e.connection,0x940,0));
    assert(PPU_LW(guest,0x944)==0x7f000002 && PPU_LH(guest,0x958)==3658);
    puts("pre-join signaling passed");
    return id;
}

static void exchange(uint64_t room, int host, int fd)
{
    MatchingEvent e = event(0x5102);
    assert(e.room==room && e.member && e.callback==6 && e.argument==7);
    PPUContext ctx = {0};
    ctx.r[3]=ctx_id; ctx.r[4]=room; ctx.r[5]=e.member;
    PPU_STH(guest,0x730,0x59);
    ctx.r[6]=0x730; ctx.r[7]=1;
    const char* local = "sceNpMatching2GetRoomMemberDataInternalLocal";
    assert(game_matching_hle(local,&ctx,guest,sizeof(guest)));
    assert(ctx.r[3]>=24 && ctx.r[3]<=88);
    ctx.r[10]=ctx.r[3]; ctx.r[3]=ctx_id; ctx.r[8]=0x740; ctx.r[9]=0x800;
    assert(game_matching_hle(local,&ctx,guest,sizeof(guest)) && !ctx.r[3]);
    assert(PPU_LH(guest,0x740+56)==e.member && PPU_LW(guest,0x740+72)==0x800);
    assert(PPU_LW(guest,PPU_LW(guest,0x80c))==(host ? 222 : 111));
    ctx.r[3]=ctx_id;
    ctx.r[6]=0x600; ctx.r[7]=0x624; ctx.r[8]=0x622;
    assert(game_matching_hle("sceNpMatching2SignalingGetConnectionStatus",&ctx,guest,sizeof(guest)));
    assert(!ctx.r[3] && PPU_LW(guest,0x600)==2 && PPU_LH(guest,0x622)==3658);
    assert(PPU_LW(guest,0x624)==(host ? 0x7f000003u : 0x7f000002u));
    ctx.r[3]=ctx_id; ctx.r[6]=1; ctx.r[7]=0x610;
    assert(game_matching_hle("sceNpMatching2SignalingGetConnectionInfo",&ctx,guest,sizeof(guest)));
    assert(!ctx.r[3] && PPU_LW(guest,0x610));
    printf("peer %u RTT %u us\n",e.member,PPU_LW(guest,0x610));
    for (int code=4; code<=5; code++) {
        ctx.r[3]=ctx_id; ctx.r[6]=code; ctx.r[7]=0x710;
        assert(game_matching_hle("sceNpMatching2SignalingGetConnectionInfo",&ctx,guest,sizeof(guest)));
        assert(!ctx.r[3] && PPU_LH(guest,0x714)==3658);
        assert(PPU_LW(guest,0x710)==((host == (code==4)) ? 0x7f000003u : 0x7f000002u));
    }
    PPU_STH(guest,0x628,host ? 5001 : 5000);
    puts("datagram peer ready");
    // The other process may still be completing its signaling handshake.
    // Send the first unreliable datagram once both peers are active.
    unsigned wait;
    for (wait = 0; wait < 500; wait++) {
        if (GetFileAttributesA("send-datagrams") != INVALID_FILE_ATTRIBUTES) break;
        Sleep(10);
    }
    assert(wait < 500);
    for (int i=0; i<2; i++) {
        if (i==host) {
            PPU_STW(guest,0x640,0x12340000u+i);
            assert(net("sendto",fd,0x640,4,0,0x620,16)==4);
        } else {
            PPU_STW(guest,0x680,1u<<fd);
            PPU_STD(guest,0x690,4);
            assert(net("socketselect",fd+1,0x680,0,0,0x690,0)==1);
            PPU_STW(guest,0x670,16);
            assert(net("recvfrom",fd,0x640,4,0x80,0x650,0x670)==4);
            assert(PPU_LW(guest,0x640)==0x12340000u+i);
            assert(!memcmp(guest+0x652,guest+0x622,8));
        }
    }
    assert(net("recvfrom",fd,0x640,4,0x80,0,0)==-1 && PPU_LW(guest,0x700)==35);
    assert(!net("socketclose",fd,0,0,0,0,0));
    puts("duplex UDP passed");

    int stream=net("socket",2,10,0,0,0,0);
    assert(stream>=0);
    PPU_STH(guest,0x622,5010);
    PPU_STH(guest,0x628,3658);
    if (host) {
        assert(!net("bind",stream,0x620,16,0,0,0));
        assert(!net("listen",stream,4,0,0,0,0));
        int listener=stream;
        for (int i=0; i<300; i++) {
            stream=net("accept",listener,0,0,0,0,0);
            if (stream>=0) break;
            Sleep(10);
        }
        assert(stream>=0);
        assert(!net("socketclose",listener,0,0,0,0,0));
    } else assert(!net("connect",stream,0x620,16,0,0,0));
    for (int dir=0;dir<2;dir++) {
        if (dir==host) {
            memset(guest+0x4000,33+dir,2801);
            assert(net("send",stream,0x4000,2801,0,0,0)==2801);
        } else {
            int got=0;
            for (int i=0; i<300 && got<2801; i++) {
                int n=net("recv",stream,0x4000+got,200,0,0,0);
                if (n>0) got+=n;
                else Sleep(10);
            }
            assert(got==2801);
            for (int i=0;i<got;i++) assert(guest[0x4000+i]==33+dir);
        }
    }
    if (host) Sleep(500);
    assert(!net("socketclose",stream,0,0,0,0,0));
    puts("duplex stream passed");
}

int main(int argc, char** argv)
{
    assert((argc == 2 || argc == 3) && config_load());
    setvbuf(stdout,NULL,_IONBF,0);
    rpcn_start();
    for (int i=0; i<500 && rpcn_status()==RPCN_CONNECTING; i++) Sleep(20);
    assert(rpcn_status()==RPCN_ONLINE);
    memcpy(guest+0x40,"NPWR04428",9);
    assert(!call("CreateContext",0,0x40,0,0x80));
    ctx_id=PPU_LH(guest,0x80);
    assert(!call("RegisterContextCallback",ctx_id,4,5,0));
    assert(!call("RegisterRoomEventCallback",ctx_id,4,5,0));
    assert(!call("ContextStartAsync",ctx_id,0,0,0));
    event(0x6f02);
    assert(call("GetServerIdListLocal",ctx_id,0x80,8,0)>0);
    PPU_STW(guest,0x100,4);
    PPU_STH(guest,0x200,PPU_LH(guest,0x80));
    request("GetWorldInfoList"); event(2);
    unsigned world=PPU_LW(guest,PPU_LW(guest,0x1000));
    assert(world == 65537);
    memset(guest+0x200,0,112);
    uint64_t room;
    signal_ctx=0x980;
    assert(!signal_call("sceNpSignalingCreateCtx",8,9,0x900));
    signal_ctx=PPU_LW(guest,0x900);
    assert(signal_ctx && !signal_call("sceNpSignalingAddExtendedHandler",10,11,0));
    PPU_STW(guest,0x940,24);
    assert(!signal_call("sceNpSignalingGetLocalNetInfo",0x940,0,0));
    assert(PPU_LW(guest,0x944)==(!strcmp(argv[1],"host") ? 0x7f000002 : 0x7f000003));
    int fd=net("socket",2,6,0,0,0,0);
    assert(fd>=0);
    PPU_STH(guest,0x522,3658);
    PPU_STH(guest,0x528,!strcmp(argv[1],"host") ? 5000 : 5001);
    assert(!net("bind",fd,0x520,16,0,0,0));
    assert(!call("RegisterSignalingCallback",ctx_id,6,7,0));
    PPU_STH(guest,0x490,0x59);
    PPU_STW(guest,0x494,0x4a0);
    PPU_STW(guest,0x498,4);
    if (!strcmp(argv[1],"host")) {
        PPU_STW(guest,0x25c,0x490);
        PPU_STW(guest,0x260,1);
        PPU_STW(guest,0x4a0,111);
        PPU_STW(guest,0x200,world);
        PPU_STW(guest,0x210,4);
        PPU_STW(guest,0x220,0x400);
        PPU_STW(guest,0x224,1);
        PPU_STH(guest,0x400,0x4c);
        PPU_STW(guest,0x404,42);
        if (argc == 2) PPU_STW(guest,0x268,0x480);
        guest[0x480]=1;
        request("CreateJoinRoom"); event(0x101);
        unsigned internal=PPU_LW(guest,0x1000);
        room=PPU_LD(guest,internal+16);
        assert(room && PPU_LW(guest,internal+40)==1 && PPU_LW(guest,internal+44));
        printf("host ready %llu\n",(unsigned long long)room);
        assert(event(0x1101).room==room);
        unsigned joined=PPU_LW(guest,0x1000);
        assert(joined && PPU_LH(guest,joined+56));
        exchange(room,1,fd);
        assert(event(0x1102).room==room);
        MatchingEvent dead;
        if (game_matching_poll(&dead)) {
            assert(dead.event==0x5101 && dead.error==0x8002a810 && dead.member);
            assert(++disconnects == 1);
        }
        assert(disconnects == 1);
    } else {
        PPU_STW(guest,0x200,3);
        PPU_STW(guest,0x204,world);
        PPU_STW(guest,0x210,1);
        PPU_STW(guest,0x214,20);
        PPU_STW(guest,0x220,0x440);
        PPU_STW(guest,0x224,1);
        PPU_STW(guest,0x230,0x450);
        PPU_STW(guest,0x234,1);
        PPU_STH(guest,0x450,0x4c);
        guest[0x440]=1;
        PPU_STH(guest,0x444,0x4c);
        PPU_STW(guest,0x448,42);
        request("SearchRoom"); event(0x106);
        assert(PPU_LW(guest,0x1008)==1);
        unsigned external=PPU_LW(guest,0x100c);
        unsigned conn=probe_owner(PPU_LW(guest,external+48));
        room=PPU_LD(guest,external+24);
        assert(room && PPU_LH(guest,external+38)==1);
        assert(PPU_LW(guest,external+68)==1);
        assert(PPU_LW(guest,PPU_LW(guest,external+64)+4)==42);
        memset(guest+0x200,0,112);
        PPU_STD(guest,0x200,room);
        PPU_STW(guest,0x210,0x490);
        PPU_STW(guest,0x214,1);
        PPU_STW(guest,0x4a0,222);
        request("JoinRoom"); event(0x102);
        unsigned internal=PPU_LW(guest,0x1000);
        assert(PPU_LD(guest,internal+16)==room);
        assert(PPU_LW(guest,internal+40)==2 && PPU_LW(guest,internal+44) && PPU_LW(guest,internal+48));
        assert(!signal_call("sceNpSignalingDeactivateConnection",conn,0,0));
        exchange(room,0,fd);
        request("GetRoomDataInternal"); event(0x10a);
        assert(PPU_LW(guest,PPU_LW(guest,0x1000)+40)==2);
    }
    memset(guest+0x200,0,112);
    PPU_STD(guest,0x200,room);
    request("LeaveRoom"); event(0x103);
    assert(PPU_LD(guest,0x1000)==room);
    assert(!signal_call("sceNpSignalingDestroyCtx",0,0,0));
    puts("PASS");
    return 0;
}

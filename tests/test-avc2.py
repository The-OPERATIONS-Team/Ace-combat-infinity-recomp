"""Run test-avc2.py GENERATED_DIR CLANG in a Windows developer shell."""
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
gen = Path(sys.argv[1])
runtime = (root/'gen/ppu_rt.c').read_text(encoding='utf-8')
guest = next(s for path in gen.glob('ppc_func_*.c')
             if 'void sub_75d4b8(' in (s := path.read_text()))
code = r'''
#include <windows.h>
#include <assert.h>
#include <stdio.h>
#include "ppu_runtime.h"
#undef PPU_CURFN
#define PPU_CURFN(x) ((void)0)
#define R(n) ctx->r[n]
#define IS(x) (!strcmp(name,x))
static CRITICAL_SECTION g_lock;
static uint8_t mem[65536];
static void sysutil_call_guest(uint32_t opd,uint64_t event,uint64_t param,uint64_t arg);
'''
code += runtime[runtime.index('enum { AVC2_LOADED'):runtime.index('static int rtc_valid_date')]
for fn in ('75efb8','75d304','75f4c4','75d370','75f0b4'):
    code += 'void sub_'+fn+'(PPUContext* c,uint8_t* b){abort();}\n'
for fn in ('75d3f4','75f2fc','75d4b8','75d7a0'):
    start = guest.index('void sub_'+fn+'(')
    code += guest[start:guest.index('\n}', start)+2]+'\n'
code += r'''
static int delivered;
static void sysutil_call_guest(uint32_t opd,uint64_t event,uint64_t param,uint64_t arg){
    assert(opd==64 && param==0 && arg==1024);
    PPUContext call={0};
    call.r[1]=60000; call.r[3]=event; call.r[4]=param; call.r[5]=arg;
    sub_75d4b8(&call,mem);
    delivered++;
}
static void request(const char* name){
    PPUContext call={0};
    call.r[5]=64; call.r[6]=1024;
    assert(avc2_request(name,&call) && !call.r[3]);
}
#define STATE PPU_LW(mem,1040)
int main(void){
    InitializeCriticalSection(&g_lock);
    PPUContext call={0};
    call.r[1]=60000; call.r[3]=1024;
    request("cellSysutilAvc2LoadAsync");
    PPU_STW(mem,1040,7);
    PPU_STW(mem,1044,0xe);
    sub_75d7a0(&call,mem);
    assert(STATE==24 && PPU_LW(mem,1044)==0x10e && !delivered);
    avc2_dispatch(); assert(STATE==25);
    PPU_STW(mem,1040,26);
    request("cellSysutilAvc2UnloadAsync");
    avc2_dispatch(); assert(STATE==27);
    PPU_STW(mem,1040,7); PPU_STW(mem,1044,0xf);
    request("cellSysutilAvc2LoadAsync");
    avc2_dispatch(); assert(STATE==8);
    PPU_STW(mem,1040,12);
    request("cellSysutilAvc2JoinChatRequest");
    avc2_dispatch(); assert(STATE==13);
    PPU_STW(mem,1040,21); PPU_STW(mem,1044,0x140);
    request("cellSysutilAvc2LeaveChatRequest");
    avc2_dispatch(); assert(STATE==22);
    PPU_STW(mem,1040,26);
    request("cellSysutilAvc2UnloadAsync");
    avc2_dispatch(); assert(STATE==27);
    avc2_dispatch(); assert(delivered==6);
    puts("AVC2 host teardown and repeated chat callbacks passed");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp)/'test.c'
    src.write_text(code)
    exe = src.with_suffix('.exe')
    subprocess.run([sys.argv[2],'-O1','-I'+str(root/'gen'),src,'-o',exe],check=True)
    subprocess.run([exe],check=True,timeout=10)

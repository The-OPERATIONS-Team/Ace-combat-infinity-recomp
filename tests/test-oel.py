"""Run test-oel.py GENERATED_DIR CLANG in a Windows developer shell."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
runtime = (root / 'gen/ppu_rt.c').read_text(encoding='utf-8')
code = r"""
#include <assert.h>
#include "ppu_runtime.h"
#include "settings.h"
#include "config.h"
#include "menu.h"
"""
code += runtime[runtime.index('int ppu_oel_debug('):runtime.index('int ppu_acipatch(')]
# Exercise the actual lifted instructions without loading the game or any save.
blocks = {}
for path in Path(sys.argv[1]).glob('ppc_func_*.c'):
    source = path.read_text()
    if not any(s in source for s in ('ppu_oel_debug(', 'ppu_campaign_cleared(', 'ppu_long_missions(')):
        continue
    for match in re.finditer(r'^loc_([a-f0-9]+):\n +/\* [^\n]+\*/\n(.*?)(?=^loc_|^})', source, re.M | re.S):
        blocks[match[1]] = match[2]

code += r"""
static double timer(int alternate, int flag) {
    PPUContext state = {0}, *ctx = &state;
    uint8_t base[128] = {0};
    PPU_STFS(base,84,360.f);
    ctx->f[0]=10;
    ctx->f[13]=60;
    ppu_setcrf_s(ctx,7,flag,0);
"""
code += blocks['2a33ac'] + 'if (alternate) {\n' + blocks['2a36f4']
code += '} else {\n' + blocks['2a33d0'] + '} return ctx->f[31]; loc_2a3674: return -1; }\n'
for pc in ('e19f0','e1190','e1bb4','e1a6c','127530','12759c','127640'):
    # Original guest calls return a sentinel when overrides are disabled.
    block = re.sub(r'sub_\w+\(ctx, base\);', 'ctx->r[3]=0;', blocks[pc])
    code += 'static int check_'+pc+'(void){PPUContext state={0}, *ctx=&state;\n'
    code += block+'return (int)ctx->r[3];}\n'
code += r"""
int main(int argc, char** argv) {
    assert(config_load());
    int first=argc==1;
    assert(check_e19f0()==first && check_e1190()==first);
    assert(check_e1bb4()==first && check_e1a6c()==first);
    assert(check_127530()==8*first && check_12759c()==first && check_127640()==first);
    assert(settings_get(SETTING_LONG_MISSIONS)==!first);
    if(!first) return 0;
    assert(timer(0,0)==360 && timer(1,0)==600 && timer(0,1)==-1);
    menu_init();
    menu_input(MENU_TOGGLE);
    menu_input(MENU_PREVIOUS);
    assert(menu_image(MENU_FOR_WINDOW,720)->pixels);
    menu_input(MENU_SELECT);
    assert(timer(0,0)==1800 && timer(1,0)==1800 && timer(0,1)==1800);
    menu_input(MENU_LEFT);
    assert(timer(0,0)==360 && timer(1,0)==600);
    menu_input(MENU_RIGHT);
    menu_input(MENU_CLOSE);
    assert(!menu_is_open());
}
"""
with tempfile.TemporaryDirectory() as temp:
    folder = Path(temp)
    src, exe, ini = folder/'probe.c', folder/'probe.exe', folder/'config.ini'
    src.write_text(code)
    subprocess.run([sys.argv[2], '-Igen', '-Irsx', '-march=x86-64-v3', src,
                    'gen/config.c', 'gen/settings.c', 'rsx/menu.c', '-lgdi32', '-luser32',
                    '-o', exe], cwd=root, check=True)
    ini.write_text('[Game]\nFuel = 6\n[Video]\nShowFps = 1\n')
    subprocess.run([exe], cwd=folder, check=True)
    saved = ini.read_text()
    assert 'ShowFps = 1' in saved and 'Fuel = 6' in saved
    ini.write_text(saved.replace('[Game]', '[Game]\nCampaignCleared = 0\nOelDebug = 0'))
    subprocess.run([exe, 'reload'], cwd=folder, check=True)
    print('OEL callbacks, timer paths, F4 controls and config persistence passed')

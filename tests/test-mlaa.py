"""Run python tests/test-mlaa.py GENERATED_TASK_C CLANG in a developer shell."""
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "tools"))
import mlaa

task, clang = sys.argv[1:]
original = Path(task).read_text()
# Reconstruct the plain sparse body if the input was already specialized.
full, sparse = original.split(mlaa.ENTRY)
full = full.split("static __attribute__((noinline)) void mlaa_")[0]
for start, end, counter in mlaa.LOOPS:
    block = full[full.index(f"loc_{start:x}:"):full.index(f"loc_{end+4:x}:")]
    sparse = sparse.replace(f"loc_{start:x}: mlaa_{start:x}(c);\n", block)
plain = full + mlaa.ENTRY + sparse
optimized = mlaa.specialize(plain)
assert optimized.startswith(full)
assert optimized.count("void mlaa_") == len(mlaa.LOOPS)
assert mlaa.specialize(optimized) == optimized
for change in ("goto loc_7f4c;", "spu_wrch(c,0,0);", "return;"):
    unsafe = plain.replace(mlaa.ENTRY, mlaa.ENTRY + "\n" + change) if change.startswith("goto") else (
        plain.replace("loc_7f4c: ", "loc_7f4c: " + change))
    assert mlaa.specialize(unsafe) == unsafe

code = '#include "spu_runtime.h"\n#include <stdio.h>\n#include <stdlib.h>\n'
code += optimized[len(full):optimized.index(mlaa.ENTRY)]
cases = ""
for start, end, counter in mlaa.LOOPS:
    loop = full[full.index(f"loc_{start:x}:"):full.index(f"loc_{end+4:x}:")]
    code += f"static void ref_{start:x}(SPUContext* c){{\n{loop}}}\n"
    step = 1 if counter == 21 else 4
    cases += f"check(ref_{start:x}, mlaa_{start:x}, {counter}, {step});\n"
code+="""
static _Alignas(16) unsigned char ls[2][262144];
static unsigned seed=777;
static unsigned next(void){seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;return seed;}
static void check(void (*ref)(SPUContext*),void (*fast)(SPUContext*),int reg,int step){
    SPUContext a={0},b;
    for(unsigned i=0;i<sizeof ls[0];i++)ls[0][i]=next();
    for(int n=0;n<1024;n++){
        for(int j=0;j<128;j++)for(int k=0;k<4;k++)a.r[j].w[k]=next();
        if(n%4==0) for(int j=0;j<128;j++)a.r[j].w[0]=n%8?0x3fff0:0;
        a.r[reg].w[0]=(1+n%128)*step;
        b=a;a.ls=ls[0];b.ls=ls[1];
        memcpy(b.ls,a.ls,sizeof ls[0]);
        ref(&a);fast(&b);
        if(memcmp(a.r,b.r,sizeof a.r)||memcmp(a.ls,b.ls,sizeof ls[0]))abort();
    }
    printf("counter r%d OK\\n",reg);
}
int main(void){
"""+cases+'}\n'

with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp, "check.c")
    exe = Path(tmp, "check.exe")
    src.write_text(code)
    subprocess.run([clang, "-O2", "-march=x86-64-v3", "-I", root / "gen",
                    src, "-o", exe], check=True)
    subprocess.run([exe], check=True)

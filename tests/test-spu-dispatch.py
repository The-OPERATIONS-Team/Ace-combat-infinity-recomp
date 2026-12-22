"""Run from a developer shell with python tests/test-spu-dispatch.py SPU_LIFT CLANG."""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
lift, clang = sys.argv[1:]
with tempfile.TemporaryDirectory() as folder:
    work = Path(folder)
    # il r2,1 / bi r3 / il r2,9 / ai r2,r2,5 / ai r2,r2,2
    words = [0x40800082, 0x35000180, 0x40800482, 0x1c014102, 0x1c008102]
    (work / "task.bin").write_bytes(struct.pack(">5I", *words))
    subprocess.run([lift, work / "task.bin", work / "task.c", "spu_task_a",
                    "--raw", "0x3000", "0x3000"], check=True)
    (work / "check.c").write_text("""
#include "task.c"
#include <assert.h>
int main(void) {
    SPUContext c = {0};
    /* Indirect jump into a block must skip the second il. */
    c.r[3].w[0] = 0x300c;
    spu_task_a(&c);
    assert(c.r[2].w[0] == 8 && c.pc == 0x3014);
    /* Resume at the same instruction through a relocated PC. */
    c.pc = 0x500c;
    c.pc_bias = 0x2000;
    spu_task_a(&c);
    assert(c.r[2].w[0] == 15 && c.pc == 0x3014);
    /* Normal branch continuation must still execute the second il. */
    c.pc = 0x3008;
    spu_task_a(&c);
    assert(c.r[2].w[0] == 16 && c.pc == 0x3014);
}
""")
    subprocess.run([clang, "-O2", "-I", root / "gen", work / "check.c",
                    "-o", work / "check.exe"], check=True)
    subprocess.run([work / "check.exe"], check=True)

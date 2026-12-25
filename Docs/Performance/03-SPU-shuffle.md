# 03. SPU SHUFB in host byte order

## Implementation

[spu_shufb](../../gen/spu_runtime.h) selects each output byte from two 16-byte registers or emits a constant. The original SSE4.1 path reversed the bytes of every 32-bit word in both input vectors and the control register, then reversed the result. The replacement keeps controls and outputs in host order. XOR with 3 maps the source index within its 32-bit word. Bit 4 still selects the input register.

PSHUFB zeroes lanes when the control byte has bit 7 set. A second shuffle uses the upper three control bits to generate the required constant for these lanes. Masking the shifted value with 7 prevents neighboring bytes from influencing the lookup. An OR combines the two disjoint results. All inputs are loaded before writing the destination.

| Control byte | Output |
| --- | --- |
| 00–7F | Source byte selected by the low five bits |
| 80–BF | 00 |
| C0–DF | FF |
| E0–FF | 80 |

## Validation

From a Clang developer shell at the repository root, compile [the differential test](../../tests/spu-shufb.c) with each target. It returns zero on success.

~~~powershell
clang -O2 -march=x86-64-v3 -Igen tests/spu-shufb.c -o Build/Temp/shuf-simd.exe
./Build/Temp/shuf-simd.exe
clang -O2 -march=x86-64 -Igen tests/spu-shufb.c -o Build/Temp/shuf-scalar.exe
./Build/Temp/shuf-scalar.exe
~~~

Both passed. Each build checks 2,048 vectors with every selector at every output position, distinct or shared source registers and destinations overlapping each input. The portable scalar implementation is unchanged.

## Main-menu comparison

A temporary timing build alternated the original and revised SHUFB in the hot path of spu_task_a. Both variants used sparse dispatch. The rest of the runtime stayed fixed at below-normal worker priority. The production header applies the same operation to all SSE4.1 callers.

NPUB31347, 2x rendering, 240 FPS cap, Online Co-op highlighted after notices closed. Each block contained 256 flip intervals. Timing excluded the first six intervals per block. Process CPU and acquisition wait figures cover whole blocks.

| Variant | Frames | Mean ms | Median ms | P95 ms | P99 ms | Acquire ms | FPS | CPU cores |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Original | 6,000 | 10.319 | 10.126 | 12.223 | 14.350 | 4.337 | 96.91 | 6.943 |
| Host order | 6,000 | 10.142 | 10.027 | 12.102 | 14.411 | 4.174 | 98.60 | 6.940 |

Mean time fell by 0.177 ms (1.7%). The initial 4,000 intervals per variant showed a 0.684 ms P99 increase. In the next 2,000 intervals the direction reversed. The pooled P99 was 0.061 ms higher. No consistent improvement in P99 is established. These figures describe the isolated task experiment only. Flight and multiplayer remain unmeasured.

To roll back, restore the previous implementation in gen/spu_runtime.h, synchronize the generated runtime header and rebuild all dependent SPU units.

## Release smoke test

The complete Release build recompiled all dependent SPU units. It reached the same main menu and closed normally. Four consecutive five-second windows after dismissing notices reported 91.8, 92.6, 92.8 and 92.8 flips/s. No MLAA or FIFO timeout was logged. Render time was 4.3–4.4 ms in these windows versus about 3.7 ms in the isolated comparison. This separate run has no paired control and cannot establish an overall Release speedup. Investigate the render-time difference during stage 04.

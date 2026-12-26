/* Build with Clang -O2 -march=x86-64-v3 -Igen. */
#include "spu_runtime.h"
#include <stdio.h>

static SpuReg reference(SpuReg a, SpuReg b, SpuReg control){
    uint8_t left[16], right[16], index[16], result[16];
    SpuReg out;
    spu_get_bytes(&a, left);
    spu_get_bytes(&b, right);
    spu_get_bytes(&control, index);
    for(int i=0; i<16; ++i){
        unsigned v=index[i];
        if(v>=224) result[i]=128;
        else if(v>=192) result[i]=255;
        else if(v>=128) result[i]=0;
        else result[i]=((v&16) ? right : left)[v&15];
    }
    spu_set_bytes(&out, result);
    return out;
}

int main(void){
    for(unsigned seed=0; seed<256; ++seed){
        for(int same=0; same<2; ++same){
            for(int dst=0; dst<4; ++dst){
                SpuReg r[4]={0};
                for(int i=0; i<16; ++i){
                    r[0].b[i]=(uint8_t)(i*7+seed*3);
                    r[1].b[i]=(uint8_t)(255-i*11-seed*5);
                    r[2].b[i]=(uint8_t)(seed+i*53);
                }
                SpuReg expected=reference(r[0],r[!same],r[2]);
                spu_shufb(&r[dst], &r[0], &r[!same], &r[2]);
                if(memcmp(&r[dst], &expected, sizeof expected)){
                    fprintf(stderr,"seed=%u same=%d dst=%d\n",seed,same,dst);
                    return 1;
                }
            }
        }
    }
    return 0;
}

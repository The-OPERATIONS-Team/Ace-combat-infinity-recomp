#include "../gen/ppu_runtime.h"
#include <assert.h>

int main(void){
    uint8_t bytes[16];
    for(int i=0;i<16;i++) bytes[i]=(uint8_t)(i*11+3);
    PPUVec out;
    for(int n=0;n<16;n++){
        ppu_load_partial(&out,bytes,n,0);
        for(int i=0;i<16;i++)
            assert(ppu_vb(&out,i)==(i+n<16?bytes[i+n]:0));
        ppu_load_partial(&out,n?bytes:NULL,n,1);
        for(int i=0;i<16;i++)
            assert(ppu_vb(&out,i)==(i+n>=16?bytes[i+n-16]:0));
    }
    for(int s=0;s<256;s++){
        PPUVec v[4]={0};
        for(int i=0;i<16;i++){
            ppu_vsb(v,i,i+1);
            ppu_vsb(v+1,i,i+17);
            ppu_vsb(v+2,i,(uint8_t)(s+i));
        }
        for(int alias=0;alias<4;alias++){
            PPUVec tmp[4];
            memcpy(tmp,v,sizeof(v));
            ppu_vsldoi(tmp+alias,tmp,tmp+1,s&15);
            for(int i=0;i<16;i++)
                assert(ppu_vb(tmp+alias,i)==1+(s&15)+i);
            memcpy(tmp,v,sizeof(v));
            ppu_vperm(tmp+alias,tmp,tmp+1,tmp+2);
            for(int i=0;i<16;i++)
                assert(ppu_vb(tmp+alias,i)==1+((s+i)&31));
        }
    }
    return 0;
}

#include <immintrin.h>

typedef struct {
    uint32_t nf, nuniq, vmin, vmax;
    const uint32_t* vord;
    const uint16_t* ix16;
    const uint32_t* ix32;
} Geo;
static uint32_t geo_vertex(const Geo* g, uint32_t i){
    return g->vord?g->vord[i]:g->vmin+i;
}

static uint16_t* g_ix_buf[2]; static uint32_t g_ix_cap[2];
static uint16_t* ix_buf(int k, uint32_t need){
    if(need>g_ix_cap[k]){
        uint32_t want=need*2;
        uint16_t* p=realloc(g_ix_buf[k],(size_t)want*2);
        if(!p) return 0;
        g_ix_buf[k]=p; g_ix_cap[k]=want;
    }
    return g_ix_buf[k];
}

static uint32_t expand_prim16(uint32_t prim, const uint16_t* in, uint32_t n, uint16_t* out){
    uint32_t k=0;
    for(uint32_t s=0;s<n;){
        while(s<n&&in[s]==0xffffu) s++;
        uint32_t e=s;
        while(e<n&&in[e]!=0xffffu) e++;
        const uint16_t* r=in+s; uint32_t m=e-s;
        switch(prim){
        case 8:
            for(uint32_t i=0;i+3<m;i+=4){
                out[k++]=r[i]; out[k++]=r[i+1]; out[k++]=r[i+2];
                out[k++]=r[i]; out[k++]=r[i+2]; out[k++]=r[i+3]; }
            break;
        case 9:
            for(uint32_t i=0;i+3<m;i+=2){
                out[k++]=r[i]; out[k++]=r[i+1]; out[k++]=r[i+3];
                out[k++]=r[i]; out[k++]=r[i+3]; out[k++]=r[i+2]; }
            break;
        case 10:
            for(uint32_t i=1;i+1<m;i++){
                out[k++]=r[0]; out[k++]=r[i]; out[k++]=r[i+1]; }
            break;
        }
        s=e;
    }
    return k;
}

static void ix_iota(uint16_t* d, uint32_t from, uint32_t n){
    const __m128i step=_mm_set1_epi16(8);
    __m128i v=_mm_add_epi16(_mm_set1_epi16((short)from),_mm_setr_epi16(0,1,2,3,4,5,6,7));
    uint32_t i=0;
    for(;i+8<=n;i+=8){ _mm_storeu_si128((__m128i*)(d+i),v); v=_mm_add_epi16(v,step); }
    for(;i<n;i++) d[i]=(uint16_t)(from+i);
}

static uint32_t g_vord[1u<<20];

static int geo_build16(uint32_t prim, uint32_t total, Geo* g){
    uint16_t* a=ix_buf(0,total+16);
    if(!a) return 0;
    uint32_t n=0, nv, first;
    if(g_nidx){
        if(((g_rsx.index_dma>>4)&0xf)!=1) return 0;
        uint32_t loc=g_rsx.index_dma&0xf;
        uint32_t iea=resolve(g_rsx.index_addr,loc);
        if(!iea) return -1;
        const uint8_t* ibas=g_base+iea;
        const uint8_t* ilim=guest_limit(iea,loc);
        uint64_t maxii=(ilim>ibas)?(uint64_t)(ilim-ibas)/2:0;
        int rst=g_rsx.restart_en&&g_rsx.restart_idx<=0xffffu;
        const __m128i sw=_mm_setr_epi8(1,0,3,2,5,4,7,6,9,8,11,10,13,12,15,14);
        const __m128i rv=_mm_set1_epi16((short)g_rsx.restart_idx);
        const __m128i en=_mm_set1_epi16(rst?-1:0);
        __m128i lo=_mm_set1_epi16(-1), hi=_mm_setzero_si128();
        uint32_t slo=0xffffu, shi=0;
        for(int i=0;i<g_nidx;){
            uint32_t f0=g_idx[i].first, c=g_idx[i].count;
            for(i++;i<g_nidx&&g_idx[i].first==f0+c;i++) c+=g_idx[i].count;
            if((uint64_t)f0+c>maxii) return 0;
            const uint8_t* p=ibas+(size_t)f0*2;
            uint32_t j=0;
            for(;j+8<=c;j+=8){
                __m128i v=_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(p+j*2)),sw);
                __m128i m=_mm_and_si128(_mm_cmpeq_epi16(v,rv),en);
                lo=_mm_min_epu16(lo,_mm_or_si128(v,m));
                hi=_mm_max_epu16(hi,_mm_andnot_si128(m,v));
                _mm_storeu_si128((__m128i*)(a+n+j),v);
            }
            for(;j<c;j++){
                uint32_t v=((uint32_t)p[j*2]<<8)|p[j*2+1];
                a[n+j]=(uint16_t)v;
                if(rst&&v==g_rsx.restart_idx) continue;
                if(v<slo) slo=v;
                if(v>shi) shi=v;
            }
            n+=c;
        }
        uint16_t t[8];
        _mm_storeu_si128((__m128i*)t,lo); for(int k=0;k<8;k++) if(t[k]<slo) slo=t[k];
        _mm_storeu_si128((__m128i*)t,hi); for(int k=0;k<8;k++) if(t[k]>shi) shi=t[k];
        if(slo>shi) return -1;
        nv=shi-slo+1;
        if(nv>0xfffeu) return 0;
        first=slo+g_rsx.vtx_base_idx;
        if(first+nv<first) return 0;
        const __m128i sub=_mm_set1_epi16((short)slo);
        uint32_t i=0;
        for(;i+8<=n;i+=8){
            __m128i v=_mm_loadu_si128((const __m128i*)(a+i));
            __m128i m=_mm_and_si128(_mm_cmpeq_epi16(v,rv),en);
            _mm_storeu_si128((__m128i*)(a+i),_mm_or_si128(_mm_sub_epi16(v,sub),m));
        }
        for(;i<n;i++)
            a[i]=(rst&&a[i]==g_rsx.restart_idx)?0xffffu:(uint16_t)(a[i]-slo);
    } else {
        uint32_t lo=~0u, hi=0;
        for(int i=0;i<g_narr;i++){
            if(g_arr[i].first<lo) lo=g_arr[i].first;
            if(g_arr[i].first+g_arr[i].count>hi) hi=g_arr[i].first+g_arr[i].count;
        }
        nv=hi-lo;
        if(nv>0xfffeu) return 0;
        first=lo;
        for(int i=0;i<g_narr;i++){
            ix_iota(a+n,g_arr[i].first-lo,g_arr[i].count);
            n+=g_arr[i].count;
        }
    }
    g->vord=0; g->vmin=first; g->vmax=first+nv-1;
    if((uint64_t)nv*2>n&&nv>32){
        static uint8_t mark[65536+16]; static uint16_t vmap[65536];
        memset(mark,0,nv);
        for(uint32_t i=0;i<n;i++) mark[a[i]]=1;
        uint32_t cnt=0, i=0;
        for(;i+16<=nv;i+=16)
            cnt+=(uint32_t)__builtin_popcount((uint32_t)_mm_movemask_epi8(
                _mm_cmpgt_epi8(_mm_loadu_si128((const __m128i*)(mark+i)),_mm_setzero_si128())));
        for(;i<nv;i++) cnt+=mark[i];
        if(nv>cnt+cnt/2){
            uint32_t k=0;
            memset(mark+nv,0,16);
            for(i=0;i<nv;i+=16){
                uint32_t m=(uint32_t)_mm_movemask_epi8(
                    _mm_cmpgt_epi8(_mm_loadu_si128((const __m128i*)(mark+i)),_mm_setzero_si128()));
                while(m){
                    uint32_t o=i+(uint32_t)__builtin_ctz(m); m&=m-1;
                    vmap[o]=(uint16_t)k; g_vord[k++]=first+o;
                }
            }
            vmap[0xffff]=0xffffu;
            for(i=0;i<n;i++) a[i]=vmap[a[i]];
            nv=k; g->vord=g_vord;
        }
    }
    g->nuniq=nv; g->ix16=a; g->ix32=0; g->nf=n;
    if(prim==8||prim==9||prim==10){
        uint16_t* b=ix_buf(1,n*3+16);
        if(!b) return 0;
        g->nf=expand_prim16(prim,a,n,b);
        g->ix16=b;
    }
    return g->nf?1:-1;
}

static int geo_build32(uint32_t prim, uint32_t total, Geo* g){
    uint32_t* raw=tmp_idx(total*4+16);
    if(!raw) return -1;
    uint32_t n=0;
    if(g_nidx){
        uint32_t type=(g_rsx.index_dma>>4)&0xf;
        uint32_t loc=g_rsx.index_dma&0xf;
        uint32_t iea=resolve(g_rsx.index_addr,loc);
        if(!iea) return -1;
        uint32_t rst = g_rsx.restart_en ? g_rsx.restart_idx
                                       : 0xffffffffu;
        uint32_t isz=(type==1)?2u:4u;
        const uint8_t* ilim=guest_limit(iea,loc);
        const uint8_t* ibas=g_base+iea;
        uint64_t maxii=(ilim>ibas)?(uint64_t)(ilim-ibas)/isz:0;
        int oob=0;
        for(int i=0;i<g_nidx&&!oob;i++)
            for(uint32_t j=0;j<g_idx[i].count;j++){
                uint32_t ii=g_idx[i].first+j;
                if((uint64_t)ii>=maxii){
                    static int wn; if(wn++<8)
                        fprintf(stderr,"[RSXD] index array 0x%x runs past guest "
                                "memory at index %u (%llu readable) - draw "
                                "truncated to %u indices\n",
                                iea,ii,(unsigned long long)maxii,n);
                    oob=1; break;
                }
                uint32_t v=(type==1)
                    ? (uint32_t)((g_base[iea+ii*2]<<8)|g_base[iea+ii*2+1])
                    : rd32(iea+ii*4);
                raw[n++]=(g_rsx.restart_en&&v==rst)?0xffffffffu
                                                   :v+g_rsx.vtx_base_idx;
            }
    } else {
        for(int i=0;i<g_narr;i++)
            for(uint32_t j=0;j<g_arr[i].count;j++)
                raw[n++]=g_arr[i].first+j;
    }
    uint32_t* fin=raw; uint32_t nf=n;
    if(prim==8||prim==9||prim==10){
        fin=raw+n;
        nf=expand_prim(prim,raw,n,fin,total*4+16-n);
    }
    if(!nf) return -1;

    uint32_t vmin=~0u,vmax=0;
    for(uint32_t i=0;i<nf;i++){ uint32_t v=fin[i];
        if(v==0xffffffffu) continue;
        if(v<vmin)vmin=v; if(v>vmax)vmax=v; }
    if(vmin>vmax) return -1;
    uint32_t nv=vmax-vmin+1;
    if(nv>1u<<20){ static int wn; if(wn++<8)
        fprintf(stderr,"[RSXD] vertex range %u too large - skip\n",nv); return -1; }

    static uint32_t vseen[1u<<20], vmap[1u<<20];
    static uint32_t vgen;
    if(++vgen==0){ memset(vseen,0,sizeof vseen); vgen=1; }
    uint32_t nuniq=0;
    for(uint32_t i=0;i<nf;i++){
        uint32_t v=fin[i];
        if(v==0xffffffffu) continue;
        uint32_t o=v-vmin;
        if(vseen[o]==vgen) continue;
        vseen[o]=vgen; vmap[o]=nuniq++;
    }
    if(!nuniq) return -1;
    uint32_t k=0;
    for(uint32_t o=0;o<nv;o++) if(vseen[o]==vgen){ vmap[o]=k; g_vord[k++]=vmin+o; }
    for(uint32_t i=0;i<nf;i++) if(fin[i]!=0xffffffffu) fin[i]=vmap[fin[i]-vmin];
    *g=(Geo){.nf=nf,.nuniq=nuniq,.vmin=vmin,.vmax=vmax,.vord=g_vord,.ix32=fin};
    return 1;
}

static __m128 attr_cvt(uint32_t type, __m128i v){
    switch(type){
    case 1: case 5:
        v=_mm_shuffle_epi8(v,_mm_setr_epi8(-1,-1,1,0,-1,-1,3,2,-1,-1,5,4,-1,-1,7,6));
        v=_mm_shuffle_epi8(_mm_srai_epi32(v,16),_mm_setr_epi8(0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15));
        return type==1?_mm_div_ps(_mm_cvtepi32_ps(v),_mm_set1_ps(32767.0f)):_mm_cvtepi32_ps(v);
    case 6:{
        uint32_t u=__builtin_bswap32((uint32_t)_mm_cvtsi128_si32(v));
        __m128i c=_mm_setr_epi32((int32_t)(u<<21)>>21,(int32_t)(u<<10)>>21,(int32_t)u>>22,0);
        return _mm_div_ps(_mm_cvtepi32_ps(c),_mm_setr_ps(1023.0f,1023.0f,511.0f,1.0f)); }
    default:
        v=_mm_cvtepu8_epi32(v);
        return type==4?_mm_div_ps(_mm_cvtepi32_ps(v),_mm_set1_ps(255.0f)):_mm_cvtepi32_ps(v);
    }
}

static uint32_t attr_fast_count(const AttrFetch* f, const Geo* g){
    const uint8_t* lim=f->kind==1?g_inl_bytes+sizeof g_inline:f->limit;
    if(!lim||f->base+16>lim) return 0;
    uint64_t room=(uint64_t)(lim-f->base-16);
    uint32_t n=g->nuniq;
    if(!f->stride) return n;
    uint64_t top=room/f->stride;
    if(!g->vord){
        if(g->vmin>top) return 0;
        uint64_t k=top-g->vmin+1;
        return k<n?(uint32_t)k:n;
    }
    while(n&&g->vord[n-1]>top) n--;
    return n;
}

static void attr_fetch_plain(const AttrFetch* f, const Geo* g, uint8_t* dst){
    uint32_t nv=g->nuniq, ds=f->dststride, k=0;
    const uint32_t* vord=g->vord;
    const uint8_t* base=f->base; uint32_t stride=f->stride;
    uint32_t fast=attr_fast_count(f,g);
    if(f->native&&f->abytes==ds){
        const __m128i sh = f->swap==4
            ? _mm_setr_epi8(3,2,1,0,7,6,5,4,11,10,9,8,15,14,13,12) : f->swap==2
            ? _mm_setr_epi8(1,0,3,2,5,4,7,6,9,8,11,10,13,12,15,14)
            : _mm_setr_epi8(0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15);
        if(vord) for(;k<fast;k++)
            _mm_storeu_si128((__m128i*)(dst+(size_t)k*ds),_mm_shuffle_epi8(
                _mm_loadu_si128((const __m128i*)(base+(size_t)vord[k]*stride)),sh));
        else {
            const uint8_t* p=base+(size_t)g->vmin*stride; uint8_t* o=dst;
            for(;k<fast;k++,p+=stride,o+=ds)
                _mm_storeu_si128((__m128i*)o,_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)p),sh));
        }
    } else if(!f->native&&f->type!=2&&f->type!=3&&f->type<8){
        uint32_t comps=f->type==6?3u:f->size;
        const __m128 keep=_mm_castsi128_ps(_mm_setr_epi32(-1,comps>1?-1:0,comps>2?-1:0,comps>3?-1:0));
        const __m128 rest=_mm_andnot_ps(keep,_mm_setr_ps(0,0,0,1));
        for(;k<fast;k++){
            __m128 v=attr_cvt(f->type,_mm_loadu_si128((const __m128i*)(base+(size_t)geo_vertex(g,k)*stride)));
            _mm_storeu_ps((float*)(dst+(size_t)k*16),_mm_or_ps(_mm_and_ps(v,keep),rest));
        }
    }
    for(;k<nv;k++){
        if(f->native) attr_fetch_one_native(f,geo_vertex(g,k),dst+(size_t)k*ds);
        else {
            float v[4]; attr_fetch_one(f,geo_vertex(g,k),v);
            memcpy(dst+(size_t)k*16,v,16);
        }
    }
}

static void attr_fill(uint8_t* dst, uint32_t ds, uint32_t n, __m128i v){
    for(uint32_t k=0;k<n;k++,dst+=ds) _mm_storeu_si128((__m128i*)dst,v);
}

static void attr_fetch_block(const AttrFetch* f, const Geo* g, uint8_t* dst){
    uint32_t nv=g->nuniq, ds=f->dststride;
    if(f->kind==0){
        attr_fill(dst,ds,nv,_mm_loadu_si128((const __m128i*)f->konst));
        return;
    }
    if(!f->freq){ attr_fetch_plain(f,g,dst); return; }
    AttrFetch one=*f; one.freq=0;
    for(uint32_t k=0;k<nv;){
        uint32_t period=geo_vertex(g,k)/f->freq, n;
        uint64_t end=((uint64_t)period+1)*f->freq;
        Geo run=*g;
        if(g->vord){
            n=1; while(k+n<nv&&g->vord[k+n]<end) n++;
            run.vord=g->vord+k;
        } else {
            uint64_t left=end-(g->vmin+k);
            n=left<nv-k?(uint32_t)left:nv-k;
            run.vmin=g->vmin+k;
        }
        uint8_t* o=dst+(size_t)k*ds;
        if(f->modulo){
            run.nuniq=n;
            one.base=f->base-(size_t)period*f->freq*f->stride;
            attr_fetch_plain(&one,&run,o);
        } else {
            __declspec(align(16)) uint8_t v[16]={0};
            if(f->native) attr_fetch_one_native(&one,period,v);
            else attr_fetch_one(&one,period,(float*)v);
            attr_fill(o,ds,n,_mm_load_si128((const __m128i*)v));
        }
        k+=n;
    }
}

static void stream_copy(uint8_t* dst, const uint8_t* src, size_t n){
    size_t i=0;
    for(;i+64<=n;i+=64){
        __m128i a=_mm_load_si128((const __m128i*)(src+i)),    b=_mm_load_si128((const __m128i*)(src+i+16));
        __m128i c=_mm_load_si128((const __m128i*)(src+i+32)), d=_mm_load_si128((const __m128i*)(src+i+48));
        _mm_stream_si128((__m128i*)(dst+i),a);    _mm_stream_si128((__m128i*)(dst+i+16),b);
        _mm_stream_si128((__m128i*)(dst+i+32),c); _mm_stream_si128((__m128i*)(dst+i+48),d);
    }
    if(i<n) memcpy(dst+i,src+i,n-i);
}

static void attr_fetch(const AttrFetch* f, const Geo* g, uint8_t* dst){
    enum { BLOCK=1024 };
    static __declspec(align(64)) uint8_t tmp[BLOCK*16+16];
    for(uint32_t k=0;k<g->nuniq;k+=BLOCK){
        Geo part=*g;
        part.nuniq=g->nuniq-k<BLOCK?g->nuniq-k:BLOCK;
        if(g->vord) part.vord=g->vord+k; else part.vmin=g->vmin+k;
        attr_fetch_block(f,&part,tmp);
        stream_copy(dst+(size_t)k*f->dststride,tmp,(size_t)part.nuniq*f->dststride);
    }
}

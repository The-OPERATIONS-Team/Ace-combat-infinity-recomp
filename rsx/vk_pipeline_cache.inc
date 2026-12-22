/* Vulkan owns the compiled data. Never persist live handles or RSX state.
   The render thread snapshots the cache, then a worker writes the copy. */
#include <nmmintrin.h>
#include <wchar.h>

#define PC_MAX_BYTES (128u * 1024u * 1024u)
typedef struct {
    uint32_t magic, driver, size, crc;
} PipelineFileHeader;
static VkPipelineCache g_vkcache;
static wchar_t pc_path[32768];
static uint32_t pc_driver, pc_saved_crc, pc_saved_size;
static SRWLOCK pc_lock=SRWLOCK_INIT;
static HANDLE pc_worker;
static int pc_dirty;
static unsigned pc_age, pc_idle;

static uint32_t pc_crc(const uint8_t* p, size_t n){
    uint64_t crc=~0u;
    while(n>=8){
        uint64_t word;
        memcpy(&word,p,8);
        crc=_mm_crc32_u64(crc,word);
        p+=8; n-=8;
    }
    while(n--) crc=_mm_crc32_u8((uint32_t)crc,*p++);
    return ~(uint32_t)crc;
}

static int pc_filename(void){
    DWORD n=GetModuleFileNameW(NULL,pc_path,ARRAYSIZE(pc_path));
    if(!n || n>=ARRAYSIZE(pc_path)) return 0;
    wchar_t* name=wcsrchr(pc_path,L'\\');
    if(!name || name-pc_path+64>=ARRAYSIZE(pc_path)) return 0;
    wcscpy(name+1,L"cache");
    if(!CreateDirectoryW(pc_path,NULL)){
        DWORD attrs=GetFileAttributesW(pc_path);
        if(attrs==INVALID_FILE_ATTRIBUTES || !(attrs&FILE_ATTRIBUTE_DIRECTORY)) return 0;
    }
    wcscat(pc_path,L"\\vulkan-pipelines.bin");
    return 1;
}

static void* pc_read(const VkPhysicalDeviceProperties* gpu, size_t* size){
    FILE* f=_wfopen(pc_path,L"rb");
    if(!f) return NULL;
    PipelineFileHeader h;
    VkPipelineCacheHeaderVersionOne v;
    uint8_t* data=NULL;
    if(fread(&h,sizeof h,1,f)==1 && h.magic==0x31494341u && h.driver==gpu->driverVersion &&
       h.size>=sizeof v && h.size<=PC_MAX_BYTES &&
       (data=malloc(h.size)) && fread(data,1,h.size,f)==h.size &&
       fgetc(f)==EOF && !ferror(f) && pc_crc(data,h.size)==h.crc){
        memcpy(&v,data,sizeof v);
        if(v.headerVersion==VK_PIPELINE_CACHE_HEADER_VERSION_ONE && v.headerSize==sizeof v &&
           v.vendorID==gpu->vendorID && v.deviceID==gpu->deviceID &&
           !memcmp(v.pipelineCacheUUID,gpu->pipelineCacheUUID,VK_UUID_SIZE)){
            fclose(f);
            *size=pc_saved_size=h.size;
            pc_saved_crc=h.crc;
            return data;
        }
    }
    fclose(f);
    free(data);
    fprintf(stderr,"[RSXD] Ignoring incompatible or corrupt Vulkan pipeline cache\n");
    return NULL;
}

static DWORD WINAPI pc_write(void* arg){
    PipelineFileHeader* h=arg;
    h->crc=pc_crc((const uint8_t*)(h+1),h->size);
    if(h->size!=pc_saved_size || h->crc!=pc_saved_crc){
        wchar_t tmp[32768];
        swprintf(tmp,ARRAYSIZE(tmp),L"%ls.%lu.tmp",pc_path,GetCurrentProcessId());
        FILE* f=_wfopen(tmp,L"wb");
        int ok=0;
        if(f){
            ok=fwrite(h,1,sizeof *h+h->size,f)==sizeof *h+h->size;
            if(fclose(f)) ok=0;
            if(ok) ok=MoveFileExW(tmp,pc_path,MOVEFILE_REPLACE_EXISTING);
            if(!ok) DeleteFileW(tmp);
        }
        if(ok){
            pc_saved_size=h->size;
            pc_saved_crc=h->crc;
            fprintf(stderr,"[RSXD] Saved Vulkan pipeline cache (%u bytes)\n",h->size);
        } else fprintf(stderr,"[RSXD] Could not save Vulkan pipeline cache\n");
    }
    free(h);
    return 0;
}

/* Called under pc_lock. Only one writer can own a snapshot at a time. */
static void pc_save(int exiting){
    if(pc_worker){
        if(WaitForSingleObject(pc_worker,exiting?INFINITE:0)!=WAIT_OBJECT_0) return;
        CloseHandle(pc_worker);
        pc_worker=NULL;
    }
    if(!pc_dirty) return;
    pc_age=pc_idle=0;
    pc_dirty=0;
    size_t n=0;
    if(vkGetPipelineCacheData(g_dev,g_vkcache,&n,NULL)!=VK_SUCCESS ||
       n<=sizeof(VkPipelineCacheHeaderVersionOne) || n>PC_MAX_BYTES) return;
    PipelineFileHeader* h=malloc(sizeof *h+n);
    if(!h) return;
    if(vkGetPipelineCacheData(g_dev,g_vkcache,&n,h+1)!=VK_SUCCESS){
        free(h);
        return;
    }
    *h=(PipelineFileHeader){0x31494341u,pc_driver,(uint32_t)n,0};
    if(!exiting) pc_worker=CreateThread(NULL,0,pc_write,h,0,NULL);
    if(!pc_worker) pc_write(h);
}

static void pc_exit(void){
    AcquireSRWLockExclusive(&pc_lock);
    pc_save(1);
    ReleaseSRWLockExclusive(&pc_lock);
}

static void pc_init(const VkPhysicalDeviceProperties* gpu){
    pc_driver=gpu->driverVersion;
    VkPipelineCacheCreateInfo ci={.sType=VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    if(pc_filename()) ci.pInitialData=pc_read(gpu,&ci.initialDataSize);
    else {
        pc_path[0]=0;
        fprintf(stderr,"[RSXD] Vulkan cache directory unavailable; using memory only\n");
    }
    VkResult r=vkCreatePipelineCache(g_dev,&ci,NULL,&g_vkcache);
    free((void*)ci.pInitialData);
    if(r && ci.initialDataSize){
        ci.initialDataSize=pc_saved_size=0;
        ci.pInitialData=NULL;
        r=vkCreatePipelineCache(g_dev,&ci,NULL,&g_vkcache);
    }
    if(r){
        g_vkcache=VK_NULL_HANDLE;
        fprintf(stderr,"[RSXD] Vulkan pipeline cache unavailable (%d)\n",(int)r);
        return;
    }
    fprintf(stderr,"[RSXD] Vulkan pipeline cache initialized (%zu bytes loaded)\n",ci.initialDataSize);
    if(pc_path[0]) atexit(pc_exit);
}

static VkResult pc_create(const VkGraphicsPipelineCreateInfo* info,VkPipeline* pipe){
    AcquireSRWLockExclusive(&pc_lock);
    VkResult r=vkCreateGraphicsPipelines(g_dev,g_vkcache,1,info,NULL,pipe);
    if(!r && g_vkcache && pc_path[0]){
        pc_dirty=1;
        pc_idle=0;
    }
    ReleaseSRWLockExclusive(&pc_lock);
    return r;
}

static void pc_tick(void){
    AcquireSRWLockExclusive(&pc_lock);
    if(pc_dirty && (++pc_age>=900 || ++pc_idle>=90)) pc_save(0);
    ReleaseSRWLockExclusive(&pc_lock);
}

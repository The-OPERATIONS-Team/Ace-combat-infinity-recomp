#include "xr.h"
#include "xr_api.h"
#include "menu.h"
#include "settings.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { MAX_IMAGES = 8, RING = 4, PANEL_MENU = 0, PANEL_FPS, PANEL_COUNT, PANEL_HEIGHT = 1080 };
static const float USUAL_ZOOM_X = 1.634f, USUAL_ZOOM_Y = 2.904f;

typedef struct {
    XrSwapchain handle;
    uint32_t width, height, layers, count, index;
    int held;
    VkImage images[MAX_IMAGES];
} Chain;

typedef struct {
    Chain chain;
    MenuImage image;
    int filled;
} Panel;

typedef struct {
    int filled, immersive;
    XrView views[2];
    XrPosef origin;
    float distance, tan_x, tan_y;
    int panel_visible[PANEL_COUNT];
} Picture;

typedef struct {
    VkCommandBuffer commands;
    VkFence fence;
} Work;

typedef enum { FRAME_FREE, FRAME_READY, FRAME_TAKEN } FrameState;

typedef struct {
    FrameState state;
    uint64_t serial;
    Work render, copy;
    VkImage image;
    VkDeviceMemory image_memory;
    uint32_t width, height;
    VkBuffer staging;
    VkDeviceMemory staging_memory;
    uint8_t* data;
    VkDeviceSize size;
    Picture picture;
    MenuImage panels[PANEL_COUNT];
    VkDeviceSize offsets[PANEL_COUNT];
    int carries[PANEL_COUNT];
} Frame;

typedef struct {
    int frames, pictures, skipped;
    double wait, begin, copy, end;
} Timing;

typedef enum { STATUS_STANDBY, STATUS_SHOWN, STATUS_LOST } Status;

#define DECLARE(name, parameters) static XrResult(XR_CALL* name) parameters;
XR_FUNCTIONS(DECLARE)
#undef DECLARE

static XrGetInstanceProcAddr get_address;
static XrInstance instance;
static XrSystemId system_id;
static XrSession session;
static XrSpace room;
static float eye_shape = 1.0f;
static int64_t color_format;
static int red_first;

static VkDevice device;
static VkPhysicalDevice physical_device;
static VkQueue headset_queue, game_queue;
static VkCommandPool pools[2];

static CRITICAL_SECTION queue_guard;
static int queue_shared;
static HANDLE thread;
static volatile LONG stopping, status, origin_lost = 1;
static volatile LONG64 display_time, display_period;

static SRWLOCK frame_guard = SRWLOCK_INIT;
static Frame frames[RING];
static uint64_t frame_serial;
static volatile LONG panel_uploaded[PANEL_COUNT] = {-1, -1};
static volatile LONG skipped_frames;

static Chain picture_chain;
static Panel panels[PANEL_COUNT];
static Picture shown;
static Timing timing;

static SRWLOCK view_guard = SRWLOCK_INIT;
static VrView shared_view;
static XrView located[2];
static XrPosef origin = {{0, 0, 0, 1}, {0, 0, 0}};
static int located_now;
static double last_view, frame_time;

static int check(XrResult result, const char* what)
{
    static volatile LONG reports;
    if (result >= 0) return 1;
    if (InterlockedIncrement(&reports) <= 24) fprintf(stderr, "[XR] %s failed (%d)\n", what, (int)result);
    return 0;
}

static int check_vk(VkResult result, const char* what)
{
    static int reports;
    if (result == VK_SUCCESS) return 1;
    if (reports++ < 24) fprintf(stderr, "[XR] Vulkan %s failed (%d)\n", what, (int)result);
    return 0;
}

void xr_lock(void)
{
    if (queue_shared) EnterCriticalSection(&queue_guard);
}

void xr_unlock(void)
{
    if (queue_shared) LeaveCriticalSection(&queue_guard);
}

void xr_give_up(const char* reason)
{
    fprintf(stderr, "[XR] VR mode is off for this session: %s\n", reason);
    menu_set_headset(0, reason);
}

static int json_string(const char* text, const char* key, char* out, size_t capacity)
{
    const char* at = strstr(text, key);
    if (!at) return 0;
    at += strlen(key);
    at += strspn(at, " \t\r\n:");
    if (*at++ != '"') return 0;
    size_t length = 0;
    while (*at && *at != '"' && length + 1 < capacity) {
        if (*at == '\\' && at[1]) at++;
        out[length++] = *at++;
    }
    out[length] = '\0';
    return *at == '"' && length > 0;
}

static HMODULE load_runtime(char* negotiate, size_t capacity)
{
    wchar_t manifest[1024], path[2048], library[1024];
    char text[16384], name[1024];
    DWORD length = GetEnvironmentVariableW(L"XR_RUNTIME_JSON", manifest, 1024), bytes = sizeof manifest;
    if ((!length || length >= 1024) &&
        RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1", L"ActiveRuntime", RRF_RT_REG_SZ, NULL,
                     manifest, &bytes)) return NULL;
    FILE* file = _wfopen(manifest, L"rb");
    if (!file) return NULL;
    text[fread(text, 1, sizeof text - 1, file)] = '\0';
    fclose(file);
    if (!json_string(text, "\"library_path\"", name, sizeof name) ||
        !MultiByteToWideChar(CP_UTF8, 0, name, -1, library, 1024)) return NULL;
    if (!json_string(text, "\"xrNegotiateLoaderRuntimeInterface\"", negotiate, capacity))
        snprintf(negotiate, capacity, "xrNegotiateLoaderRuntimeInterface");
    int absolute = library[0] == L'\\' || library[0] == L'/' || library[1] == L':';
    if (absolute || !wcspbrk(library, L"\\/")) wcscpy(path, library);
    else {
        wchar_t* end = manifest;
        for (wchar_t* c = manifest; *c; c++)
            if (*c == L'\\' || *c == L'/') end = c + 1;
        *end = L'\0';
        _snwprintf(path, 2048, L"%ls%ls", manifest, library);
    }
    for (wchar_t* c = path; *c; c++)
        if (*c == L'/') *c = L'\\';
    return absolute || wcschr(path, L'\\') ? LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH) : LoadLibraryW(path);
}

static int connect_runtime(void)
{
    char name[256];
    HMODULE library = load_runtime(name, sizeof name);
    XrNegotiate negotiate = library ? (XrNegotiate)(void*)GetProcAddress(library, name) : NULL;
    if (!negotiate) return 0;
    XrLoaderInfo loader = {1, 1, sizeof loader, 1, 1, XR_VERSION_OF(1, 0, 0), XR_VERSION_OF(1, 0x3ff, 0xfff)};
    XrRuntimeRequest request = {3, 1, sizeof request, 0, 0, NULL};
    if (!check(negotiate(&loader, &request), "runtime negotiation")) return 0;
    get_address = request.get_address;
    return get_address && request.interface_version == 1;
}

static int has_vulkan_support(void)
{
    XrResult(XR_CALL * enumerate)(const char*, uint32_t, uint32_t*, XrExtensionProperties*) = NULL;
    get_address(NULL, "xrEnumerateInstanceExtensionProperties", (XrFunction*)&enumerate);
    uint32_t count = 0;
    if (!enumerate || !check(enumerate(NULL, 0, &count, NULL), "extension list") || !count) return 0;
    XrExtensionProperties* list = calloc(count, sizeof *list);
    if (!list) return 0;
    for (uint32_t i = 0; i < count; i++) list[i].type = XR_TYPE_EXTENSION_PROPERTIES;
    int found = 0;
    if (check(enumerate(NULL, count, &count, list), "extension list"))
        for (uint32_t i = 0; i < count; i++) found |= !strcmp(list[i].name, "XR_KHR_vulkan_enable2");
    free(list);
    return found;
}

static int create_instance(void)
{
    static const char* const extensions[] = {"XR_KHR_vulkan_enable2"};
    XrInstanceCreateInfo info = {.type = XR_TYPE_INSTANCE_CREATE_INFO, .application = "Ace Combat Infinity",
        .application_version = 1, .engine = "aci-recomp", .api_version = XR_VERSION_OF(1, 0, 0),
        .extension_count = 1, .extensions = extensions};
    XrResult(XR_CALL * create)(const XrInstanceCreateInfo*, XrInstance*) = NULL;
    get_address(NULL, "xrCreateInstance", (XrFunction*)&create);
    if (!create || !check(create(&info, &instance), "instance")) return 0;
#define LOAD(name, parameters) \
    if (get_address(instance, #name, (XrFunction*)&name) < 0 || !name) { \
        fprintf(stderr, "[XR] the runtime does not provide %s\n", #name); \
        return 0; \
    }
    XR_FUNCTIONS(LOAD)
#undef LOAD
    return 1;
}

static void drop_instance(void)
{
    if (instance && xrDestroyInstance) xrDestroyInstance(instance);
    instance = NULL;
}

static int find_headset(void)
{
    XrSystemGetInfo info = {XR_TYPE_SYSTEM_GET_INFO, NULL, XR_HEAD_MOUNTED_DISPLAY};
    XrResult result = xrGetSystem(instance, &info, &system_id);
    if (result < 0) {
        if (result != XR_ERROR_FORM_FACTOR_UNAVAILABLE) check(result, "headset search");
        return 0;
    }
    XrInstanceProperties runtime = {.type = XR_TYPE_INSTANCE_PROPERTIES};
    XrSystemProperties headset = {.type = XR_TYPE_SYSTEM_PROPERTIES};
    XrViewConfigurationView views[2] = {{.type = XR_TYPE_VIEW_CONFIGURATION_VIEW}, {.type = XR_TYPE_VIEW_CONFIGURATION_VIEW}};
    XrGraphicsRequirements needs = {.type = XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN};
    uint32_t count = 0;
    xrGetInstanceProperties(instance, &runtime);
    xrGetSystemProperties(instance, system_id, &headset);
    if (!check(xrEnumerateViewConfigurationViews(instance, system_id, XR_PRIMARY_STEREO, 2, &count, views), "eye views") ||
        count != 2 || !views[0].height ||
        !check(xrGetVulkanGraphicsRequirements2KHR(instance, system_id, &needs), "graphics requirements")) return 0;
    eye_shape = fminf(fmaxf((float)views[0].width / (float)views[0].height, 0.5f), 2.0f);
    fprintf(stderr, "[XR] %.128s, headset %.256s, suggested size %ux%u per eye\n", runtime.name, headset.name,
            views[0].width, views[0].height);
    return 1;
}

int xr_start(void)
{
    const char* problem = !connect_runtime() ? "No OpenXR runtime"
                        : !has_vulkan_support() ? "Unsupported runtime"
                        : !create_instance() ? "Runtime not running"
                        : !find_headset() ? "Not found" : NULL;
    if (!problem) return 1;
    drop_instance();
    xr_give_up(problem);
    return 0;
}

int xr_create_instance(const VkInstanceCreateInfo* info, VkInstance* made)
{
    XrVulkanInstanceCreateInfo request = {.type = XR_TYPE_VULKAN_INSTANCE_CREATE_INFO, .system = system_id,
                                          .get_address = vkGetInstanceProcAddr, .info = info};
    VkResult result = VK_SUCCESS;
    return check(xrCreateVulkanInstanceKHR(instance, &request, made, &result), "Vulkan instance") &&
           check_vk(result, "instance");
}

VkPhysicalDevice xr_physical_device(VkInstance vulkan)
{
    XrVulkanGraphicsDeviceGetInfo info = {XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO, NULL, system_id, vulkan};
    VkPhysicalDevice found = VK_NULL_HANDLE;
    return check(xrGetVulkanGraphicsDevice2KHR(instance, &info, &found), "graphics card") ? found : VK_NULL_HANDLE;
}

int xr_create_device(VkPhysicalDevice physical, const VkDeviceCreateInfo* info, VkDevice* made)
{
    XrVulkanDeviceCreateInfo request = {.type = XR_TYPE_VULKAN_DEVICE_CREATE_INFO, .system = system_id,
        .get_address = vkGetInstanceProcAddr, .physical_device = physical, .info = info};
    VkResult result = VK_SUCCESS;
    return check(xrCreateVulkanDeviceKHR(instance, &request, made, &result), "Vulkan device") && check_vk(result, "device");
}

static XrVector3f rotate(XrQuaternionf q, XrVector3f v)
{
    float x = 2 * (q.y * v.z - q.z * v.y), y = 2 * (q.z * v.x - q.x * v.z), z = 2 * (q.x * v.y - q.y * v.x);
    return (XrVector3f){v.x + q.w * x + q.y * z - q.z * y, v.y + q.w * y + q.z * x - q.x * z,
                        v.z + q.w * z + q.x * y - q.y * x};
}

static XrQuaternionf conjugate(XrQuaternionf q)
{
    return (XrQuaternionf){-q.x, -q.y, -q.z, q.w};
}

static XrQuaternionf multiply(XrQuaternionf a, XrQuaternionf b)
{
    return (XrQuaternionf){a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                           a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

static XrPosef in_front_of(XrPosef from, float x, float y, float distance)
{
    XrVector3f offset = rotate(from.orientation, (XrVector3f){x, y, -distance});
    from.position.x += offset.x;
    from.position.y += offset.y;
    from.position.z += offset.z;
    return from;
}

static void reset_origin(void)
{
    XrVector3f a = rotate(located[0].pose.orientation, (XrVector3f){1, 0, 0});
    XrVector3f b = rotate(located[1].pose.orientation, (XrVector3f){1, 0, 0});
    float half = 0.5f * atan2f(-(a.z + b.z), a.x + b.x);
    const XrVector3f* left = &located[0].pose.position;
    const XrVector3f* right = &located[1].pose.position;
    origin.orientation = (XrQuaternionf){0, sinf(half), 0, cosf(half)};
    origin.position = (XrVector3f){(left->x + right->x) / 2, (left->y + right->y) / 2, (left->z + right->z) / 2};
}

static double now_ms(void)
{
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return (double)now.QuadPart * 1000 / (double)frequency.QuadPart;
}

static int find_eyes(XrTime later, XrView views[2])
{
    if (!session || status != STATUS_SHOWN || !display_time) return 0;
    XrViewLocateInfo info = {XR_TYPE_VIEW_LOCATE_INFO, NULL, XR_PRIMARY_STEREO, display_time + display_period + later, room};
    XrViewState state = {.type = XR_TYPE_VIEW_STATE};
    for (int e = 0; e < 2; e++) views[e] = (XrView){.type = XR_TYPE_VIEW};
    uint32_t count = 0;
    if (!check(xrLocateViews(session, &info, &state, 2, &count, views), "head position") || count != 2 ||
        !(state.flags & XR_VIEW_ORIENTATION_VALID)) return 0;
    for (int e = 0; e < 2; e++) {
        const XrFovf* fov = &views[e].fov;
        if (!(state.flags & XR_VIEW_POSITION_VALID)) views[e].pose.position = (XrVector3f){0, 0, 0};
        if (!(tanf(fov->right) - tanf(fov->left) > 0.1f) || !(tanf(fov->up) - tanf(fov->down) > 0.1f)) return 0;
    }
    return 1;
}

static int locate(void)
{
    XrView views[2];
    if (!find_eyes(0, views)) return 0;
    memcpy(located, views, sizeof located);
    LONG lost = InterlockedExchange(&origin_lost, 0);
    if (menu_take_recenter() || lost) {
        AcquireSRWLockExclusive(&view_guard);
        reset_origin();
        ReleaseSRWLockExclusive(&view_guard);
    }
    return 1;
}

static void place_eyes(VrView* view, const XrView views[2])
{
    XrQuaternionf turn_back = conjugate(origin.orientation);
    for (int e = 0; e < 2; e++) {
        const XrView* from = &views[e];
        XrQuaternionf q = multiply(turn_back, from->pose.orientation);
        XrVector3f p = rotate(turn_back, (XrVector3f){from->pose.position.x - origin.position.x,
                                                       from->pose.position.y - origin.position.y,
                                                       from->pose.position.z - origin.position.z});
        view->eyes[e] = (VrEye){{q.x, q.y, q.z, q.w}, {p.x, p.y, p.z}, tanf(from->fov.left), tanf(from->fov.right),
                                tanf(from->fov.up), tanf(from->fov.down)};
    }
}

void xr_view(VrView* view)
{
    float size = settings_get(SETTING_VR_HUD_SIZE) / 1000.0f;
    memset(view, 0, sizeof *view);
    view->world_scale = settings_get(SETTING_VR_WORLD_SCALE) / 1000.0f;
    view->hud_distance = settings_get(SETTING_VR_HUD_DISTANCE) / 1000.0f;
    view->hud_tan_x = size / USUAL_ZOOM_X;
    view->hud_tan_y = size / USUAL_ZOOM_Y;
    located_now = locate();
    if (!located_now) return;
    place_eyes(view, located);
    view->eye_distance = hypotf(hypotf(located[1].pose.position.x - located[0].pose.position.x,
                                       located[1].pose.position.y - located[0].pose.position.y),
                                located[1].pose.position.z - located[0].pose.position.z);
    view->immersive = settings_get(SETTING_VR_VIEW) == VR_VIEW_IMMERSIVE;
}

void xr_share_view(const VrView* view)
{
    double now = now_ms();
    AcquireSRWLockExclusive(&view_guard);
    shared_view = *view;
    frame_time = fmin(now - last_view, 50);
    last_view = now;
    ReleaseSRWLockExclusive(&view_guard);
}

int xr_predict_view(VrView* view)
{
    XrView views[2];
    AcquireSRWLockShared(&view_guard);
    *view = shared_view;
    if (view->immersive && find_eyes((XrTime)(frame_time * 1e6), views)) place_eyes(view, views);
    ReleaseSRWLockShared(&view_guard);
    return view->immersive;
}

int xr_is_immersive(void)
{
    AcquireSRWLockShared(&view_guard);
    int immersive = shared_view.immersive;
    ReleaseSRWLockShared(&view_guard);
    return immersive;
}

float xr_eye_shape(void)
{
    return eye_shape;
}

static uint32_t memory_type(uint32_t allowed, VkMemoryPropertyFlags wanted)
{
    VkPhysicalDeviceMemoryProperties properties;
    vkGetPhysicalDeviceMemoryProperties(physical_device, &properties);
    for (uint32_t i = 0; i < properties.memoryTypeCount; i++)
        if ((allowed & (1u << i)) && (properties.memoryTypes[i].propertyFlags & wanted) == wanted) return i;
    return UINT32_MAX;
}

static int allocate(VkMemoryRequirements needs, VkMemoryPropertyFlags wanted, VkDeviceMemory* memory)
{
    VkMemoryAllocateInfo info = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = needs.size,
                                 .memoryTypeIndex = memory_type(needs.memoryTypeBits, wanted)};
    return info.memoryTypeIndex != UINT32_MAX && check_vk(vkAllocateMemory(device, &info, NULL, memory), "memory");
}

static void barrier(VkCommandBuffer commands, VkImage image, VkImageLayout from, VkImageLayout to, VkAccessFlags before,
                    VkAccessFlags after)
{
    VkImageMemoryBarrier info = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = before,
        .dstAccessMask = after, .oldLayout = from, .newLayout = to, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS}};
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
                         NULL, 1, &info);
}

static void begin_work(const Work* work)
{
    VkCommandBufferBeginInfo info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                     .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkResetCommandBuffer(work->commands, 0);
    vkBeginCommandBuffer(work->commands, &info);
}

static int submit_work(const Work* work, VkQueue queue)
{
    VkSubmitInfo info = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &work->commands};
    return check_vk(vkQueueSubmit(queue, 1, &info, work->fence), "submit");
}

static int is_done(const Work* work)
{
    return vkGetFenceStatus(device, work->fence) == VK_SUCCESS;
}

static void free_frame(Frame* frame)
{
    VkFence fences[2] = {frame->render.fence, frame->copy.fence};
    vkResetFences(device, 2, fences);
    frame->state = FRAME_FREE;
}

static Frame* take_newest_frame(void)
{
    Frame* newest = NULL;
    AcquireSRWLockExclusive(&frame_guard);
    for (Frame* frame = frames; frame < frames + RING; frame++) {
        if (frame->state == FRAME_TAKEN && is_done(&frame->copy)) free_frame(frame);
        if (frame->state != FRAME_READY || !is_done(&frame->render)) continue;
        if (newest && newest->serial > frame->serial) {
            free_frame(frame);
            continue;
        }
        if (newest) free_frame(newest);
        newest = frame;
    }
    if (newest) newest->state = FRAME_TAKEN;
    ReleaseSRWLockExclusive(&frame_guard);
    return newest;
}

static Frame* claim_free_frame(void)
{
    Frame *found = NULL, *oldest = NULL;
    int ready = 0;
    AcquireSRWLockExclusive(&frame_guard);
    for (Frame* frame = frames; frame < frames + RING; frame++) {
        if (frame->state == FRAME_FREE) found = frame;
        if (frame->state != FRAME_READY) continue;
        ready++;
        if (is_done(&frame->render) && (!oldest || frame->serial < oldest->serial)) oldest = frame;
    }
    if (!found && oldest && ready > 1) {
        free_frame(oldest);
        found = oldest;
    }
    ReleaseSRWLockExclusive(&frame_guard);
    return found;
}

static void set_frame_state(Frame* frame, FrameState state)
{
    AcquireSRWLockExclusive(&frame_guard);
    frame->state = state;
    ReleaseSRWLockExclusive(&frame_guard);
}

static int resize_chain(Chain* chain, int* filled, uint32_t width, uint32_t height, uint32_t layers)
{
    if (chain->handle && chain->width == width && chain->height == height) return 1;
    XrSwapchainCreateInfo info = {.type = XR_TYPE_SWAPCHAIN_CREATE_INFO,
        .usage = XR_USAGE_COLOR_ATTACHMENT | XR_USAGE_TRANSFER_DST | XR_USAGE_SAMPLED, .format = color_format, .samples = 1,
        .width = width, .height = height, .faces = 1, .layers = layers, .mips = 1};
    XrSwapchainImage images[MAX_IMAGES];
    for (int i = 0; i < MAX_IMAGES; i++) images[i] = (XrSwapchainImage){.type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN};
    xr_lock();
    vkQueueWaitIdle(headset_queue);
    if (chain->handle) xrDestroySwapchain(chain->handle);
    *filled = 0;
    *chain = (Chain){.width = width, .height = height, .layers = layers};
    int made = check(xrCreateSwapchain(session, &info, &chain->handle), "image chain") &&
               check(xrEnumerateSwapchainImages(chain->handle, 0, &chain->count, NULL), "image count") &&
               chain->count <= MAX_IMAGES &&
               check(xrEnumerateSwapchainImages(chain->handle, MAX_IMAGES, &chain->count, images), "images");
    if (!made && chain->handle) {
        xrDestroySwapchain(chain->handle);
        chain->handle = NULL;
    }
    xr_unlock();
    for (uint32_t i = 0; made && i < chain->count; i++) chain->images[i] = images[i].image;
    return made;
}

static int next_image(Chain* chain)
{
    XrHeader acquire = {XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO, NULL};
    XrSwapchainImageWaitInfo wait = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, NULL, 4000000};
    if (!chain->held) {
        xr_lock();
        chain->held = check(xrAcquireSwapchainImage(chain->handle, &acquire, &chain->index), "image acquire");
        xr_unlock();
        if (!chain->held) return 0;
    }
    XrResult result = xrWaitSwapchainImage(chain->handle, &wait);
    return check(result, "image wait") && result != XR_TIMEOUT_EXPIRED;
}

static void release(Chain* chain)
{
    XrHeader info = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO, NULL};
    check(xrReleaseSwapchainImage(chain->handle, &info), "image release");
    chain->held = 0;
}

static void copy_picture(const Frame* frame)
{
    VkCommandBuffer commands = frame->copy.commands;
    VkImage to = picture_chain.images[picture_chain.index];
    VkImageCopy region = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 2},
                          .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 2}, .extent = {frame->width, frame->height, 1}};
    barrier(commands, frame->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    barrier(commands, to, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
    vkCmdCopyImage(commands, frame->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                   &region);
    barrier(commands, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
}

static int copy_panel(const Frame* frame, int index)
{
    Panel* panel = &panels[index];
    VkExtent3D extent = {(uint32_t)frame->panels[index].width, (uint32_t)frame->panels[index].height, 1};
    if (!frame->carries[index] || !resize_chain(&panel->chain, &panel->filled, extent.width, extent.height, 1) ||
        !next_image(&panel->chain)) return 0;
    VkCommandBuffer commands = frame->copy.commands;
    VkImage to = panel->chain.images[panel->chain.index];
    VkBufferImageCopy region = {.bufferOffset = frame->offsets[index],
                                .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = extent};
    barrier(commands, to, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
    vkCmdCopyBufferToImage(commands, frame->staging, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    barrier(commands, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    return 1;
}

static int accept_frame(const Frame* frame)
{
    int filled[PANEL_COUNT];
    if (!resize_chain(&picture_chain, &shown.filled, frame->width, frame->height, 2) || !next_image(&picture_chain)) return 0;
    begin_work(&frame->copy);
    copy_picture(frame);
    for (int i = 0; i < PANEL_COUNT; i++) filled[i] = copy_panel(frame, i);
    vkEndCommandBuffer(frame->copy.commands);
    xr_lock();
    int sent = submit_work(&frame->copy, headset_queue);
    release(&picture_chain);
    for (int i = 0; i < PANEL_COUNT; i++)
        if (filled[i]) release(&panels[i].chain);
    xr_unlock();
    if (!sent) return 0;
    shown = frame->picture;
    shown.filled = 1;
    for (int i = 0; i < PANEL_COUNT; i++) {
        if (!filled[i]) continue;
        panels[i].image = frame->panels[i];
        panels[i].filled = 1;
        InterlockedExchange(&panel_uploaded[i], (LONG)frame->panels[i].serial);
    }
    return 1;
}

static XrSwapchainSubImage sub_image(const Chain* chain, uint32_t layer)
{
    return (XrSwapchainSubImage){chain->handle, {0, 0, (int32_t)chain->width, (int32_t)chain->height}, layer};
}

static void report_timing(void)
{
    static double since;
    double now = now_ms(), seconds = (now - since) / 1000;
    if (since && seconds < 10) return;
    if (since && timing.frames) {
        double count = timing.frames;
        fprintf(stderr, "[XR] %.1f headset frames/s, %.1f game pictures/s (%ld skipped), ms per frame: wait %.2f, begin %.2f, "
                "copy %.2f, end %.2f\n", count / seconds, timing.pictures / seconds, InterlockedExchange(&skipped_frames, 0),
                timing.wait / count, timing.begin / count, timing.copy / count, timing.end / count);
    }
    timing = (Timing){0};
    since = now;
}

static int show_frame(void)
{
    XrHeader wait = {XR_TYPE_FRAME_WAIT_INFO, NULL}, begin = {XR_TYPE_FRAME_BEGIN_INFO, NULL};
    XrFrameState state = {.type = XR_TYPE_FRAME_STATE};
    double times[5] = {now_ms()};
    if (!check(xrWaitFrame(session, &wait, &state), "frame wait")) return 0;
    InterlockedExchange64(&display_period, state.period);
    InterlockedExchange64(&display_time, state.display_time);
    times[1] = now_ms();

    xr_lock();
    int working = check(xrBeginFrame(session, &begin), "frame begin");
    xr_unlock();
    if (!working) return 0;
    times[2] = now_ms();

    Frame* frame = take_newest_frame();
    if (frame && accept_frame(frame)) timing.pictures++;
    else if (frame) set_frame_state(frame, FRAME_READY);
    times[3] = now_ms();

    XrProjectionView eyes[2];
    XrProjectionLayer projection = {.type = XR_TYPE_COMPOSITION_LAYER_PROJECTION, .space = room, .view_count = 2, .views = eyes};
    XrQuadLayer quads[2 + PANEL_COUNT];
    const void* layers[2 + PANEL_COUNT];
    uint32_t count = 0;
    if (state.should_render && shown.filled) {
        for (int e = 0; e < 2; e++) {
            eyes[e] = (XrProjectionView){XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW, NULL, shown.views[e].pose,
                                         shown.views[e].fov, sub_image(&picture_chain, (uint32_t)e)};
            quads[e] = (XrQuadLayer){.type = XR_TYPE_COMPOSITION_LAYER_QUAD, .space = room,
                .eye = e ? XR_EYE_RIGHT : XR_EYE_LEFT, .image = sub_image(&picture_chain, (uint32_t)e),
                .pose = in_front_of(shown.origin, 0, 0, shown.distance),
                .width = 2 * shown.tan_x * shown.distance, .height = 2 * shown.tan_y * shown.distance};
            if (!shown.immersive) layers[count++] = &quads[e];
        }
        if (shown.immersive) layers[count++] = &projection;
        for (int i = PANEL_COUNT - 1; i >= 0; i--) {
            const Panel* panel = &panels[i];
            const MenuImage* image = &panel->image;
            if (!shown.panel_visible[i] || !panel->filled) continue;
            float distance = shown.distance * 0.98f, across = shown.tan_x * distance, up = shown.tan_y * distance;
            quads[2 + i] = (XrQuadLayer){.type = XR_TYPE_COMPOSITION_LAYER_QUAD,
                .flags = XR_LAYER_BLEND_ALPHA | XR_LAYER_UNPREMULTIPLIED, .space = room, .eye = XR_EYE_BOTH,
                .image = sub_image(&panel->chain, 0),
                .pose = in_front_of(shown.origin, ((image->x + image->w / 2) / 640 - 1) * across,
                                    (1 - (image->y + image->h / 2) / 360) * up, distance),
                .width = image->w / 640 * across, .height = image->h / 360 * up};
            layers[count++] = &quads[2 + i];
        }
    }
    XrFrameEndInfo end = {XR_TYPE_FRAME_END_INFO, NULL, state.display_time, XR_BLEND_OPAQUE, count, layers};
    xr_lock();
    working = check(xrEndFrame(session, &end), "frame end");
    xr_unlock();
    times[4] = now_ms();

    timing.frames++;
    timing.wait += times[1] - times[0];
    timing.begin += times[2] - times[1];
    timing.copy += times[3] - times[2];
    timing.end += times[4] - times[3];
    report_timing();
    return working;
}

static int handle_events(int* running)
{
    XrEventDataBuffer event = {.type = XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(instance, &event) == XR_SUCCESS) {
        if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) return 0;
        if (event.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) InterlockedExchange(&origin_lost, 1);
        if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            int32_t state = ((const XrEventSessionState*)&event)->state;
            int visible = state == XR_SESSION_STATE_VISIBLE || state == XR_SESSION_STATE_FOCUSED;
            if (visible && status != STATUS_SHOWN) InterlockedExchange(&origin_lost, 1);
            InterlockedExchange(&status, visible ? STATUS_SHOWN : STATUS_STANDBY);
            if (state == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo info = {XR_TYPE_SESSION_BEGIN_INFO, NULL, XR_PRIMARY_STEREO};
                *running = check(xrBeginSession(session, &info), "session begin");
            }
            if (state == XR_SESSION_STATE_STOPPING) {
                check(xrEndSession(session), "session end");
                *running = 0;
            }
            if (state == XR_SESSION_STATE_LOSS_PENDING || state == XR_SESSION_STATE_EXITING) return 0;
        }
        event.type = XR_TYPE_EVENT_DATA_BUFFER;
        event.next = NULL;
    }
    return 1;
}

static DWORD WINAPI headset_thread(LPVOID unused)
{
    int running = 0, alive = 1, failures = 0;
    (void)unused;
    while (alive && !stopping) {
        alive = handle_events(&running);
        if (!alive || !running) {
            Sleep(20);
            continue;
        }
        failures = show_frame() ? 0 : failures + 1;
        if (failures) Sleep(20);
        if (failures > 50) alive = 0;
    }
    InterlockedExchange(&status, STATUS_LOST);
    fprintf(stderr, "[XR] headset session ended\n");
    return 0;
}

static int pick_format(void)
{
    static const int64_t wanted[] = {VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_UNORM,
                                     VK_FORMAT_R8G8B8A8_UNORM};
    int64_t formats[64];
    uint32_t count = 0;
    if (!check(xrEnumerateSwapchainFormats(session, 0, &count, NULL), "image formats") || count > 64 ||
        !check(xrEnumerateSwapchainFormats(session, count, &count, formats), "image formats")) return 0;
    for (int w = 0; w < 4 && !color_format; w++)
        for (uint32_t i = 0; i < count; i++)
            if (formats[i] == wanted[w]) color_format = wanted[w];
    red_first = color_format == VK_FORMAT_R8G8B8A8_SRGB || color_format == VK_FORMAT_R8G8B8A8_UNORM;
    return color_format != 0;
}

static int create_work(Work* work, VkCommandPool pool)
{
    VkCommandBufferAllocateInfo info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkFenceCreateInfo fence = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    return check_vk(vkAllocateCommandBuffers(device, &info, &work->commands), "command buffer") &&
           check_vk(vkCreateFence(device, &fence, NULL, &work->fence), "fence");
}

static int create_commands(uint32_t family)
{
    VkCommandPoolCreateInfo info = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family};
    for (int i = 0; i < 2; i++)
        if (!check_vk(vkCreateCommandPool(device, &info, NULL, &pools[i]), "command pool")) return 0;
    for (int i = 0; i < RING; i++)
        if (!create_work(&frames[i].render, pools[0]) || !create_work(&frames[i].copy, pools[1])) return 0;
    return 1;
}

int xr_open(VkInstance vulkan, VkPhysicalDevice physical, VkDevice logical, uint32_t family, VkQueue headset, VkQueue game)
{
    device = logical;
    physical_device = physical;
    headset_queue = headset;
    game_queue = game;
    XrGraphicsBinding binding = {XR_TYPE_GRAPHICS_BINDING_VULKAN, NULL, vulkan, physical, logical, family, 0};
    XrSessionCreateInfo info = {XR_TYPE_SESSION_CREATE_INFO, &binding, 0, system_id};
    XrReferenceSpaceCreateInfo space = {XR_TYPE_REFERENCE_SPACE_CREATE_INFO, NULL, XR_SPACE_LOCAL, {{0, 0, 0, 1}, {0, 0, 0}}};
    InitializeCriticalSection(&queue_guard);
    if (check(xrCreateSession(instance, &info, &session), "session") &&
        check(xrCreateReferenceSpace(session, &space, &room), "tracking space") && pick_format() && create_commands(family)) {
        queue_shared = headset == game;
        thread = CreateThread(NULL, 0, headset_thread, NULL, 0, NULL);
        if (thread) {
            SetThreadPriority(thread, THREAD_PRIORITY_ABOVE_NORMAL);
            menu_set_headset(1, "Standby");
            return 1;
        }
        queue_shared = 0;
    }
    if (session) xrDestroySession(session);
    session = NULL;
    xr_give_up("Session failed");
    return 0;
}

void xr_close(void)
{
    if (!thread) return;
    InterlockedExchange(&stopping, 1);
    if (WaitForSingleObject(thread, 1000) != WAIT_OBJECT_0) return;
    CloseHandle(thread);
    thread = NULL;
    vkDeviceWaitIdle(device);
    if (picture_chain.handle) xrDestroySwapchain(picture_chain.handle);
    for (int i = 0; i < PANEL_COUNT; i++)
        if (panels[i].chain.handle) xrDestroySwapchain(panels[i].chain.handle);
    AcquireSRWLockExclusive(&view_guard);
    xrDestroySession(session);
    session = NULL;
    ReleaseSRWLockExclusive(&view_guard);
    drop_instance();
}

static int resize_frame(Frame* frame, uint32_t width, uint32_t height)
{
    if (frame->image && frame->width == width && frame->height == height) return 1;
    vkDestroyImage(device, frame->image, NULL);
    vkFreeMemory(device, frame->image_memory, NULL);
    frame->image = VK_NULL_HANDLE;
    frame->image_memory = VK_NULL_HANDLE;
    VkImageCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = red_first ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_B8G8R8A8_UNORM, .extent = {width, height, 1},
        .mipLevels = 1, .arrayLayers = 2, .samples = VK_SAMPLE_COUNT_1_BIT,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    VkMemoryRequirements needs;
    if (!check_vk(vkCreateImage(device, &info, NULL, &frame->image), "image")) return 0;
    vkGetImageMemoryRequirements(device, frame->image, &needs);
    if (allocate(needs, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &frame->image_memory) &&
        check_vk(vkBindImageMemory(device, frame->image, frame->image_memory, 0), "image memory")) {
        frame->width = width;
        frame->height = height;
        return 1;
    }
    vkDestroyImage(device, frame->image, NULL);
    frame->image = VK_NULL_HANDLE;
    return 0;
}

static int resize_staging(Frame* frame, VkDeviceSize size)
{
    if (!size || (frame->data && frame->size >= size)) return 1;
    vkDestroyBuffer(device, frame->staging, NULL);
    vkFreeMemory(device, frame->staging_memory, NULL);
    frame->staging = VK_NULL_HANDLE;
    frame->staging_memory = VK_NULL_HANDLE;
    frame->data = NULL;
    frame->size = size;
    VkBufferCreateInfo info = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                               .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    VkMemoryRequirements needs;
    if (!check_vk(vkCreateBuffer(device, &info, NULL, &frame->staging), "buffer")) return 0;
    vkGetBufferMemoryRequirements(device, frame->staging, &needs);
    return allocate(needs, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &frame->staging_memory) &&
           check_vk(vkBindBufferMemory(device, frame->staging, frame->staging_memory, 0), "buffer memory") &&
           check_vk(vkMapMemory(device, frame->staging_memory, 0, VK_WHOLE_SIZE, 0, (void**)&frame->data), "mapping");
}

static uint32_t straight_alpha(uint32_t pixel)
{
    uint32_t alpha = pixel >> 24, color[3];
    if (!alpha) return 0;
    for (int i = 0; i < 3; i++) {
        color[i] = ((pixel >> (8 * i) & 255) * 255 + alpha / 2) / alpha;
        if (color[i] > 255) color[i] = 255;
    }
    return alpha << 24 | color[red_first ? 0 : 2] << 16 | color[1] << 8 | color[red_first ? 2 : 0];
}

static void convert_panel(uint32_t* to, const MenuImage* image)
{
    uint32_t last = image->pixels[0], converted = straight_alpha(last);
    for (size_t i = 0; i < (size_t)image->width * (size_t)image->height; i++) {
        if (image->pixels[i] != last) converted = straight_alpha(last = image->pixels[i]);
        to[i] = converted;
    }
}

static void keep_picture(const Frame* frame, VkImage from, uint32_t layers)
{
    VkCommandBuffer commands = frame->render.commands;
    VkOffset3D corner = {(int32_t)frame->width, (int32_t)frame->height, 1};
    barrier(commands, frame->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT);
    for (uint32_t e = 0; e < 2; e++) {
        VkImageSubresourceLayers source = {VK_IMAGE_ASPECT_COLOR_BIT, 0, layers > 1 ? e : 0, 1};
        VkImageSubresourceLayers target = {VK_IMAGE_ASPECT_COLOR_BIT, 0, e, 1};
        VkImageBlit blit = {.srcSubresource = source, .srcOffsets = {{0}, corner}, .dstSubresource = target,
                            .dstOffsets = {{0}, corner}};
        VkImageCopy copy = {.srcSubresource = source, .dstSubresource = target, .extent = {frame->width, frame->height, 1}};
        if (red_first)
            vkCmdBlitImage(commands, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, frame->image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
        else
            vkCmdCopyImage(commands, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, frame->image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    }
    barrier(commands, frame->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
}

static void report_status(void)
{
    static LONG reported = STATUS_STANDBY;
    LONG now = status;
    if (now == reported) return;
    reported = now;
    menu_set_headset(now != STATUS_LOST, now == STATUS_SHOWN ? "Connected" : now == STATUS_LOST ? "Disconnected" : "Standby");
}

void xr_show(VkImage image, uint32_t width, uint32_t height, uint32_t layers, const VrView* view)
{
    report_status();
    if (status != STATUS_SHOWN || !located_now) return;
    Frame* frame = claim_free_frame();
    if (!frame) {
        InterlockedIncrement(&skipped_frames);
        return;
    }
    const MenuImage* images[PANEL_COUNT] = {menu_image(MENU_FOR_HEADSET, PANEL_HEIGHT),
                                            settings_get(SETTING_SHOW_FPS) ? menu_fps_image(PANEL_HEIGHT) : NULL};
    VkDeviceSize size = 0;
    frame->picture = (Picture){.immersive = view->immersive, .views = {located[0], located[1]}, .origin = origin,
                               .distance = view->hud_distance, .tan_x = view->hud_tan_x, .tan_y = view->hud_tan_y};
    for (int i = 0; i < PANEL_COUNT; i++) {
        frame->picture.panel_visible[i] = images[i] != NULL;
        frame->carries[i] = images[i] && panel_uploaded[i] != (LONG)images[i]->serial;
        frame->offsets[i] = size;
        if (!frame->carries[i]) continue;
        frame->panels[i] = *images[i];
        size += (VkDeviceSize)images[i]->width * (VkDeviceSize)images[i]->height * 4;
    }
    if (!resize_frame(frame, width, height) || !resize_staging(frame, size)) return;
    for (int i = 0; i < PANEL_COUNT; i++)
        if (frame->carries[i]) convert_panel((uint32_t*)(frame->data + frame->offsets[i]), images[i]);
    begin_work(&frame->render);
    keep_picture(frame, image, layers);
    vkEndCommandBuffer(frame->render.commands);
    xr_lock();
    int sent = submit_work(&frame->render, game_queue);
    xr_unlock();
    if (!sent) return;
    frame->serial = ++frame_serial;
    set_frame_state(frame, FRAME_READY);
}

#pragma once
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

#define XR_CALL __stdcall
#define XR_VERSION_OF(major, minor, patch) ((uint64_t)(major) << 48 | (uint64_t)(minor) << 32 | (patch))

typedef int32_t XrResult;
typedef uint32_t XrBool32;
typedef int64_t XrTime;
typedef uint64_t XrSystemId;
typedef struct XrInstance_T* XrInstance;
typedef struct XrSession_T* XrSession;
typedef struct XrSpace_T* XrSpace;
typedef struct XrSwapchain_T* XrSwapchain;

enum { XR_SUCCESS = 0, XR_TIMEOUT_EXPIRED = 1, XR_EVENT_UNAVAILABLE = 4, XR_ERROR_FORM_FACTOR_UNAVAILABLE = -35 };

typedef enum {
    XR_TYPE_EXTENSION_PROPERTIES = 2,
    XR_TYPE_INSTANCE_CREATE_INFO = 3,
    XR_TYPE_SYSTEM_GET_INFO = 4,
    XR_TYPE_SYSTEM_PROPERTIES = 5,
    XR_TYPE_VIEW_LOCATE_INFO = 6,
    XR_TYPE_VIEW = 7,
    XR_TYPE_SESSION_CREATE_INFO = 8,
    XR_TYPE_SWAPCHAIN_CREATE_INFO = 9,
    XR_TYPE_SESSION_BEGIN_INFO = 10,
    XR_TYPE_VIEW_STATE = 11,
    XR_TYPE_FRAME_END_INFO = 12,
    XR_TYPE_EVENT_DATA_BUFFER = 16,
    XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING = 17,
    XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED = 18,
    XR_TYPE_INSTANCE_PROPERTIES = 32,
    XR_TYPE_FRAME_WAIT_INFO = 33,
    XR_TYPE_COMPOSITION_LAYER_PROJECTION = 35,
    XR_TYPE_COMPOSITION_LAYER_QUAD = 36,
    XR_TYPE_REFERENCE_SPACE_CREATE_INFO = 37,
    XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING = 40,
    XR_TYPE_VIEW_CONFIGURATION_VIEW = 41,
    XR_TYPE_FRAME_STATE = 44,
    XR_TYPE_FRAME_BEGIN_INFO = 46,
    XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW = 48,
    XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO = 55,
    XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO = 56,
    XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO = 57,
    XR_TYPE_GRAPHICS_BINDING_VULKAN = 1000025000,
    XR_TYPE_SWAPCHAIN_IMAGE_VULKAN = 1000025001,
    XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN = 1000025002,
    XR_TYPE_VULKAN_INSTANCE_CREATE_INFO = 1000090000,
    XR_TYPE_VULKAN_DEVICE_CREATE_INFO = 1000090001,
    XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO = 1000090003,
    XR_TYPE_LARGEST = 0x7fffffff
} XrStructureType;

typedef enum {
    XR_SESSION_STATE_UNKNOWN,
    XR_SESSION_STATE_IDLE,
    XR_SESSION_STATE_READY,
    XR_SESSION_STATE_SYNCHRONIZED,
    XR_SESSION_STATE_VISIBLE,
    XR_SESSION_STATE_FOCUSED,
    XR_SESSION_STATE_STOPPING,
    XR_SESSION_STATE_LOSS_PENDING,
    XR_SESSION_STATE_EXITING
} XrSessionState;

enum { XR_HEAD_MOUNTED_DISPLAY = 1, XR_PRIMARY_STEREO = 2, XR_BLEND_OPAQUE = 1, XR_SPACE_LOCAL = 2 };
enum { XR_EYE_BOTH, XR_EYE_LEFT, XR_EYE_RIGHT };
enum { XR_VIEW_ORIENTATION_VALID = 1, XR_VIEW_POSITION_VALID = 2 };
enum { XR_USAGE_COLOR_ATTACHMENT = 1, XR_USAGE_TRANSFER_DST = 16, XR_USAGE_SAMPLED = 32 };
enum { XR_LAYER_BLEND_ALPHA = 2, XR_LAYER_UNPREMULTIPLIED = 4 };

typedef struct { float x, y, z, w; } XrQuaternionf;
typedef struct { float x, y, z; } XrVector3f;
typedef struct { XrQuaternionf orientation; XrVector3f position; } XrPosef;
typedef struct { float left, right, up, down; } XrFovf;
typedef struct { int32_t x, y, width, height; } XrRect2Di;
typedef struct { XrSwapchain swapchain; XrRect2Di area; uint32_t layer; } XrSwapchainSubImage;

typedef struct { XrStructureType type; const void* next; } XrHeader;
typedef struct { XrStructureType type; void* next; char name[128]; uint32_t version; } XrExtensionProperties;
typedef struct { XrStructureType type; void* next; uint64_t version; char name[128]; } XrInstanceProperties;
typedef struct {
    XrStructureType type;
    const void* next;
    uint64_t flags;
    char application[128];
    uint32_t application_version;
    char engine[128];
    uint32_t engine_version;
    uint64_t api_version;
    uint32_t layer_count;
    const char* const* layers;
    uint32_t extension_count;
    const char* const* extensions;
} XrInstanceCreateInfo;
typedef struct { XrStructureType type; const void* next; int32_t form_factor; } XrSystemGetInfo;
typedef struct {
    XrStructureType type;
    void* next;
    XrSystemId system;
    uint32_t vendor;
    char name[256];
    uint32_t max_height, max_width, max_layers;
    XrBool32 tracks_orientation, tracks_position;
} XrSystemProperties;
typedef struct {
    XrStructureType type;
    void* next;
    uint32_t width, max_width, height, max_height, samples, max_samples;
} XrViewConfigurationView;
typedef struct { XrStructureType type; const void* next; uint64_t flags; XrSystemId system; } XrSessionCreateInfo;
typedef struct { XrStructureType type; const void* next; int32_t view_configuration; } XrSessionBeginInfo;
typedef struct { XrStructureType type; const void* next; int32_t kind; XrPosef pose; } XrReferenceSpaceCreateInfo;
typedef struct {
    XrStructureType type;
    const void* next;
    uint64_t flags, usage;
    int64_t format;
    uint32_t samples, width, height, faces, layers, mips;
} XrSwapchainCreateInfo;
typedef struct { XrStructureType type; const void* next; int64_t timeout; } XrSwapchainImageWaitInfo;
typedef struct {
    XrStructureType type;
    void* next;
    XrTime display_time;
    int64_t period;
    XrBool32 should_render;
} XrFrameState;
typedef struct {
    XrStructureType type;
    const void* next;
    XrTime display_time;
    int32_t blend_mode;
    uint32_t layer_count;
    const void* const* layers;
} XrFrameEndInfo;
typedef struct {
    XrStructureType type;
    const void* next;
    int32_t view_configuration;
    XrTime display_time;
    XrSpace space;
} XrViewLocateInfo;
typedef struct { XrStructureType type; void* next; uint64_t flags; } XrViewState;
typedef struct { XrStructureType type; void* next; XrPosef pose; XrFovf fov; } XrView;
typedef struct {
    XrStructureType type;
    const void* next;
    XrPosef pose;
    XrFovf fov;
    XrSwapchainSubImage image;
} XrProjectionView;
typedef struct {
    XrStructureType type;
    const void* next;
    uint64_t flags;
    XrSpace space;
    uint32_t view_count;
    const XrProjectionView* views;
} XrProjectionLayer;
typedef struct {
    XrStructureType type;
    const void* next;
    uint64_t flags;
    XrSpace space;
    int32_t eye;
    XrSwapchainSubImage image;
    XrPosef pose;
    float width, height;
} XrQuadLayer;
typedef struct { XrStructureType type; const void* next; uint8_t data[4000]; } XrEventDataBuffer;
typedef struct {
    XrStructureType type;
    const void* next;
    XrSession session;
    int32_t state;
    XrTime time;
} XrEventSessionState;

typedef struct {
    XrStructureType type;
    const void* next;
    VkInstance instance;
    VkPhysicalDevice physical_device;
    VkDevice device;
    uint32_t queue_family, queue_index;
} XrGraphicsBinding;
typedef struct { XrStructureType type; void* next; VkImage image; } XrSwapchainImage;
typedef struct { XrStructureType type; void* next; uint64_t min_version, max_version; } XrGraphicsRequirements;
typedef struct {
    XrStructureType type;
    const void* next;
    XrSystemId system;
    uint64_t flags;
    PFN_vkGetInstanceProcAddr get_address;
    const VkInstanceCreateInfo* info;
    const VkAllocationCallbacks* allocator;
} XrVulkanInstanceCreateInfo;
typedef struct {
    XrStructureType type;
    const void* next;
    XrSystemId system;
    uint64_t flags;
    PFN_vkGetInstanceProcAddr get_address;
    VkPhysicalDevice physical_device;
    const VkDeviceCreateInfo* info;
    const VkAllocationCallbacks* allocator;
} XrVulkanDeviceCreateInfo;
typedef struct {
    XrStructureType type;
    const void* next;
    XrSystemId system;
    VkInstance instance;
} XrVulkanGraphicsDeviceGetInfo;

typedef void(XR_CALL* XrFunction)(void);
typedef XrResult(XR_CALL* XrGetInstanceProcAddr)(XrInstance instance, const char* name, XrFunction* function);
typedef struct {
    int32_t type;
    uint32_t version;
    size_t size;
    uint32_t min_interface, max_interface;
    uint64_t min_api, max_api;
} XrLoaderInfo;
typedef struct {
    int32_t type;
    uint32_t version;
    size_t size;
    uint32_t interface_version;
    uint64_t api_version;
    XrGetInstanceProcAddr get_address;
} XrRuntimeRequest;
typedef XrResult(XR_CALL* XrNegotiate)(const XrLoaderInfo* loader, XrRuntimeRequest* request);

#define XR_FUNCTIONS(F) \
    F(xrDestroyInstance, (XrInstance)) \
    F(xrGetInstanceProperties, (XrInstance, XrInstanceProperties*)) \
    F(xrGetSystem, (XrInstance, const XrSystemGetInfo*, XrSystemId*)) \
    F(xrGetSystemProperties, (XrInstance, XrSystemId, XrSystemProperties*)) \
    F(xrEnumerateViewConfigurationViews, (XrInstance, XrSystemId, int32_t, uint32_t, uint32_t*, XrViewConfigurationView*)) \
    F(xrGetVulkanGraphicsRequirements2KHR, (XrInstance, XrSystemId, XrGraphicsRequirements*)) \
    F(xrCreateVulkanInstanceKHR, (XrInstance, const XrVulkanInstanceCreateInfo*, VkInstance*, VkResult*)) \
    F(xrGetVulkanGraphicsDevice2KHR, (XrInstance, const XrVulkanGraphicsDeviceGetInfo*, VkPhysicalDevice*)) \
    F(xrCreateVulkanDeviceKHR, (XrInstance, const XrVulkanDeviceCreateInfo*, VkDevice*, VkResult*)) \
    F(xrCreateSession, (XrInstance, const XrSessionCreateInfo*, XrSession*)) \
    F(xrDestroySession, (XrSession)) \
    F(xrPollEvent, (XrInstance, XrEventDataBuffer*)) \
    F(xrBeginSession, (XrSession, const XrSessionBeginInfo*)) \
    F(xrEndSession, (XrSession)) \
    F(xrCreateReferenceSpace, (XrSession, const XrReferenceSpaceCreateInfo*, XrSpace*)) \
    F(xrLocateViews, (XrSession, const XrViewLocateInfo*, XrViewState*, uint32_t, uint32_t*, XrView*)) \
    F(xrEnumerateSwapchainFormats, (XrSession, uint32_t, uint32_t*, int64_t*)) \
    F(xrCreateSwapchain, (XrSession, const XrSwapchainCreateInfo*, XrSwapchain*)) \
    F(xrDestroySwapchain, (XrSwapchain)) \
    F(xrEnumerateSwapchainImages, (XrSwapchain, uint32_t, uint32_t*, XrSwapchainImage*)) \
    F(xrAcquireSwapchainImage, (XrSwapchain, const XrHeader*, uint32_t*)) \
    F(xrWaitSwapchainImage, (XrSwapchain, const XrSwapchainImageWaitInfo*)) \
    F(xrReleaseSwapchainImage, (XrSwapchain, const XrHeader*)) \
    F(xrWaitFrame, (XrSession, const XrHeader*, XrFrameState*)) \
    F(xrBeginFrame, (XrSession, const XrHeader*)) \
    F(xrEndFrame, (XrSession, const XrFrameEndInfo*))

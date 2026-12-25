#include "overlay.h"
#include "menu.h"
#include "settings.h"
#include "vk_present.h"
#include "xr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int dres_vs(uint32_t* out, int cap);
int dres_fs(uint32_t* out, int cap, int mode, int layered, int stereo);

enum { LAYER_MENU, LAYER_FPS, LAYER_COUNT, SLOTS = 2, MAX_TARGETS = 8, SHADER_WORDS = 16384, COLOR_SHADER = 3 };

typedef struct {
    VkBuffer buffer;
    VkDeviceMemory memory;
    uint8_t* data;
} Staging;

typedef struct {
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    VkDescriptorSet set;
    Staging staging[SLOTS];
    int width, height, ready;
    unsigned serial;
} Layer;

static VkPhysicalDevice physical_device;
static VkDevice device;
static VkRenderPass render_pass;
static VkFormat pass_format;
static VkDescriptorSetLayout set_layout;
static VkDescriptorPool set_pool;
static VkPipelineLayout pipeline_layout;
static VkPipeline pipeline;
static VkSampler sampler;
static VkImageView target_views[MAX_TARGETS];
static VkFramebuffer framebuffers[MAX_TARGETS];
static VkExtent2D target_size;
static uint32_t target_count;
static Layer layers[LAYER_COUNT];

static int check(VkResult result, const char* what)
{
    if (result == VK_SUCCESS) return 1;
    fprintf(stderr, "[OVERLAY] %s failed (%d)\n", what, (int)result);
    return 0;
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
    return info.memoryTypeIndex != UINT32_MAX && check(vkAllocateMemory(device, &info, NULL, memory), "memory");
}

static int create_layout(void)
{
    if (pipeline_layout) return 1;
    VkSamplerCreateInfo sampler_info = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    if (!sampler && !check(vkCreateSampler(device, &sampler_info, NULL, &sampler), "sampler")) return 0;
    VkDescriptorSetLayoutBinding binding = {.binding = 8, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
    VkDescriptorSetLayoutCreateInfo set_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1, .pBindings = &binding};
    if (!set_layout && !check(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout), "set layout")) return 0;
    VkDescriptorPoolSize pool_size = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, LAYER_COUNT};
    VkDescriptorPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = LAYER_COUNT, .poolSizeCount = 1, .pPoolSizes = &pool_size};
    if (!set_pool && !check(vkCreateDescriptorPool(device, &pool_info, NULL, &set_pool), "descriptor pool")) return 0;
    VkPipelineLayoutCreateInfo layout_info = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1, .pSetLayouts = &set_layout};
    return check(vkCreatePipelineLayout(device, &layout_info, NULL, &pipeline_layout), "pipeline layout");
}

static int create_pass(VkFormat format)
{
    VkAttachmentDescription attachment = {.format = format, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR};
    VkAttachmentReference color = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1, .pColorAttachments = &color};
    VkSubpassDependency dependencies[2] = {
        {.srcSubpass = VK_SUBPASS_EXTERNAL, .dstSubpass = 0, .srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
         .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
         .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT},
        {.srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL,
         .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         .dstStageMask = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT}};
    VkRenderPassCreateInfo info = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &attachment, .subpassCount = 1, .pSubpasses = &subpass,
        .dependencyCount = 2, .pDependencies = dependencies};
    return check(vkCreateRenderPass(device, &info, NULL, &render_pass), "render pass");
}

static VkShaderModule create_module(const uint32_t* words, int count)
{
    VkShaderModuleCreateInfo info = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = (size_t)count * 4, .pCode = words};
    VkShaderModule module = VK_NULL_HANDLE;
    if (count) check(vkCreateShaderModule(device, &info, NULL, &module), "shader");
    return module;
}

static int create_pipeline(void)
{
    uint32_t* words = malloc(SHADER_WORDS * sizeof *words);
    if (!words) return 0;
    VkShaderModule vertex = create_module(words, dres_vs(words, SHADER_WORDS));
    VkShaderModule fragment = create_module(words, dres_fs(words, SHADER_WORDS, COLOR_SHADER, 0, 0));
    free(words);
    VkPipelineShaderStageCreateInfo stages[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT,
         .module = vertex, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
         .module = fragment, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo input = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo view = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo samples = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState blend = {.blendEnable = VK_TRUE,
        .srcColorBlendFactor = VK_BLEND_FACTOR_ONE, .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .colorBlendOp = VK_BLEND_OP_ADD, .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
        .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .alphaBlendOp = VK_BLEND_OP_ADD,
        .colorWriteMask = 0xf};
    VkPipelineColorBlendStateCreateInfo blending = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1, .pAttachments = &blend};
    VkDynamicState states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2, .pDynamicStates = states};
    VkGraphicsPipelineCreateInfo info = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2, .pStages = stages, .pVertexInputState = &input, .pInputAssemblyState = &assembly,
        .pViewportState = &view, .pRasterizationState = &raster, .pMultisampleState = &samples,
        .pColorBlendState = &blending, .pDynamicState = &dynamic, .layout = pipeline_layout,
        .renderPass = render_pass};
    int made = vertex && fragment &&
        check(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline), "pipeline");
    vkDestroyShaderModule(device, vertex, NULL);
    vkDestroyShaderModule(device, fragment, NULL);
    return made;
}

int overlay_set_targets(VkPhysicalDevice physical, VkDevice logical, VkFormat format,
                        const VkImage* images, uint32_t count, VkExtent2D extent)
{
    physical_device = physical;
    device = logical;
    for (uint32_t i = 0; i < target_count; i++) {
        vkDestroyFramebuffer(device, framebuffers[i], NULL);
        vkDestroyImageView(device, target_views[i], NULL);
        framebuffers[i] = VK_NULL_HANDLE;
        target_views[i] = VK_NULL_HANDLE;
    }
    target_count = 0;
    if (render_pass && pass_format != format) {
        vkDestroyPipeline(device, pipeline, NULL);
        vkDestroyRenderPass(device, render_pass, NULL);
        pipeline = VK_NULL_HANDLE;
        render_pass = VK_NULL_HANDLE;
    }
    pass_format = format;
    if (!create_layout() || (!render_pass && !create_pass(format)) || (!pipeline && !create_pipeline())) return 0;
    target_size = extent;
    for (uint32_t i = 0; i < count && i < MAX_TARGETS; i++) {
        VkImageViewCreateInfo view_info = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = images[i],
            .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = format,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        target_count = i + 1;
        if (!check(vkCreateImageView(device, &view_info, NULL, &target_views[i]), "target view")) return 0;
        VkFramebufferCreateInfo frame_info = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            .renderPass = render_pass, .attachmentCount = 1, .pAttachments = &target_views[i],
            .width = extent.width, .height = extent.height, .layers = 1};
        if (!check(vkCreateFramebuffer(device, &frame_info, NULL, &framebuffers[i]), "framebuffer")) return 0;
    }
    return 1;
}

static void release_layer(Layer* layer)
{
    xr_lock();
    vkQueueWaitIdle(rsxvk_queue());
    xr_unlock();
    vkDestroyImageView(device, layer->view, NULL);
    vkDestroyImage(device, layer->image, NULL);
    vkFreeMemory(device, layer->memory, NULL);
    for (int i = 0; i < SLOTS; i++) {
        vkDestroyBuffer(device, layer->staging[i].buffer, NULL);
        vkFreeMemory(device, layer->staging[i].memory, NULL);
    }
    VkDescriptorSet set = layer->set;
    memset(layer, 0, sizeof *layer);
    layer->set = set;
}

static int create_layer(Layer* layer, int width, int height)
{
    if (layer->width == width && layer->height == height) return layer->ready;
    release_layer(layer);
    layer->width = width;
    layer->height = height;
    VkImageCreateInfo image_info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_B8G8R8A8_UNORM, .extent = {(uint32_t)width, (uint32_t)height, 1}, .mipLevels = 1,
        .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    if (!check(vkCreateImage(device, &image_info, NULL, &layer->image), "image")) return 0;
    VkMemoryRequirements needs;
    vkGetImageMemoryRequirements(device, layer->image, &needs);
    if (!allocate(needs, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &layer->memory) ||
        !check(vkBindImageMemory(device, layer->image, layer->memory, 0), "image memory")) return 0;
    VkImageViewCreateInfo view_info = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = layer->image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_B8G8R8A8_UNORM,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!check(vkCreateImageView(device, &view_info, NULL, &layer->view), "image view")) return 0;
    for (int i = 0; i < SLOTS; i++) {
        Staging* staging = &layer->staging[i];
        VkBufferCreateInfo buffer_info = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = (VkDeviceSize)width * height * 4, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
        if (!check(vkCreateBuffer(device, &buffer_info, NULL, &staging->buffer), "buffer")) return 0;
        vkGetBufferMemoryRequirements(device, staging->buffer, &needs);
        if (!allocate(needs, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      &staging->memory) ||
            !check(vkBindBufferMemory(device, staging->buffer, staging->memory, 0), "buffer memory") ||
            !check(vkMapMemory(device, staging->memory, 0, VK_WHOLE_SIZE, 0, (void**)&staging->data), "mapping"))
            return 0;
    }
    if (!layer->set) {
        VkDescriptorSetAllocateInfo set_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = set_pool, .descriptorSetCount = 1, .pSetLayouts = &set_layout};
        if (!check(vkAllocateDescriptorSets(device, &set_info, &layer->set), "descriptor set")) return 0;
    }
    VkDescriptorImageInfo source = {sampler, layer->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = layer->set,
        .dstBinding = 8, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .pImageInfo = &source};
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    layer->ready = 1;
    return 1;
}

static int upload(VkCommandBuffer commands, int slot, Layer* layer, const MenuImage* image)
{
    if (!image || !create_layer(layer, image->width, image->height)) return 0;
    if (layer->serial == image->serial) return 1;
    memcpy(layer->staging[slot].data, image->pixels, (size_t)image->width * image->height * 4);
    VkImageMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = 0, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = layer->image, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 1, &barrier);
    VkBufferImageCopy region = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageExtent = {(uint32_t)image->width, (uint32_t)image->height, 1}};
    vkCmdCopyBufferToImage(commands, layer->staging[slot].buffer, layer->image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0, 0, NULL, 0, NULL, 1, &barrier);
    layer->serial = image->serial;
    return 1;
}

static void draw(VkCommandBuffer commands, const Layer* layer, const MenuImage* image, VkRect2D picture)
{
    float across = picture.extent.width / 1280.0f, down = picture.extent.height / 720.0f;
    VkViewport view = {picture.offset.x + image->x * across, picture.offset.y + image->y * down,
                       image->w * across, image->h * down, 0, 1};
    if (view.width > image->width - 1.5f && view.width < image->width + 1.5f &&
        view.height > image->height - 1.5f && view.height < image->height + 1.5f) {
        view.x = (float)(int)(view.x + 0.5f);
        view.y = (float)(int)(view.y + 0.5f);
        view.width = (float)image->width;
        view.height = (float)image->height;
    }
    vkCmdSetViewport(commands, 0, 1, &view);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout, 0, 1, &layer->set, 0, NULL);
    vkCmdDraw(commands, 3, 1, 0, 0);
}

int overlay_record(VkCommandBuffer commands, int slot, uint32_t target, VkRect2D picture)
{
    if (target >= target_count || !pipeline || !framebuffers[target] || !picture.extent.height) return 0;
    int height = (int)picture.extent.height;
    const MenuImage* images[LAYER_COUNT] = {
        menu_image(MENU_FOR_WINDOW, height),
        settings_get(SETTING_SHOW_FPS) ? menu_fps_image(height) : NULL};
    int visible[LAYER_COUNT], any = 0;
    for (int i = 0; i < LAYER_COUNT; i++) any |= visible[i] = upload(commands, slot, &layers[i], images[i]);
    if (!any) return 0;
    VkRenderPassBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = render_pass,
        .framebuffer = framebuffers[target], .renderArea = {{0, 0}, target_size}};
    vkCmdBeginRenderPass(commands, &begin, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdSetScissor(commands, 0, 1, &picture);
    for (int i = 0; i < LAYER_COUNT; i++)
        if (visible[i]) draw(commands, &layers[i], images[i], picture);
    vkCmdEndRenderPass(commands);
    return 1;
}

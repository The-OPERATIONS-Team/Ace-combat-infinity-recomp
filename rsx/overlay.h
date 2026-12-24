#pragma once
#include <stdint.h>
#include <vulkan/vulkan.h>

int overlay_set_targets(VkPhysicalDevice physical, VkDevice device, VkFormat format,
                        const VkImage* images, uint32_t count, VkExtent2D extent);
int overlay_record(VkCommandBuffer commands, int slot, uint32_t target, VkRect2D picture);

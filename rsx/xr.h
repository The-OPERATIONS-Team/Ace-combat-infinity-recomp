#pragma once
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "vr.h"

int xr_start(void);
int xr_create_instance(const VkInstanceCreateInfo* info, VkInstance* instance);
VkPhysicalDevice xr_physical_device(VkInstance instance);
int xr_create_device(VkPhysicalDevice physical, const VkDeviceCreateInfo* info, VkDevice* device);
int xr_open(VkInstance instance, VkPhysicalDevice physical, VkDevice device, uint32_t family, VkQueue headset, VkQueue game);
void xr_give_up(const char* reason);
void xr_close(void);

void xr_lock(void);
void xr_unlock(void);
float xr_eye_shape(void);
void xr_view(VrView* view);
void xr_share_view(const VrView* view);
int xr_predict_view(VrView* view);
int xr_is_immersive(void);
void xr_show(VkImage image, uint32_t width, uint32_t height, uint32_t layers, const VrView* view);

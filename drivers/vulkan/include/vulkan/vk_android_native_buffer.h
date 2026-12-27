// What Android's Vulkan loader and a driver say to each other about the pictures of a window: VK_ANDROID_native_buffer, version 7
#pragma once
#include <cutils/native_handle.h>
#include <vulkan/vulkan.h>

#define VK_ANDROID_native_buffer 1
#define VK_ANDROID_NATIVE_BUFFER_EXTENSION_NUMBER 11
#define VK_ANDROID_NATIVE_BUFFER_SPEC_VERSION 7
#define VK_ANDROID_NATIVE_BUFFER_EXTENSION_NAME "VK_ANDROID_native_buffer"
#define VK_STRUCTURE_TYPE_NATIVE_BUFFER_ANDROID ((VkStructureType)1000010000)
#define VK_STRUCTURE_TYPE_SWAPCHAIN_IMAGE_CREATE_INFO_ANDROID ((VkStructureType)1000010001)
#define VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENTATION_PROPERTIES_ANDROID ((VkStructureType)1000010002)

typedef enum VkSwapchainImageUsageFlagBitsANDROID { VK_SWAPCHAIN_IMAGE_USAGE_SHARED_BIT_ANDROID = 1, VK_SWAPCHAIN_IMAGE_USAGE_FLAG_BITS_MAX_ENUM = 0x7FFFFFFF } VkSwapchainImageUsageFlagBitsANDROID;
typedef VkFlags VkSwapchainImageUsageFlagsANDROID;

typedef struct { uint64_t consumer, producer; } VkNativeBufferUsage2ANDROID;
typedef struct {
    VkStructureType sType;
    const void *pNext;
    buffer_handle_t handle;
    int stride, format, usage;
    VkNativeBufferUsage2ANDROID usage2;
} VkNativeBufferANDROID;
typedef struct { VkStructureType sType; const void *pNext; VkSwapchainImageUsageFlagsANDROID usage; } VkSwapchainImageCreateInfoANDROID;
typedef struct { VkStructureType sType; const void *pNext; VkBool32 sharedImage; } VkPhysicalDevicePresentationPropertiesANDROID;

typedef VkResult (VKAPI_PTR *PFN_vkGetSwapchainGrallocUsageANDROID)(VkDevice, VkFormat, VkImageUsageFlags, int *);
typedef VkResult (VKAPI_PTR *PFN_vkGetSwapchainGrallocUsage2ANDROID)(VkDevice, VkFormat, VkImageUsageFlags, VkSwapchainImageUsageFlagsANDROID, uint64_t *, uint64_t *);
typedef VkResult (VKAPI_PTR *PFN_vkAcquireImageANDROID)(VkDevice, VkImage, int, VkSemaphore, VkFence);
typedef VkResult (VKAPI_PTR *PFN_vkQueueSignalReleaseImageANDROID)(VkQueue, uint32_t, const VkSemaphore *, VkImage, int *);
#ifndef VK_NO_PROTOTYPES
#ifdef __cplusplus
extern "C" {
#endif
VKAPI_ATTR VkResult VKAPI_CALL vkGetSwapchainGrallocUsageANDROID(VkDevice, VkFormat, VkImageUsageFlags, int *);
VKAPI_ATTR VkResult VKAPI_CALL vkGetSwapchainGrallocUsage2ANDROID(VkDevice, VkFormat, VkImageUsageFlags, VkSwapchainImageUsageFlagsANDROID, uint64_t *, uint64_t *);
VKAPI_ATTR VkResult VKAPI_CALL vkAcquireImageANDROID(VkDevice, VkImage, int, VkSemaphore, VkFence);
VKAPI_ATTR VkResult VKAPI_CALL vkQueueSignalReleaseImageANDROID(VkQueue, uint32_t, const VkSemaphore *, VkImage, int *);
#ifdef __cplusplus
}
#endif
#endif

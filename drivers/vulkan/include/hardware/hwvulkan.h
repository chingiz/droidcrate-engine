// How Android's Vulkan loader finds a driver: a hardware module named vulkan
#pragma once
#include <hardware/hardware.h>
#include <vulkan/vulkan.h>

#ifndef HARDWARE_MODULE_API_VERSION
#define HARDWARE_MODULE_API_VERSION(major, minor) HARDWARE_MAKE_API_VERSION(major, minor)
#define HARDWARE_DEVICE_API_VERSION_2(major, minor, header) ((((major) & 0xff) << 24) | (((minor) & 0xff) << 16) | ((header) & 0xffff))
#endif
#define HWVULKAN_HARDWARE_MODULE_ID "vulkan"
#define HWVULKAN_MODULE_API_VERSION_0_1 HARDWARE_MODULE_API_VERSION(0, 1)
#define HWVULKAN_DEVICE_API_VERSION_0_1 HARDWARE_DEVICE_API_VERSION_2(0, 1, 0)
#define HWVULKAN_DEVICE_0 "vk0"
#define HWVULKAN_DISPATCH_MAGIC 0x01CDC0DE  // the first word of every object that calls are made on

typedef struct hwvulkan_module_t { struct hw_module_t common; } hwvulkan_module_t;
typedef union { uintptr_t magic; const void *vtbl; } hwvulkan_dispatch_t;
typedef struct hwvulkan_device_t {
    struct hw_device_t common;
    PFN_vkEnumerateInstanceExtensionProperties EnumerateInstanceExtensionProperties;
    PFN_vkCreateInstance CreateInstance;
    PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
} hwvulkan_device_t;

#define HAL_MODULE_INFO_SYM HMI  // the symbol that Android looks for
#ifdef __cplusplus
extern "C" __attribute__((visibility("default"))) hwvulkan_module_t HMI;
#endif

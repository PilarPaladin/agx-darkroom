#include "vk_loader.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace agx::vk {

namespace {

template <typename Fn>
bool loadInstanceSym(const VkDispatch& d, VkInstance inst, const char* name, Fn& out, std::string* err) {
    out = reinterpret_cast<Fn>(d.vkGetInstanceProcAddr(inst, name));
    if (!out) {
        if (err) *err = std::string("Missing Vulkan instance function: ") + name;
        return false;
    }
    return true;
}

template <typename Fn>
bool loadDeviceSym(const VkDispatch& d, VkDevice dev, const char* name, Fn& out, std::string* err) {
    out = reinterpret_cast<Fn>(d.vkGetDeviceProcAddr(dev, name));
    if (!out) {
        if (err) *err = std::string("Missing Vulkan device function: ") + name;
        return false;
    }
    return true;
}

} // namespace

bool VkDispatch::loadGlobal(std::string* err) {
    if (libraryHandle) {
        return true;
    }

#ifdef _WIN32
    HMODULE mod = LoadLibraryA("vulkan-1.dll");
    if (!mod) {
        if (err) *err = "Failed to dynamically load vulkan-1.dll";
        return false;
    }
    libraryHandle = reinterpret_cast<void*>(mod);
    vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        GetProcAddress(mod, "vkGetInstanceProcAddr"));
#else
    void* mod = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (!mod) {
        mod = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    }
    if (!mod) {
        if (err) *err = "Failed to dynamically load libvulkan.so";
        return false;
    }
    libraryHandle = mod;
    vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        dlsym(mod, "vkGetInstanceProcAddr"));
#endif

    if (!vkGetInstanceProcAddr) {
        if (err) *err = "vkGetInstanceProcAddr not found in Vulkan loader";
        unload();
        return false;
    }

    vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(
        vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
    vkEnumerateInstanceVersion = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
        vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));

    if (!vkCreateInstance) {
        if (err) *err = "vkCreateInstance not found";
        unload();
        return false;
    }

    return true;
}

bool VkDispatch::loadInstance(VkInstance instance, std::string* err) {
    // Optional Vulkan 1.1+ symbol for querying Vulkan 1.3 feature structs (e.g. maintenance4)
    vkGetPhysicalDeviceFeatures2 = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(
        vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceFeatures2"));

    return loadInstanceSym(*this, instance, "vkDestroyInstance", vkDestroyInstance, err) &&
           loadInstanceSym(*this, instance, "vkEnumeratePhysicalDevices", vkEnumeratePhysicalDevices, err) &&
           loadInstanceSym(*this, instance, "vkGetPhysicalDeviceProperties", vkGetPhysicalDeviceProperties, err) &&
           loadInstanceSym(*this, instance, "vkGetPhysicalDeviceMemoryProperties", vkGetPhysicalDeviceMemoryProperties, err) &&
           loadInstanceSym(*this, instance, "vkGetPhysicalDeviceQueueFamilyProperties", vkGetPhysicalDeviceQueueFamilyProperties, err) &&
           loadInstanceSym(*this, instance, "vkCreateDevice", vkCreateDevice, err) &&
           loadInstanceSym(*this, instance, "vkGetDeviceProcAddr", vkGetDeviceProcAddr, err);
}

bool VkDispatch::loadDevice(VkDevice device, std::string* err) {
    return loadDeviceSym(*this, device, "vkDestroyDevice", vkDestroyDevice, err) &&
           loadDeviceSym(*this, device, "vkDeviceWaitIdle", vkDeviceWaitIdle, err) &&
           loadDeviceSym(*this, device, "vkGetDeviceQueue", vkGetDeviceQueue, err) &&
           loadDeviceSym(*this, device, "vkCreateCommandPool", vkCreateCommandPool, err) &&
           loadDeviceSym(*this, device, "vkDestroyCommandPool", vkDestroyCommandPool, err) &&
           loadDeviceSym(*this, device, "vkAllocateCommandBuffers", vkAllocateCommandBuffers, err) &&
           loadDeviceSym(*this, device, "vkFreeCommandBuffers", vkFreeCommandBuffers, err) &&
           loadDeviceSym(*this, device, "vkResetCommandBuffer", vkResetCommandBuffer, err) &&
           loadDeviceSym(*this, device, "vkBeginCommandBuffer", vkBeginCommandBuffer, err) &&
           loadDeviceSym(*this, device, "vkEndCommandBuffer", vkEndCommandBuffer, err) &&
           loadDeviceSym(*this, device, "vkQueueSubmit", vkQueueSubmit, err) &&
           loadDeviceSym(*this, device, "vkQueueWaitIdle", vkQueueWaitIdle, err) &&
           loadDeviceSym(*this, device, "vkCreateFence", vkCreateFence, err) &&
           loadDeviceSym(*this, device, "vkDestroyFence", vkDestroyFence, err) &&
           loadDeviceSym(*this, device, "vkWaitForFences", vkWaitForFences, err) &&
           loadDeviceSym(*this, device, "vkResetFences", vkResetFences, err) &&
           loadDeviceSym(*this, device, "vkCreateBuffer", vkCreateBuffer, err) &&
           loadDeviceSym(*this, device, "vkDestroyBuffer", vkDestroyBuffer, err) &&
           loadDeviceSym(*this, device, "vkGetBufferMemoryRequirements", vkGetBufferMemoryRequirements, err) &&
           loadDeviceSym(*this, device, "vkBindBufferMemory", vkBindBufferMemory, err) &&
           loadDeviceSym(*this, device, "vkCreateImage", vkCreateImage, err) &&
           loadDeviceSym(*this, device, "vkDestroyImage", vkDestroyImage, err) &&
           loadDeviceSym(*this, device, "vkGetImageMemoryRequirements", vkGetImageMemoryRequirements, err) &&
           loadDeviceSym(*this, device, "vkBindImageMemory", vkBindImageMemory, err) &&
           loadDeviceSym(*this, device, "vkCreateImageView", vkCreateImageView, err) &&
           loadDeviceSym(*this, device, "vkDestroyImageView", vkDestroyImageView, err) &&
           loadDeviceSym(*this, device, "vkAllocateMemory", vkAllocateMemory, err) &&
           loadDeviceSym(*this, device, "vkFreeMemory", vkFreeMemory, err) &&
           loadDeviceSym(*this, device, "vkMapMemory", vkMapMemory, err) &&
           loadDeviceSym(*this, device, "vkUnmapMemory", vkUnmapMemory, err) &&
           loadDeviceSym(*this, device, "vkFlushMappedMemoryRanges", vkFlushMappedMemoryRanges, err) &&
           loadDeviceSym(*this, device, "vkInvalidateMappedMemoryRanges", vkInvalidateMappedMemoryRanges, err) &&
           loadDeviceSym(*this, device, "vkCreateShaderModule", vkCreateShaderModule, err) &&
           loadDeviceSym(*this, device, "vkDestroyShaderModule", vkDestroyShaderModule, err) &&
           loadDeviceSym(*this, device, "vkCreateDescriptorSetLayout", vkCreateDescriptorSetLayout, err) &&
           loadDeviceSym(*this, device, "vkDestroyDescriptorSetLayout", vkDestroyDescriptorSetLayout, err) &&
           loadDeviceSym(*this, device, "vkCreatePipelineLayout", vkCreatePipelineLayout, err) &&
           loadDeviceSym(*this, device, "vkDestroyPipelineLayout", vkDestroyPipelineLayout, err) &&
           loadDeviceSym(*this, device, "vkCreateComputePipelines", vkCreateComputePipelines, err) &&
           loadDeviceSym(*this, device, "vkDestroyPipeline", vkDestroyPipeline, err) &&
           loadDeviceSym(*this, device, "vkCreateDescriptorPool", vkCreateDescriptorPool, err) &&
           loadDeviceSym(*this, device, "vkDestroyDescriptorPool", vkDestroyDescriptorPool, err) &&
           loadDeviceSym(*this, device, "vkResetDescriptorPool", vkResetDescriptorPool, err) &&
           loadDeviceSym(*this, device, "vkAllocateDescriptorSets", vkAllocateDescriptorSets, err) &&
           loadDeviceSym(*this, device, "vkUpdateDescriptorSets", vkUpdateDescriptorSets, err) &&
           loadDeviceSym(*this, device, "vkCreateQueryPool", vkCreateQueryPool, err) &&
           loadDeviceSym(*this, device, "vkDestroyQueryPool", vkDestroyQueryPool, err) &&
           loadDeviceSym(*this, device, "vkGetQueryPoolResults", vkGetQueryPoolResults, err) &&
           loadDeviceSym(*this, device, "vkCmdBindPipeline", vkCmdBindPipeline, err) &&
           loadDeviceSym(*this, device, "vkCmdBindDescriptorSets", vkCmdBindDescriptorSets, err) &&
           loadDeviceSym(*this, device, "vkCmdPushConstants", vkCmdPushConstants, err) &&
           loadDeviceSym(*this, device, "vkCmdDispatch", vkCmdDispatch, err) &&
           loadDeviceSym(*this, device, "vkCmdPipelineBarrier", vkCmdPipelineBarrier, err) &&
           loadDeviceSym(*this, device, "vkCmdResetQueryPool", vkCmdResetQueryPool, err) &&
           loadDeviceSym(*this, device, "vkCmdWriteTimestamp", vkCmdWriteTimestamp, err) &&
           loadDeviceSym(*this, device, "vkCmdCopyBuffer", vkCmdCopyBuffer, err);
}

void VkDispatch::unload() {
    if (!libraryHandle) {
        return;
    }
#ifdef _WIN32
    FreeLibrary(reinterpret_cast<HMODULE>(libraryHandle));
#else
    dlclose(libraryHandle);
#endif
    libraryHandle = nullptr;
    vkGetInstanceProcAddr = nullptr;
}

} // namespace agx::vk

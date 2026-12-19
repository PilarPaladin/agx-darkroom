#include <agx/dng_loader.h>
#include <agx/film_pipeline.h>

#include "gpu_scheduler.h"
#include "tile_scheduler.h"
#include "vk_loader.h"

// Embedded SPIR-V bytecode headers generated at CMake build time via glslc
#include "spv_bake_lut3d.h"
#include "spv_demosaic.h"
#include "spv_dir_diffusion.h"
#include "spv_downsample.h"
#include "spv_emulsion_hybrid.h"
#include "spv_emulsion_montecarlo.h"
#include "spv_halation.h"
#include "spv_output_transform.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace agx {

namespace {

uint32_t divCeil(uint32_t a, uint32_t b) {
    return (a + b - 1u) / b;
}

// Must match GainMapDesc in demosaic.comp (std430, 64 bytes)
struct alignas(16) GpuGainMapDesc {
    uint32_t bounds[4];      // top, left, bottom, right
    uint32_t layoutInfo[4];  // plane, planes, rowPitch, colPitch
    uint32_t gridInfo[4];    // mapPointsV, mapPointsH, mapPlanes, dataOffset
    float spacing[4];        // mapSpacingV, mapSpacingH, mapOriginV, mapOriginH
};
static_assert(sizeof(GpuGainMapDesc) == 64, "GpuGainMapDesc size mismatch");

// Must match Pass1ParamsUBO in demosaic.comp (std140, 160 bytes)
struct alignas(16) Pass1ParamsUboData {
    uint32_t dims[4];          // rawW, rawH, isLinearRaw, cfaPattern
    uint32_t metaInfo[4];      // gainMapCount, orientation, outW (activeW), outH (activeH)
    uint32_t activeOrigin[4];  // activeLeft, activeTop, activeRight, activeBottom
    float asShotNeutral[4];    // camera AsShotNeutral.rgb, clipThreshold (0.992)
    float blackLevel[4];
    float whiteLevel[4];
    float tempWbGains[4];
    float camToAcesRow0[4];
    float camToAcesRow1[4];
    float camToAcesRow2[4];
};
static_assert(sizeof(Pass1ParamsUboData) == 160, "Pass1ParamsUboData size mismatch");

struct DownsamplePushConstants {
    uint32_t fullWidth = 0;
    uint32_t fullHeight = 0;
    uint32_t dstWidth = 0;
    uint32_t dstHeight = 0;
    uint32_t mode = 0;
    uint32_t roiX = 0;
    uint32_t roiY = 0;
    float exposureScale = 1.0f;
};

struct HalationPushConstants {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t passStage = 0;
    float effectiveShortEdge = 1000.0f;
    float userStrength = 1.0f;
};

struct HybridPushConstants {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t roiOriginX = 0;
    uint32_t roiOriginY = 0;
    float effectiveShortEdge = 1000.0f;
    float userGrainStrength = 1.0f;
    uint32_t seed = 1337u;
};

struct DirDiffusionPushConstants {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t passStage = 0;
    float effectiveShortEdge = 1000.0f;
};

struct BakeLutPushConstants {
    uint32_t lutSize = 33u;
    float exposureScale = 1.0f;
};

struct GpuBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    void* mapped = nullptr;
    bool hostCoherent = true;
};

struct GpuImage {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t width = 0;
    uint32_t height = 0;
};

struct Pass1CacheKey {
    bool valid = false;
    WbMode wbMode = WbMode::ASSISTED_STOCK_NATIVE;
    float stockNativeKelvin = 5500.0f;
    float tempShiftK = 0.0f;
    float tintShift = 0.0f;

    bool matches(WbMode m, float nativeK, float tShift, float tint) const {
        return valid && wbMode == m &&
               std::abs(stockNativeKelvin - nativeK) < 1e-2f &&
               std::abs(tempShiftK - tShift) < 1e-2f &&
               std::abs(tintShift - tint) < 1e-4f;
    }
};

} // namespace

struct FilmPipeline::Impl {
    vk::VkDispatch vk{};
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    uint32_t computeQueueFamily = UINT32_MAX;
    VkQueue computeQueue = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memProps{};
    float timestampPeriodNs = 0.0f;
    bool timestampsSupported = false;
    std::string gpuName = "Uninitialized";
    bool initialized = false;

    VkCommandPool cmdPool = VK_NULL_HANDLE;
    VkCommandBuffer cmdBuf = VK_NULL_HANDLE;
    VkCommandBuffer lutCmdBuf = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkFence lutFence = VK_NULL_HANDLE;
    VkQueryPool queryPool = VK_NULL_HANDLE;
    VkQueryPool lutQueryPool = VK_NULL_HANDLE;
    VkDescriptorPool descPool = VK_NULL_HANDLE;

    // Layouts & Compute Pipelines
    VkDescriptorSetLayout demosaicDsl = VK_NULL_HANDLE;
    VkPipelineLayout demosaicPl = VK_NULL_HANDLE;
    VkPipeline demosaicPipe = VK_NULL_HANDLE;
    VkDescriptorSet demosaicDs = VK_NULL_HANDLE;

    VkDescriptorSetLayout downsampleDsl = VK_NULL_HANDLE;
    VkPipelineLayout downsamplePl = VK_NULL_HANDLE;
    VkPipeline downsamplePipe = VK_NULL_HANDLE;
    VkDescriptorSet downsampleDs = VK_NULL_HANDLE;

    VkDescriptorSetLayout halationDsl = VK_NULL_HANDLE;
    VkPipelineLayout halationPl = VK_NULL_HANDLE;
    VkPipeline halationPipe = VK_NULL_HANDLE;
    VkDescriptorSet halationHDs = VK_NULL_HANDLE;
    VkDescriptorSet halationVDs = VK_NULL_HANDLE;

    VkDescriptorSetLayout emulsionDsl = VK_NULL_HANDLE;
    VkPipelineLayout hybridPl = VK_NULL_HANDLE;
    VkPipeline hybridPipe = VK_NULL_HANDLE;
    VkPipelineLayout mcPl = VK_NULL_HANDLE;
    VkPipeline mcPipe = VK_NULL_HANDLE;
    VkDescriptorSet emulsionDs = VK_NULL_HANDLE;

    VkPipelineLayout dirPl = VK_NULL_HANDLE;
    VkPipeline dirPipe = VK_NULL_HANDLE;
    VkDescriptorSet dirHDs = VK_NULL_HANDLE;
    VkDescriptorSet dirVDs = VK_NULL_HANDLE;

    VkDescriptorSetLayout outputDsl = VK_NULL_HANDLE;
    VkPipelineLayout outputPl = VK_NULL_HANDLE;
    VkPipeline outputPipe = VK_NULL_HANDLE;
    VkDescriptorSet outputDs = VK_NULL_HANDLE;
    VkDescriptorSet outputPreviewDs = VK_NULL_HANDLE;

    VkDescriptorSetLayout lutDsl = VK_NULL_HANDLE;
    VkPipelineLayout lutPl = VK_NULL_HANDLE;
    VkPipeline lutPipe = VK_NULL_HANDLE;
    VkDescriptorSet lutDs = VK_NULL_HANDLE;

    // Persistent UBOs & LUT buffers
    GpuBuffer pass1Ubo{};
    GpuBuffer stockUbo{};
    GpuBuffer lutStockUbo{};
    GpuBuffer lutOutBuf{};

    // Active negative VRAM resources (Pass 1 full-res cache, cropped to ActiveArea)
    bool hasNegative = false;
    DngMetadata activeMeta{};
    uint32_t activeLeft = 0;
    uint32_t activeTop = 0;
    uint32_t activeWidth = 0;
    uint32_t activeHeight = 0;
    Pass1CacheKey pass1CacheKey{};
    GpuBuffer rawPixelBuf{};
    GpuBuffer gainMapDescBuf{};
    GpuBuffer gainMapDataBuf{};
    uint32_t gainMapCount = 0;
    GpuImage pass1FullImg{};

    // Reusable working pass images (sized to active proxy/full/ROI resolution)
    uint32_t workWidth = 0;
    uint32_t workHeight = 0;
    GpuImage pass1WorkImg{};
    GpuImage pass2TempImg{};
    GpuImage pass2OutImg{};
    GpuImage pass3RawImg{};
    GpuImage pass3OutImg{};

    // Reusable output buffers
    GpuBuffer rgbaOutBuf{};
    GpuBuffer p010YOutBuf{};
    GpuBuffer p010UVOutBuf{};

    // Stock UBO overrides for calibration harness
    std::array<bool, static_cast<size_t>(StockId::COUNT)> hasOverride{};
    std::array<FilmStockUBO, static_cast<size_t>(StockId::COUNT)> overrideUbos{};

    // Synchronization & GPU Priority Scheduling
    vk::GpuScheduler scheduler{};
    std::atomic<bool> cancelRequested{false};
    std::mutex stateMutex{};
    std::mutex lutMutex{};

    // -------------------------------------------------------------------------
    // Vulkan Resource Helpers
    // -------------------------------------------------------------------------
    uint32_t findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags required,
                            VkMemoryPropertyFlags preferred, bool* outCoherent = nullptr) const {
        // First pass: required + preferred
        for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
            if ((typeBits & (1u << i)) != 0u) {
                const VkMemoryPropertyFlags f = memProps.memoryTypes[i].propertyFlags;
                if ((f & (required | preferred)) == (required | preferred)) {
                    if (outCoherent) *outCoherent = (f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
                    return i;
                }
            }
        }
        // Fallback: required only
        for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
            if ((typeBits & (1u << i)) != 0u) {
                const VkMemoryPropertyFlags f = memProps.memoryTypes[i].propertyFlags;
                if ((f & required) == required) {
                    if (outCoherent) *outCoherent = (f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
                    return i;
                }
            }
        }
        return UINT32_MAX;
    }

    void destroyBuffer(GpuBuffer& b) {
        if (!device) return;
        if (b.mapped && b.memory != VK_NULL_HANDLE) {
            vk.vkUnmapMemory(device, b.memory);
        }
        if (b.buffer != VK_NULL_HANDLE) {
            vk.vkDestroyBuffer(device, b.buffer, nullptr);
        }
        if (b.memory != VK_NULL_HANDLE) {
            vk.vkFreeMemory(device, b.memory, nullptr);
        }
        b = GpuBuffer{};
    }

    bool createHostBuffer(VkDeviceSize size, VkBufferUsageFlags usage, GpuBuffer& out, std::string* err) {
        destroyBuffer(out);
        const VkDeviceSize allocSize = std::max<VkDeviceSize>(size, 64u);

        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = allocSize;
        bci.usage = usage;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        if (vk.vkCreateBuffer(device, &bci, nullptr, &out.buffer) != VK_SUCCESS) {
            if (err) *err = "vkCreateBuffer failed";
            return false;
        }

        VkMemoryRequirements req{};
        vk.vkGetBufferMemoryRequirements(device, out.buffer, &req);

        bool coherent = false;
        const uint32_t memType = findMemoryType(
            req.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
            &coherent);
        if (memType == UINT32_MAX) {
            destroyBuffer(out);
            if (err) *err = "No suitable host-visible Vulkan memory type found";
            return false;
        }

        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = memType;

        if (vk.vkAllocateMemory(device, &mai, nullptr, &out.memory) != VK_SUCCESS) {
            destroyBuffer(out);
            if (err) *err = "vkAllocateMemory failed for buffer";
            return false;
        }

        if (vk.vkBindBufferMemory(device, out.buffer, out.memory, 0) != VK_SUCCESS) {
            destroyBuffer(out);
            if (err) *err = "vkBindBufferMemory failed";
            return false;
        }

        if (vk.vkMapMemory(device, out.memory, 0, allocSize, 0, &out.mapped) != VK_SUCCESS) {
            destroyBuffer(out);
            if (err) *err = "vkMapMemory failed";
            return false;
        }

        out.size = allocSize;
        out.hostCoherent = coherent;
        return true;
    }

    void flushBuffer(const GpuBuffer& b) const {
        if (!b.hostCoherent && b.memory != VK_NULL_HANDLE) {
            VkMappedMemoryRange range{};
            range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
            range.memory = b.memory;
            range.offset = 0;
            range.size = VK_WHOLE_SIZE;
            vk.vkFlushMappedMemoryRanges(device, 1, &range);
        }
    }

    void invalidateBuffer(const GpuBuffer& b) const {
        if (!b.hostCoherent && b.memory != VK_NULL_HANDLE) {
            VkMappedMemoryRange range{};
            range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
            range.memory = b.memory;
            range.offset = 0;
            range.size = VK_WHOLE_SIZE;
            vk.vkInvalidateMappedMemoryRanges(device, 1, &range);
        }
    }

    void destroyImage(GpuImage& img) {
        if (!device) return;
        if (img.view != VK_NULL_HANDLE) {
            vk.vkDestroyImageView(device, img.view, nullptr);
        }
        if (img.image != VK_NULL_HANDLE) {
            vk.vkDestroyImage(device, img.image, nullptr);
        }
        if (img.memory != VK_NULL_HANDLE) {
            vk.vkFreeMemory(device, img.memory, nullptr);
        }
        img = GpuImage{};
    }

    bool createStorageImageRgba16f(uint32_t w, uint32_t h, GpuImage& out, std::string* err) {
        destroyImage(out);

        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        ici.extent = {w, h, 1u};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_STORAGE_BIT;
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

        if (vk.vkCreateImage(device, &ici, nullptr, &out.image) != VK_SUCCESS) {
            if (err) *err = "vkCreateImage (RGBA16F) failed";
            return false;
        }

        VkMemoryRequirements req{};
        vk.vkGetImageMemoryRequirements(device, out.image, &req);

        uint32_t memType = findMemoryType(
            req.memoryTypeBits,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (memType == UINT32_MAX) {
            memType = findMemoryType(req.memoryTypeBits, 0, 0);
        }
        if (memType == UINT32_MAX) {
            destroyImage(out);
            if (err) *err = "No suitable device memory type for RGBA16F storage image";
            return false;
        }

        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = memType;

        if (vk.vkAllocateMemory(device, &mai, nullptr, &out.memory) != VK_SUCCESS) {
            destroyImage(out);
            if (err) *err = "vkAllocateMemory failed for RGBA16F image";
            return false;
        }

        if (vk.vkBindImageMemory(device, out.image, out.memory, 0) != VK_SUCCESS) {
            destroyImage(out);
            if (err) *err = "vkBindImageMemory failed";
            return false;
        }

        VkImageViewCreateInfo vci{};
        vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vci.image = out.image;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

        if (vk.vkCreateImageView(device, &vci, nullptr, &out.view) != VK_SUCCESS) {
            destroyImage(out);
            if (err) *err = "vkCreateImageView failed";
            return false;
        }

        out.width = w;
        out.height = h;
        return true;
    }

    bool transitionImagesToGeneral(const std::vector<VkImage>& images, std::string* err) {
        if (images.empty()) return true;

        std::atomic<bool> noCancel{false};
        vk::ScopedQueueSlice slice(scheduler, GpuPriority::FOREGROUND_DARKROOM, noCancel);
        if (!slice.acquired()) return false;

        vk.vkResetFences(device, 1, &fence);
        vk.vkResetCommandBuffer(cmdBuf, 0);

        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vk.vkBeginCommandBuffer(cmdBuf, &bi);

        std::vector<VkImageMemoryBarrier> barriers(images.size());
        for (size_t i = 0; i < images.size(); ++i) {
            barriers[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            barriers[i].srcAccessMask = 0;
            barriers[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            barriers[i].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            barriers[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
            barriers[i].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barriers[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barriers[i].image = images[i];
            barriers[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        }

        vk.vkCmdPipelineBarrier(
            cmdBuf,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0, 0, nullptr, 0, nullptr,
            static_cast<uint32_t>(barriers.size()), barriers.data());

        vk.vkEndCommandBuffer(cmdBuf);

        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmdBuf;
        if (vk.vkQueueSubmit(computeQueue, 1, &si, fence) != VK_SUCCESS) {
            if (err) *err = "vkQueueSubmit failed for image layout transition";
            return false;
        }
        if (vk.vkWaitForFences(device, 1, &fence, VK_TRUE, 5'000'000'000ULL) != VK_SUCCESS) {
            if (err) *err = "vkWaitForFences failed for image layout transition";
            return false;
        }
        return true;
    }

    bool createComputePipeline(
        const uint32_t* spvCode,
        size_t spvBytes,
        VkDescriptorSetLayout dsl,
        uint32_t pushConstantBytes,
        VkPipelineLayout& outLayout,
        VkPipeline& outPipe,
        std::string* err) {

        VkShaderModuleCreateInfo smci{};
        smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        smci.codeSize = spvBytes;
        smci.pCode = spvCode;

        VkShaderModule shaderModule = VK_NULL_HANDLE;
        if (vk.vkCreateShaderModule(device, &smci, nullptr, &shaderModule) != VK_SUCCESS) {
            if (err) *err = "vkCreateShaderModule failed";
            return false;
        }

        VkPushConstantRange pcr{};
        pcr.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        pcr.offset = 0;
        pcr.size = pushConstantBytes;

        VkPipelineLayoutCreateInfo plci{};
        plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &dsl;
        plci.pushConstantRangeCount = pushConstantBytes > 0 ? 1u : 0u;
        plci.pPushConstantRanges = pushConstantBytes > 0 ? &pcr : nullptr;

        if (vk.vkCreatePipelineLayout(device, &plci, nullptr, &outLayout) != VK_SUCCESS) {
            vk.vkDestroyShaderModule(device, shaderModule, nullptr);
            if (err) *err = "vkCreatePipelineLayout failed";
            return false;
        }

        VkComputePipelineCreateInfo cpci{};
        cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        cpci.stage.module = shaderModule;
        cpci.stage.pName = "main";
        cpci.layout = outLayout;

        const VkResult vr = vk.vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpci, nullptr, &outPipe);
        vk.vkDestroyShaderModule(device, shaderModule, nullptr);
        if (vr != VK_SUCCESS) {
            if (err) *err = "vkCreateComputePipelines failed";
            return false;
        }
        return true;
    }

    VkDescriptorSetLayout createDsl(const std::vector<VkDescriptorSetLayoutBinding>& bindings) {
        VkDescriptorSetLayoutCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        ci.bindingCount = static_cast<uint32_t>(bindings.size());
        ci.pBindings = bindings.data();
        VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
        if (vk.vkCreateDescriptorSetLayout(device, &ci, nullptr, &dsl) != VK_SUCCESS) {
            return VK_NULL_HANDLE;
        }
        return dsl;
    }

    VkDescriptorSet allocDescSet(VkDescriptorSetLayout dsl) {
        VkDescriptorSetAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.descriptorPool = descPool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &dsl;
        VkDescriptorSet ds = VK_NULL_HANDLE;
        if (vk.vkAllocateDescriptorSets(device, &ai, &ds) != VK_SUCCESS) {
            return VK_NULL_HANDLE;
        }
        return ds;
    }

    // Helper: submit a single command buffer with GPU timestamping (slots 0 & 1)
    bool submitTimedCommands(
        GpuPriority priority,
        const std::function<void(VkCommandBuffer)>& recordFn,
        float& outGpuMs,
        std::string* err) {

        vk::ScopedQueueSlice slice(scheduler, priority, cancelRequested);
        if (!slice.acquired()) {
            return false;
        }

        const auto wallStart = std::chrono::steady_clock::now();

        vk.vkResetFences(device, 1, &fence);
        vk.vkResetCommandBuffer(cmdBuf, 0);

        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        if (vk.vkBeginCommandBuffer(cmdBuf, &bi) != VK_SUCCESS) {
            if (err) *err = "vkBeginCommandBuffer failed";
            return false;
        }

        if (timestampsSupported && queryPool != VK_NULL_HANDLE) {
            vk.vkCmdResetQueryPool(cmdBuf, queryPool, 0, 2);
            vk.vkCmdWriteTimestamp(cmdBuf, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, queryPool, 0);
        }

        recordFn(cmdBuf);

        if (timestampsSupported && queryPool != VK_NULL_HANDLE) {
            vk.vkCmdWriteTimestamp(cmdBuf, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queryPool, 1);
        }

        if (vk.vkEndCommandBuffer(cmdBuf) != VK_SUCCESS) {
            if (err) *err = "vkEndCommandBuffer failed";
            return false;
        }

        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmdBuf;

        if (vk.vkQueueSubmit(computeQueue, 1, &si, fence) != VK_SUCCESS) {
            if (err) *err = "vkQueueSubmit failed";
            return false;
        }
        if (vk.vkWaitForFences(device, 1, &fence, VK_TRUE, 10'000'000'000ULL) != VK_SUCCESS) {
            if (err) *err = "vkWaitForFences timed out";
            return false;
        }

        const auto wallEnd = std::chrono::steady_clock::now();
        outGpuMs = std::chrono::duration<float, std::milli>(wallEnd - wallStart).count();

        if (timestampsSupported && queryPool != VK_NULL_HANDLE && timestampPeriodNs > 0.0f) {
            uint64_t ts[2] = {0, 0};
            const VkResult qr = vk.vkGetQueryPoolResults(
                device, queryPool, 0, 2, sizeof(ts), ts, sizeof(uint64_t),
                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
            if (qr == VK_SUCCESS && ts[1] >= ts[0]) {
                outGpuMs = static_cast<float>(ts[1] - ts[0]) * timestampPeriodNs * 1e-6f;
            }
        }
        return true;
    }

    // -------------------------------------------------------------------------
    // Descriptor Set Updates
    // -------------------------------------------------------------------------
    void updateDemosaicDescriptorSet() {
        VkDescriptorBufferInfo rawInfo{rawPixelBuf.buffer, 0, VK_WHOLE_SIZE};
        VkDescriptorBufferInfo gmDescInfo{gainMapDescBuf.buffer, 0, VK_WHOLE_SIZE};
        VkDescriptorBufferInfo gmDataInfo{gainMapDataBuf.buffer, 0, VK_WHOLE_SIZE};
        VkDescriptorImageInfo outImgInfo{VK_NULL_HANDLE, pass1FullImg.view, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorBufferInfo uboInfo{pass1Ubo.buffer, 0, sizeof(Pass1ParamsUboData)};

        VkWriteDescriptorSet writes[5]{};
        writes[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, demosaicDs, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &rawInfo, nullptr};
        writes[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, demosaicDs, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &gmDescInfo, nullptr};
        writes[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, demosaicDs, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &gmDataInfo, nullptr};
        writes[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, demosaicDs, 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &outImgInfo, nullptr, nullptr};
        writes[4] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, demosaicDs, 4, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &uboInfo, nullptr};
        vk.vkUpdateDescriptorSets(device, 5, writes, 0, nullptr);
    }

    void updateWorkingDescriptorSets() {
        // Downsample: full -> work
        {
            VkDescriptorImageInfo srcInfo{VK_NULL_HANDLE, pass1FullImg.view, VK_IMAGE_LAYOUT_GENERAL};
            VkDescriptorImageInfo dstInfo{VK_NULL_HANDLE, pass1WorkImg.view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet w[2]{};
            w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, downsampleDs, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &srcInfo, nullptr, nullptr};
            w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, downsampleDs, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &dstInfo, nullptr, nullptr};
            vk.vkUpdateDescriptorSets(device, 2, w, 0, nullptr);
        }

        VkDescriptorBufferInfo stockInfo{stockUbo.buffer, 0, sizeof(FilmStockUBO)};

        // Halation H: scene=pass1Work, tempIn=pass1Work (unused in stage 0), out=pass2Temp
        {
            VkDescriptorImageInfo sceneInfo{VK_NULL_HANDLE, pass1WorkImg.view, VK_IMAGE_LAYOUT_GENERAL};
            VkDescriptorImageInfo outInfo{VK_NULL_HANDLE, pass2TempImg.view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet w[4]{};
            w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, halationHDs, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &sceneInfo, nullptr, nullptr};
            w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, halationHDs, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &sceneInfo, nullptr, nullptr};
            w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, halationHDs, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &outInfo, nullptr, nullptr};
            w[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, halationHDs, 3, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &stockInfo, nullptr};
            vk.vkUpdateDescriptorSets(device, 4, w, 0, nullptr);
        }

        // Halation V: scene=pass1Work, tempIn=pass2Temp, out=pass2Out
        {
            VkDescriptorImageInfo sceneInfo{VK_NULL_HANDLE, pass1WorkImg.view, VK_IMAGE_LAYOUT_GENERAL};
            VkDescriptorImageInfo tmpInfo{VK_NULL_HANDLE, pass2TempImg.view, VK_IMAGE_LAYOUT_GENERAL};
            VkDescriptorImageInfo outInfo{VK_NULL_HANDLE, pass2OutImg.view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet w[4]{};
            w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, halationVDs, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &sceneInfo, nullptr, nullptr};
            w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, halationVDs, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &tmpInfo, nullptr, nullptr};
            w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, halationVDs, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &outInfo, nullptr, nullptr};
            w[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, halationVDs, 3, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &stockInfo, nullptr};
            vk.vkUpdateDescriptorSets(device, 4, w, 0, nullptr);
        }

        // Pass 3A & 3B shared Emulsion descriptor set: in=pass2Out, out=pass3Raw, stockUbo
        {
            VkDescriptorImageInfo inInfo{VK_NULL_HANDLE, pass2OutImg.view, VK_IMAGE_LAYOUT_GENERAL};
            VkDescriptorImageInfo outInfo{VK_NULL_HANDLE, pass3RawImg.view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet w[3]{};
            w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, emulsionDs, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &inInfo, nullptr, nullptr};
            w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, emulsionDs, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &outInfo, nullptr, nullptr};
            w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, emulsionDs, 2, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &stockInfo, nullptr};
            vk.vkUpdateDescriptorSets(device, 3, w, 0, nullptr);
        }

        // Pass 3C Spatial DIR H: raw=pass3Raw, tempIn=pass3Raw (unused), out=pass2Temp (reused scratch)
        {
            VkDescriptorImageInfo rawInfo{VK_NULL_HANDLE, pass3RawImg.view, VK_IMAGE_LAYOUT_GENERAL};
            VkDescriptorImageInfo outInfo{VK_NULL_HANDLE, pass2TempImg.view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet w[4]{};
            w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dirHDs, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &rawInfo, nullptr, nullptr};
            w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dirHDs, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &rawInfo, nullptr, nullptr};
            w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dirHDs, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &outInfo, nullptr, nullptr};
            w[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dirHDs, 3, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &stockInfo, nullptr};
            vk.vkUpdateDescriptorSets(device, 4, w, 0, nullptr);
        }

        // Pass 3C Spatial DIR V: raw=pass3Raw, tempIn=pass2Temp, out=pass3Out
        {
            VkDescriptorImageInfo rawInfo{VK_NULL_HANDLE, pass3RawImg.view, VK_IMAGE_LAYOUT_GENERAL};
            VkDescriptorImageInfo tmpInfo{VK_NULL_HANDLE, pass2TempImg.view, VK_IMAGE_LAYOUT_GENERAL};
            VkDescriptorImageInfo outInfo{VK_NULL_HANDLE, pass3OutImg.view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet w[4]{};
            w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dirVDs, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &rawInfo, nullptr, nullptr};
            w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dirVDs, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &tmpInfo, nullptr, nullptr};
            w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dirVDs, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &outInfo, nullptr, nullptr};
            w[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, dirVDs, 3, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &stockInfo, nullptr};
            vk.vkUpdateDescriptorSets(device, 4, w, 0, nullptr);
        }

        // Pass 4 Output descriptor sets: final (reads pass3Out) and streaming MC preview (reads pass3Raw)
        auto bindOutputDs = [&](VkDescriptorSet ds, VkImageView p3View) {
            VkDescriptorImageInfo p1Info{VK_NULL_HANDLE, pass1WorkImg.view, VK_IMAGE_LAYOUT_GENERAL};
            VkDescriptorImageInfo p2Info{VK_NULL_HANDLE, pass2OutImg.view, VK_IMAGE_LAYOUT_GENERAL};
            VkDescriptorImageInfo p3Info{VK_NULL_HANDLE, p3View, VK_IMAGE_LAYOUT_GENERAL};
            VkDescriptorBufferInfo rgbaInfo{rgbaOutBuf.buffer, 0, VK_WHOLE_SIZE};
            VkDescriptorBufferInfo yInfo{p010YOutBuf.buffer, 0, VK_WHOLE_SIZE};
            VkDescriptorBufferInfo uvInfo{p010UVOutBuf.buffer, 0, VK_WHOLE_SIZE};
            VkWriteDescriptorSet w[7]{};
            w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &p1Info, nullptr, nullptr};
            w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &p2Info, nullptr, nullptr};
            w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &p3Info, nullptr, nullptr};
            w[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 3, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &stockInfo, nullptr};
            w[4] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 4, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &rgbaInfo, nullptr};
            w[5] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 5, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &yInfo, nullptr};
            w[6] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 6, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &uvInfo, nullptr};
            vk.vkUpdateDescriptorSets(device, 7, w, 0, nullptr);
        };
        bindOutputDs(outputDs, pass3OutImg.view);
        bindOutputDs(outputPreviewDs, pass3RawImg.view);
    }

    bool ensureWorkingResources(uint32_t reqW, uint32_t reqH, bool needP010, std::string* err) {
        const VkDeviceSize neededRgbaBytes = static_cast<VkDeviceSize>(reqW) * reqH * 4u;
        const uint32_t strideY = (reqW + 1u) & ~1u;
        const VkDeviceSize neededYBytes = needP010
            ? static_cast<VkDeviceSize>(strideY) * reqH * sizeof(uint16_t)
            : 64u;
        const VkDeviceSize neededUVBytes = needP010
            ? static_cast<VkDeviceSize>(strideY) * ((reqH + 1u) / 2u) * sizeof(uint16_t)
            : 64u;

        bool changed = false;
        if (workWidth != reqW || workHeight != reqH) {
            if (!createStorageImageRgba16f(reqW, reqH, pass1WorkImg, err) ||
                !createStorageImageRgba16f(reqW, reqH, pass2TempImg, err) ||
                !createStorageImageRgba16f(reqW, reqH, pass2OutImg, err) ||
                !createStorageImageRgba16f(reqW, reqH, pass3RawImg, err) ||
                !createStorageImageRgba16f(reqW, reqH, pass3OutImg, err)) {
                return false;
            }
            if (!transitionImagesToGeneral(
                    {pass1WorkImg.image, pass2TempImg.image, pass2OutImg.image,
                     pass3RawImg.image, pass3OutImg.image}, err)) {
                return false;
            }
            workWidth = reqW;
            workHeight = reqH;
            changed = true;
        }

        if (rgbaOutBuf.size < neededRgbaBytes || rgbaOutBuf.buffer == VK_NULL_HANDLE) {
            if (!createHostBuffer(neededRgbaBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, rgbaOutBuf, err)) {
                return false;
            }
            changed = true;
        }
        if (p010YOutBuf.size < neededYBytes || p010YOutBuf.buffer == VK_NULL_HANDLE) {
            if (!createHostBuffer(neededYBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, p010YOutBuf, err)) {
                return false;
            }
            changed = true;
        }
        if (p010UVOutBuf.size < neededUVBytes || p010UVOutBuf.buffer == VK_NULL_HANDLE) {
            if (!createHostBuffer(neededUVBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, p010UVOutBuf, err)) {
                return false;
            }
            changed = true;
        }

        if (changed) {
            updateWorkingDescriptorSets();
        }
        return true;
    }

    // Dispatches Pass 1 (demosaic + pre-demosaic GainMap + Camera->ACEScg) into pass1FullImg
    bool runPass1(
        WbMode wbMode,
        float stockNativeKelvin,
        float tempShiftK,
        float tintShift,
        GpuPriority priority,
        float& outPass1Ms,
        std::string* err) {

        const bool assisted = (wbMode == WbMode::ASSISTED_STOCK_NATIVE);
        const ColorTransformResult ct = computeCameraToAcescg(
            activeMeta, assisted, stockNativeKelvin, tempShiftK, tintShift);

        Pass1ParamsUboData ubo{};
        ubo.dims[0] = activeMeta.width;
        ubo.dims[1] = activeMeta.height;
        ubo.dims[2] = (activeMeta.format == RawPixelFormat::LINEAR_RAW_RGB16) ? 1u : 0u;
        ubo.dims[3] = static_cast<uint32_t>(activeMeta.cfaPattern);
        ubo.metaInfo[0] = gainMapCount;
        // Preserve raw sensor coordinates so EXIF / HEIC irot orientation applies cleanly once
        ubo.metaInfo[1] = 1u;
        ubo.metaInfo[2] = activeWidth;
        ubo.metaInfo[3] = activeHeight;
        ubo.activeOrigin[0] = activeLeft;
        ubo.activeOrigin[1] = activeTop;
        ubo.activeOrigin[2] = activeLeft + activeWidth;
        ubo.activeOrigin[3] = activeTop + activeHeight;

        const float normG = (activeMeta.asShotNeutral[1] > 1e-4f) ? activeMeta.asShotNeutral[1] : 1.0f;
        ubo.asShotNeutral[0] = (activeMeta.asShotNeutral[0] > 1e-4f ? activeMeta.asShotNeutral[0] : normG) / normG;
        ubo.asShotNeutral[1] = 1.0f;
        ubo.asShotNeutral[2] = (activeMeta.asShotNeutral[2] > 1e-4f ? activeMeta.asShotNeutral[2] : normG) / normG;
        ubo.asShotNeutral[3] = 0.992f;

        for (int i = 0; i < 4; ++i) {
            ubo.blackLevel[i] = activeMeta.blackLevel[i];
            ubo.whiteLevel[i] = activeMeta.whiteLevel[i];
        }
        ubo.tempWbGains[0] = ct.wbGains[0];
        ubo.tempWbGains[1] = ct.wbGains[1];
        ubo.tempWbGains[2] = ct.wbGains[2];
        ubo.tempWbGains[3] = 1.0f;

        ubo.camToAcesRow0[0] = ct.cameraToAcescg[0];
        ubo.camToAcesRow0[1] = ct.cameraToAcescg[1];
        ubo.camToAcesRow0[2] = ct.cameraToAcescg[2];
        ubo.camToAcesRow0[3] = 0.0f;

        ubo.camToAcesRow1[0] = ct.cameraToAcescg[3];
        ubo.camToAcesRow1[1] = ct.cameraToAcescg[4];
        ubo.camToAcesRow1[2] = ct.cameraToAcescg[5];
        ubo.camToAcesRow1[3] = 0.0f;

        ubo.camToAcesRow2[0] = ct.cameraToAcescg[6];
        ubo.camToAcesRow2[1] = ct.cameraToAcescg[7];
        ubo.camToAcesRow2[2] = ct.cameraToAcescg[8];
        ubo.camToAcesRow2[3] = 0.0f;

        std::memcpy(pass1Ubo.mapped, &ubo, sizeof(ubo));
        flushBuffer(pass1Ubo);

        const uint32_t gx = divCeil(activeWidth, 16u);
        const uint32_t gy = divCeil(activeHeight, 16u);

        const bool ok = submitTimedCommands(
            priority,
            [&](VkCommandBuffer cb) {
                vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, demosaicPipe);
                vk.vkCmdBindDescriptorSets(
                    cb, VK_PIPELINE_BIND_POINT_COMPUTE, demosaicPl, 0, 1, &demosaicDs, 0, nullptr);
                vk.vkCmdDispatch(cb, gx, gy, 1u);

                VkImageMemoryBarrier barrier{};
                barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
                barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
                barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.image = pass1FullImg.image;
                barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                vk.vkCmdPipelineBarrier(
                    cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                    0, 0, nullptr, 0, nullptr, 1, &barrier);
            },
            outPass1Ms,
            err);

        if (ok) {
            pass1CacheKey.valid = true;
            pass1CacheKey.wbMode = wbMode;
            pass1CacheKey.stockNativeKelvin = stockNativeKelvin;
            pass1CacheKey.tempShiftK = tempShiftK;
            pass1CacheKey.tintShift = tintShift;
        }
        return ok;
    }

    const FilmStockUBO& resolveStockUbo(StockId id) const {
        const size_t idx = static_cast<size_t>(id);
        if (idx < static_cast<size_t>(StockId::COUNT) && hasOverride[idx]) {
            return overrideUbos[idx];
        }
        return getFilmStockUbo(id);
    }

    void cleanup() {
        if (device != VK_NULL_HANDLE && vk.vkDeviceWaitIdle) {
            vk.vkDeviceWaitIdle(device);
        }

        destroyImage(pass1FullImg);
        destroyImage(pass1WorkImg);
        destroyImage(pass2TempImg);
        destroyImage(pass2OutImg);
        destroyImage(pass3RawImg);
        destroyImage(pass3OutImg);

        destroyBuffer(rawPixelBuf);
        destroyBuffer(gainMapDescBuf);
        destroyBuffer(gainMapDataBuf);
        destroyBuffer(rgbaOutBuf);
        destroyBuffer(p010YOutBuf);
        destroyBuffer(p010UVOutBuf);
        destroyBuffer(pass1Ubo);
        destroyBuffer(stockUbo);
        destroyBuffer(lutStockUbo);
        destroyBuffer(lutOutBuf);

        auto destroyPipe = [&](VkPipeline& p, VkPipelineLayout& pl) {
            if (p != VK_NULL_HANDLE) { vk.vkDestroyPipeline(device, p, nullptr); p = VK_NULL_HANDLE; }
            if (pl != VK_NULL_HANDLE) { vk.vkDestroyPipelineLayout(device, pl, nullptr); pl = VK_NULL_HANDLE; }
        };
        auto destroyDsl = [&](VkDescriptorSetLayout& d) {
            if (d != VK_NULL_HANDLE) { vk.vkDestroyDescriptorSetLayout(device, d, nullptr); d = VK_NULL_HANDLE; }
        };

        if (device != VK_NULL_HANDLE) {
            destroyPipe(demosaicPipe, demosaicPl);
            destroyPipe(downsamplePipe, downsamplePl);
            destroyPipe(halationPipe, halationPl);
            destroyPipe(hybridPipe, hybridPl);
            destroyPipe(mcPipe, mcPl);
            destroyPipe(dirPipe, dirPl);
            destroyPipe(outputPipe, outputPl);
            destroyPipe(lutPipe, lutPl);

            destroyDsl(demosaicDsl);
            destroyDsl(downsampleDsl);
            destroyDsl(halationDsl);
            destroyDsl(emulsionDsl);
            destroyDsl(outputDsl);
            destroyDsl(lutDsl);

            if (descPool != VK_NULL_HANDLE) { vk.vkDestroyDescriptorPool(device, descPool, nullptr); descPool = VK_NULL_HANDLE; }
            if (queryPool != VK_NULL_HANDLE) { vk.vkDestroyQueryPool(device, queryPool, nullptr); queryPool = VK_NULL_HANDLE; }
            if (lutQueryPool != VK_NULL_HANDLE) { vk.vkDestroyQueryPool(device, lutQueryPool, nullptr); lutQueryPool = VK_NULL_HANDLE; }
            if (fence != VK_NULL_HANDLE) { vk.vkDestroyFence(device, fence, nullptr); fence = VK_NULL_HANDLE; }
            if (lutFence != VK_NULL_HANDLE) { vk.vkDestroyFence(device, lutFence, nullptr); lutFence = VK_NULL_HANDLE; }
            if (cmdPool != VK_NULL_HANDLE) { vk.vkDestroyCommandPool(device, cmdPool, nullptr); cmdPool = VK_NULL_HANDLE; }

            vk.vkDestroyDevice(device, nullptr);
            device = VK_NULL_HANDLE;
        }

        if (instance != VK_NULL_HANDLE) {
            vk.vkDestroyInstance(instance, nullptr);
            instance = VK_NULL_HANDLE;
        }

        vk.unload();
        initialized = false;
        hasNegative = false;
        workWidth = 0;
        workHeight = 0;
        pass1CacheKey = Pass1CacheKey{};
    }
};

FilmPipeline::FilmPipeline() : impl_(std::make_unique<Impl>()) {}

FilmPipeline::~FilmPipeline() {
    shutdown();
}

bool FilmPipeline::initialize(std::string* err) {
    std::lock_guard<std::mutex> lock(impl_->stateMutex);
    if (impl_->initialized) {
        return true;
    }

    if (!impl_->vk.loadGlobal(err)) {
        return false;
    }

    uint32_t loaderVersion = VK_API_VERSION_1_0;
    if (impl_->vk.vkEnumerateInstanceVersion) {
        impl_->vk.vkEnumerateInstanceVersion(&loaderVersion);
    }

    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "AgX Darkroom";
    appInfo.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    appInfo.pEngineName = "AgX FilmCore";
    appInfo.engineVersion = VK_MAKE_VERSION(1, 0, 0);
    appInfo.apiVersion = (loaderVersion >= VK_API_VERSION_1_3) ? VK_API_VERSION_1_3 : loaderVersion;

    VkInstanceCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &appInfo;

    if (impl_->vk.vkCreateInstance(&ici, nullptr, &impl_->instance) != VK_SUCCESS) {
        if (err) *err = "vkCreateInstance failed";
        impl_->cleanup();
        return false;
    }

    if (!impl_->vk.loadInstance(impl_->instance, err)) {
        impl_->cleanup();
        return false;
    }

    uint32_t devCount = 0;
    impl_->vk.vkEnumeratePhysicalDevices(impl_->instance, &devCount, nullptr);
    if (devCount == 0) {
        if (err) *err = "No Vulkan physical devices found";
        impl_->cleanup();
        return false;
    }

    std::vector<VkPhysicalDevice> devices(devCount);
    impl_->vk.vkEnumeratePhysicalDevices(impl_->instance, &devCount, devices.data());

    // Select best compute-capable GPU (prefer discrete on desktop, integrated/Adreno on mobile)
    int bestScore = -1;
    for (VkPhysicalDevice pd : devices) {
        VkPhysicalDeviceProperties props{};
        impl_->vk.vkGetPhysicalDeviceProperties(pd, &props);

        uint32_t qfCount = 0;
        impl_->vk.vkGetPhysicalDeviceQueueFamilyProperties(pd, &qfCount, nullptr);
        std::vector<VkQueueFamilyProperties> qfProps(qfCount);
        impl_->vk.vkGetPhysicalDeviceQueueFamilyProperties(pd, &qfCount, qfProps.data());

        uint32_t chosenQf = UINT32_MAX;
        for (uint32_t q = 0; q < qfCount; ++q) {
            if ((qfProps[q].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0u) {
                chosenQf = q;
                // Prefer dedicated compute queue if available on desktop, or primary graphics+compute on mobile
                if ((qfProps[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0u) {
                    break;
                }
            }
        }
        if (chosenQf == UINT32_MAX) {
            continue;
        }

        int score = 10;
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score = 100;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score = 80;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU) score = 40;
        else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) score = 20;

        if (score > bestScore) {
            bestScore = score;
            impl_->physicalDevice = pd;
            impl_->computeQueueFamily = chosenQf;
            impl_->gpuName = props.deviceName;
            impl_->timestampPeriodNs = props.limits.timestampPeriod;
            impl_->timestampsSupported = (qfProps[chosenQf].timestampValidBits > 0) &&
                                         (props.limits.timestampComputeAndGraphics || props.limits.timestampPeriod > 0.0f);
        }
    }

    if (impl_->physicalDevice == VK_NULL_HANDLE) {
        if (err) *err = "No Vulkan compute queue family found";
        impl_->cleanup();
        return false;
    }

    impl_->vk.vkGetPhysicalDeviceMemoryProperties(impl_->physicalDevice, &impl_->memProps);

    const float queuePriority = 1.0f;
    VkDeviceQueueCreateInfo qci{};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = impl_->computeQueueFamily;
    qci.queueCount = 1;
    qci.pQueuePriorities = &queuePriority;

    VkPhysicalDeviceProperties chosenProps{};
    impl_->vk.vkGetPhysicalDeviceProperties(impl_->physicalDevice, &chosenProps);

    VkPhysicalDeviceVulkan13Features vk13Features{};
    vk13Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    bool enableMaintenance4 = false;
    if (chosenProps.apiVersion >= VK_API_VERSION_1_3 && impl_->vk.vkGetPhysicalDeviceFeatures2) {
        VkPhysicalDeviceVulkan13Features queried13{};
        queried13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        VkPhysicalDeviceFeatures2 queried2{};
        queried2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        queried2.pNext = &queried13;
        impl_->vk.vkGetPhysicalDeviceFeatures2(impl_->physicalDevice, &queried2);
        if (queried13.maintenance4 == VK_TRUE) {
            vk13Features.maintenance4 = VK_TRUE;
            enableMaintenance4 = true;
        }
    }

    VkDeviceCreateInfo dci{};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = enableMaintenance4 ? &vk13Features : nullptr;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;

    if (impl_->vk.vkCreateDevice(impl_->physicalDevice, &dci, nullptr, &impl_->device) != VK_SUCCESS) {
        if (err) *err = "vkCreateDevice failed";
        impl_->cleanup();
        return false;
    }

    if (!impl_->vk.loadDevice(impl_->device, err)) {
        impl_->cleanup();
        return false;
    }

    impl_->vk.vkGetDeviceQueue(impl_->device, impl_->computeQueueFamily, 0, &impl_->computeQueue);

    // Command pool & command buffers
    VkCommandPoolCreateInfo cpci{};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = impl_->computeQueueFamily;
    if (impl_->vk.vkCreateCommandPool(impl_->device, &cpci, nullptr, &impl_->cmdPool) != VK_SUCCESS) {
        if (err) *err = "vkCreateCommandPool failed";
        impl_->cleanup();
        return false;
    }

    VkCommandBufferAllocateInfo cbai{};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = impl_->cmdPool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 2;
    VkCommandBuffer cbs[2]{};
    if (impl_->vk.vkAllocateCommandBuffers(impl_->device, &cbai, cbs) != VK_SUCCESS) {
        if (err) *err = "vkAllocateCommandBuffers failed";
        impl_->cleanup();
        return false;
    }
    impl_->cmdBuf = cbs[0];
    impl_->lutCmdBuf = cbs[1];

    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (impl_->vk.vkCreateFence(impl_->device, &fci, nullptr, &impl_->fence) != VK_SUCCESS ||
        impl_->vk.vkCreateFence(impl_->device, &fci, nullptr, &impl_->lutFence) != VK_SUCCESS) {
        if (err) *err = "vkCreateFence failed";
        impl_->cleanup();
        return false;
    }

    if (impl_->timestampsSupported) {
        VkQueryPoolCreateInfo qpci{};
        qpci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qpci.queryCount = 8;
        if (impl_->vk.vkCreateQueryPool(impl_->device, &qpci, nullptr, &impl_->queryPool) != VK_SUCCESS ||
            impl_->vk.vkCreateQueryPool(impl_->device, &qpci, nullptr, &impl_->lutQueryPool) != VK_SUCCESS) {
            impl_->timestampsSupported = false;
        }
    }

    // Descriptor Pool (ample for all 10 sets including Pass 3C DIR + streaming preview)
    VkDescriptorPoolSize poolSizes[3]{};
    poolSizes[0] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 24};
    poolSizes[1] = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 40};
    poolSizes[2] = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 20};

    VkDescriptorPoolCreateInfo dpci{};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = 24;
    dpci.poolSizeCount = 3;
    dpci.pPoolSizes = poolSizes;
    if (impl_->vk.vkCreateDescriptorPool(impl_->device, &dpci, nullptr, &impl_->descPool) != VK_SUCCESS) {
        if (err) *err = "vkCreateDescriptorPool failed";
        impl_->cleanup();
        return false;
    }

    // Create Descriptor Set Layouts
    impl_->demosaicDsl = impl_->createDsl({
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    });
    impl_->downsampleDsl = impl_->createDsl({
        {0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    });
    impl_->halationDsl = impl_->createDsl({
        {0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    });
    impl_->emulsionDsl = impl_->createDsl({
        {0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    });
    impl_->outputDsl = impl_->createDsl({
        {0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,  1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    });
    impl_->lutDsl = impl_->createDsl({
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    });

    if (!impl_->demosaicDsl || !impl_->downsampleDsl || !impl_->halationDsl ||
        !impl_->emulsionDsl || !impl_->outputDsl || !impl_->lutDsl) {
        if (err) *err = "Failed to create Vulkan descriptor set layouts";
        impl_->cleanup();
        return false;
    }

    // Create all 8 Vulkan Compute Pipelines from embedded SPIR-V
    if (!impl_->createComputePipeline(spv::kSpv_demosaic, spv::kSpv_demosaic_size,
                                      impl_->demosaicDsl, 0, impl_->demosaicPl, impl_->demosaicPipe, err) ||
        !impl_->createComputePipeline(spv::kSpv_downsample, spv::kSpv_downsample_size,
                                      impl_->downsampleDsl, sizeof(DownsamplePushConstants), impl_->downsamplePl, impl_->downsamplePipe, err) ||
        !impl_->createComputePipeline(spv::kSpv_halation, spv::kSpv_halation_size,
                                      impl_->halationDsl, sizeof(HalationPushConstants), impl_->halationPl, impl_->halationPipe, err) ||
        !impl_->createComputePipeline(spv::kSpv_emulsion_hybrid, spv::kSpv_emulsion_hybrid_size,
                                      impl_->emulsionDsl, sizeof(HybridPushConstants), impl_->hybridPl, impl_->hybridPipe, err) ||
        !impl_->createComputePipeline(spv::kSpv_emulsion_montecarlo, spv::kSpv_emulsion_montecarlo_size,
                                      impl_->emulsionDsl, sizeof(vk::MonteCarloPushConstants), impl_->mcPl, impl_->mcPipe, err) ||
        !impl_->createComputePipeline(spv::kSpv_dir_diffusion, spv::kSpv_dir_diffusion_size,
                                      impl_->halationDsl, sizeof(DirDiffusionPushConstants), impl_->dirPl, impl_->dirPipe, err) ||
        !impl_->createComputePipeline(spv::kSpv_output_transform, spv::kSpv_output_transform_size,
                                      impl_->outputDsl, sizeof(vk::OutputPushConstants), impl_->outputPl, impl_->outputPipe, err) ||
        !impl_->createComputePipeline(spv::kSpv_bake_lut3d, spv::kSpv_bake_lut3d_size,
                                      impl_->lutDsl, sizeof(BakeLutPushConstants), impl_->lutPl, impl_->lutPipe, err)) {
        impl_->cleanup();
        return false;
    }

    // Allocate Descriptor Sets
    impl_->demosaicDs = impl_->allocDescSet(impl_->demosaicDsl);
    impl_->downsampleDs = impl_->allocDescSet(impl_->downsampleDsl);
    impl_->halationHDs = impl_->allocDescSet(impl_->halationDsl);
    impl_->halationVDs = impl_->allocDescSet(impl_->halationDsl);
    impl_->emulsionDs = impl_->allocDescSet(impl_->emulsionDsl);
    impl_->dirHDs = impl_->allocDescSet(impl_->halationDsl);
    impl_->dirVDs = impl_->allocDescSet(impl_->halationDsl);
    impl_->outputDs = impl_->allocDescSet(impl_->outputDsl);
    impl_->outputPreviewDs = impl_->allocDescSet(impl_->outputDsl);
    impl_->lutDs = impl_->allocDescSet(impl_->lutDsl);

    // Persistent UBOs & 33x33x33 LUT output buffer
    constexpr VkDeviceSize kLutBytes = 33u * 33u * 33u * 4u;
    if (!impl_->createHostBuffer(sizeof(Pass1ParamsUboData), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, impl_->pass1Ubo, err) ||
        !impl_->createHostBuffer(sizeof(FilmStockUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, impl_->stockUbo, err) ||
        !impl_->createHostBuffer(sizeof(FilmStockUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, impl_->lutStockUbo, err) ||
        !impl_->createHostBuffer(kLutBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, impl_->lutOutBuf, err)) {
        impl_->cleanup();
        return false;
    }

    // Bind persistent LUT3D descriptor set once
    {
        VkDescriptorBufferInfo lutUboInfo{impl_->lutStockUbo.buffer, 0, sizeof(FilmStockUBO)};
        VkDescriptorBufferInfo lutOutInfo{impl_->lutOutBuf.buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w[2]{};
        w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, impl_->lutDs, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &lutUboInfo, nullptr};
        w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, impl_->lutDs, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &lutOutInfo, nullptr};
        impl_->vk.vkUpdateDescriptorSets(impl_->device, 2, w, 0, nullptr);
    }

    impl_->initialized = true;
    return true;
}

void FilmPipeline::shutdown() {
    cancelCurrentRender();
    std::lock_guard<std::mutex> lock(impl_->stateMutex);
    impl_->cleanup();
}

bool FilmPipeline::isInitialized() const {
    return impl_->initialized;
}

bool FilmPipeline::loadNegative(const RawImage& raw, std::string* err) {
    std::lock_guard<std::mutex> lock(impl_->stateMutex);
    if (!impl_->initialized) {
        if (err) *err = "FilmPipeline is not initialized";
        return false;
    }
    if (raw.meta.width == 0 || raw.meta.height == 0) {
        if (err) *err = "RawImage has zero dimensions";
        return false;
    }

    const size_t channels = (raw.meta.format == RawPixelFormat::LINEAR_RAW_RGB16) ? 3u : 1u;
    const size_t expectedSamples = static_cast<size_t>(raw.meta.width) * raw.meta.height * channels;
    if (raw.pixels.size() < expectedSamples) {
        if (err) *err = "RawImage pixel buffer smaller than width * height * channels";
        return false;
    }

    // Upload raw 16-bit pixels (padded to 4-byte boundary for uint32 SSBO reads)
    const VkDeviceSize rawBytes = ((expectedSamples * sizeof(uint16_t)) + 3u) & ~static_cast<VkDeviceSize>(3u);
    if (!impl_->createHostBuffer(rawBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, impl_->rawPixelBuf, err)) {
        return false;
    }
    std::memcpy(impl_->rawPixelBuf.mapped, raw.pixels.data(), expectedSamples * sizeof(uint16_t));
    impl_->flushBuffer(impl_->rawPixelBuf);

    // Flatten OpcodeList2 GainMaps into descriptor + float data SSBOs
    std::vector<GpuGainMapDesc> gmDescs;
    std::vector<float> gmValues;
    for (const GainMap& gm : raw.meta.opcodeList2GainMaps) {
        if (gm.gains.empty()) continue;
        GpuGainMapDesc desc{};
        desc.bounds[0] = gm.top;
        desc.bounds[1] = gm.left;
        desc.bounds[2] = gm.bottom > gm.top ? gm.bottom : raw.meta.height;
        desc.bounds[3] = gm.right > gm.left ? gm.right : raw.meta.width;
        desc.layoutInfo[0] = gm.plane;
        desc.layoutInfo[1] = std::max(gm.planes, 1u);
        desc.layoutInfo[2] = std::max(gm.rowPitch, 1u);
        desc.layoutInfo[3] = std::max(gm.colPitch, 1u);
        desc.gridInfo[0] = std::max(gm.mapPointsV, 1u);
        desc.gridInfo[1] = std::max(gm.mapPointsH, 1u);
        desc.gridInfo[2] = std::max(gm.mapPlanes, 1u);
        desc.gridInfo[3] = static_cast<uint32_t>(gmValues.size());
        desc.spacing[0] = static_cast<float>(gm.mapSpacingV);
        desc.spacing[1] = static_cast<float>(gm.mapSpacingH);
        desc.spacing[2] = static_cast<float>(gm.mapOriginV);
        desc.spacing[3] = static_cast<float>(gm.mapOriginH);
        gmDescs.push_back(desc);
        gmValues.insert(gmValues.end(), gm.gains.begin(), gm.gains.end());
    }
    impl_->gainMapCount = static_cast<uint32_t>(gmDescs.size());

    const VkDeviceSize gmDescBytes = std::max<VkDeviceSize>(gmDescs.size() * sizeof(GpuGainMapDesc), 64u);
    const VkDeviceSize gmDataBytes = std::max<VkDeviceSize>(gmValues.size() * sizeof(float), 64u);
    if (!impl_->createHostBuffer(gmDescBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, impl_->gainMapDescBuf, err) ||
        !impl_->createHostBuffer(gmDataBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, impl_->gainMapDataBuf, err)) {
        return false;
    }
    if (!gmDescs.empty()) {
        std::memcpy(impl_->gainMapDescBuf.mapped, gmDescs.data(), gmDescs.size() * sizeof(GpuGainMapDesc));
        impl_->flushBuffer(impl_->gainMapDescBuf);
    }
    if (!gmValues.empty()) {
        std::memcpy(impl_->gainMapDataBuf.mapped, gmValues.data(), gmValues.size() * sizeof(float));
        impl_->flushBuffer(impl_->gainMapDataBuf);
    }

    // Determine validated ActiveArea crop per DNG spec (tag 50829)
    uint32_t actLeft = raw.meta.activeLeft;
    uint32_t actTop = raw.meta.activeTop;
    uint32_t actRight = raw.meta.activeRight;
    uint32_t actBottom = raw.meta.activeBottom;
    if (actRight <= actLeft || actBottom <= actTop ||
        actRight > raw.meta.width || actBottom > raw.meta.height) {
        actLeft = 0u;
        actTop = 0u;
        actRight = raw.meta.width;
        actBottom = raw.meta.height;
    }
    const uint32_t actW = actRight - actLeft;
    const uint32_t actH = actBottom - actTop;

    // Create full-resolution RGBA16F Pass 1 VRAM cache image sized to ActiveArea
    if (!impl_->createStorageImageRgba16f(actW, actH, impl_->pass1FullImg, err)) {
        return false;
    }
    if (!impl_->transitionImagesToGeneral({impl_->pass1FullImg.image}, err)) {
        return false;
    }

    impl_->activeMeta = raw.meta;
    impl_->activeLeft = actLeft;
    impl_->activeTop = actTop;
    impl_->activeWidth = actW;
    impl_->activeHeight = actH;
    impl_->hasNegative = true;
    impl_->pass1CacheKey = Pass1CacheKey{};
    impl_->updateDemosaicDescriptorSet();

    // If working buffers were already allocated, rebind downsample source to the new pass1FullImg
    if (impl_->pass1WorkImg.view != VK_NULL_HANDLE) {
        impl_->updateWorkingDescriptorSets();
    }

    // Warm Pass 1 VRAM cache immediately with default Daylight Assisted WB
    impl_->cancelRequested.store(false, std::memory_order_release);
    float warmPass1Ms = 0.0f;
    if (!impl_->runPass1(WbMode::ASSISTED_STOCK_NATIVE, 5500.0f, 0.0f, 0.0f,
                         GpuPriority::FOREGROUND_DARKROOM, warmPass1Ms, err)) {
        impl_->hasNegative = false;
        return false;
    }

    return true;
}

FrameOutput FilmPipeline::render(
    const DarkroomParams& params,
    GpuPriority priority,
    std::function<void(const TileProgressEvent&, const uint8_t*)> onTile) {

    FrameOutput out{};
    out.target = params.outputTarget;

    if (impl_->scheduler.shouldYieldBackground(priority)) {
        out.telemetry.cancelled = true;
        return out;
    }

    std::lock_guard<std::mutex> lock(impl_->stateMutex);
    out.telemetry.gpuName = impl_->gpuName;

    if (!impl_->initialized) {
        out.error = "FilmPipeline is not initialized";
        return out;
    }
    if (!impl_->hasNegative) {
        out.error = "No negative loaded; call loadNegative() first";
        return out;
    }

    impl_->cancelRequested.store(false, std::memory_order_release);
    if (!impl_->scheduler.yieldIfNeeded(priority, impl_->cancelRequested)) {
        out.telemetry.cancelled = true;
        return out;
    }
    const auto isCancelledOrYielded = [&]() {
        return impl_->cancelRequested.load(std::memory_order_acquire) ||
               impl_->scheduler.shouldYieldBackground(priority);
    };
    const auto totalStart = std::chrono::steady_clock::now();

    const uint32_t fullW = impl_->activeWidth > 0 ? impl_->activeWidth : impl_->activeMeta.width;
    const uint32_t fullH = impl_->activeHeight > 0 ? impl_->activeHeight : impl_->activeMeta.height;

    // Determine working resolution and resolution-independent effectiveShortEdge
    uint32_t reqW = fullW;
    uint32_t reqH = fullH;
    uint32_t roiX = 0;
    uint32_t roiY = 0;
    uint32_t downsampleMode = 1u; // FULL_RES
    float effectiveShortEdge = static_cast<float>(std::min(fullW, fullH));

    if (params.renderScale == RenderScale::PROXY_2MP) {
        downsampleMode = 0u;
        constexpr double kTargetPixels = 2'000'000.0;
        const double curPixels = static_cast<double>(fullW) * static_cast<double>(fullH);
        if (curPixels > kTargetPixels) {
            const double scale = std::sqrt(kTargetPixels / curPixels);
            reqW = std::max(2u, static_cast<uint32_t>(std::round(fullW * scale)) & ~1u);
            reqH = std::max(2u, static_cast<uint32_t>(std::round(fullH * scale)) & ~1u);
        }
        effectiveShortEdge = static_cast<float>(std::min(reqW, reqH));
    } else if (params.renderScale == RenderScale::ROI_TILE_1TO1) {
        downsampleMode = 2u;
        uint32_t rw = params.roi.width > 0 ? params.roi.width : std::min(1024u, fullW);
        uint32_t rh = params.roi.height > 0 ? params.roi.height : std::min(1024u, fullH);
        rw = std::clamp(rw, 16u, fullW);
        rh = std::clamp(rh, 16u, fullH);
        roiX = std::min(params.roi.x, fullW - rw);
        roiY = std::min(params.roi.y, fullH - rh);
        reqW = rw;
        reqH = rh;
        // ROI is 1:1 full-res sensor scale -> preserve full-frame angular halation/grain size
        effectiveShortEdge = static_cast<float>(std::min(fullW, fullH));
    }

    const bool needP010 = (params.outputTarget == OutputTarget::EXPORT_P010_P3);
    if (!impl_->ensureWorkingResources(reqW, reqH, needP010, &out.error)) {
        return out;
    }

    // Upload FilmStockUBO
    const FilmStockUBO& stockData = impl_->resolveStockUbo(params.stock);
    std::memcpy(impl_->stockUbo.mapped, &stockData, sizeof(FilmStockUBO));
    impl_->flushBuffer(impl_->stockUbo);

    // -------------------------------------------------------------------------
    // Pass 1: Use VRAM cache unless WB mode / stock native Kelvin / Temp / Tint changed
    // -------------------------------------------------------------------------
    const float stockNativeK = stockData.stockMeta[0];
    if (!impl_->pass1CacheKey.matches(params.wbMode, stockNativeK, params.tempShiftK, params.tintShift)) {
        if (!impl_->scheduler.yieldIfNeeded(priority, impl_->cancelRequested)) {
            out.telemetry.cancelled = true;
            return out;
        }
        if (!impl_->runPass1(params.wbMode, stockNativeK, params.tempShiftK, params.tintShift,
                             priority, out.telemetry.pass1Ms, &out.error)) {
            out.telemetry.cancelled = isCancelledOrYielded();
            return out;
        }
    }

    // -------------------------------------------------------------------------
    // Proxy / Full / ROI downsample + exposureEv scaling into pass1WorkImg
    // -------------------------------------------------------------------------
    if (!impl_->scheduler.yieldIfNeeded(priority, impl_->cancelRequested)) {
        out.telemetry.cancelled = true;
        return out;
    }

    const float exposureScale = std::pow(2.0f, params.exposureEv);
    float downsampleMs = 0.0f;
    {
        DownsamplePushConstants dsPc{};
        dsPc.fullWidth = fullW;
        dsPc.fullHeight = fullH;
        dsPc.dstWidth = reqW;
        dsPc.dstHeight = reqH;
        dsPc.mode = downsampleMode;
        dsPc.roiX = roiX;
        dsPc.roiY = roiY;
        dsPc.exposureScale = exposureScale;

        if (!impl_->submitTimedCommands(
                priority,
                [&](VkCommandBuffer cb) {
                    impl_->vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->downsamplePipe);
                    impl_->vk.vkCmdBindDescriptorSets(
                        cb, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->downsamplePl,
                        0, 1, &impl_->downsampleDs, 0, nullptr);
                    impl_->vk.vkCmdPushConstants(
                        cb, impl_->downsamplePl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(dsPc), &dsPc);
                    impl_->vk.vkCmdDispatch(cb, divCeil(reqW, 16u), divCeil(reqH, 16u), 1u);

                    VkImageMemoryBarrier barrier{};
                    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                    barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
                    barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
                    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    barrier.image = impl_->pass1WorkImg.image;
                    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                    impl_->vk.vkCmdPipelineBarrier(
                        cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        0, 0, nullptr, 0, nullptr, 1, &barrier);
                },
                downsampleMs,
                &out.error)) {
            out.telemetry.cancelled = isCancelledOrYielded();
            return out;
        }
        out.telemetry.pass1Ms += downsampleMs;
    }

    // -------------------------------------------------------------------------
    // Pass 2: Physical Film Halation (Separable H + V Dual-Exponential PSF)
    // -------------------------------------------------------------------------
    if (!impl_->scheduler.yieldIfNeeded(priority, impl_->cancelRequested)) {
        out.telemetry.cancelled = true;
        return out;
    }

    {
        HalationPushConstants hPc{};
        hPc.width = reqW;
        hPc.height = reqH;
        hPc.passStage = 0u;
        hPc.effectiveShortEdge = effectiveShortEdge;
        hPc.userStrength = params.halationStrength;

        HalationPushConstants vPc = hPc;
        vPc.passStage = 1u;

        if (!impl_->submitTimedCommands(
                priority,
                [&](VkCommandBuffer cb) {
                    const uint32_t gx = divCeil(reqW, 16u);
                    const uint32_t gy = divCeil(reqH, 16u);

                    // Stage 0: Highlight extract + Horizontal scatter
                    impl_->vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->halationPipe);
                    impl_->vk.vkCmdBindDescriptorSets(
                        cb, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->halationPl,
                        0, 1, &impl_->halationHDs, 0, nullptr);
                    impl_->vk.vkCmdPushConstants(
                        cb, impl_->halationPl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(hPc), &hPc);
                    impl_->vk.vkCmdDispatch(cb, gx, gy, 1u);

                    VkImageMemoryBarrier b1{};
                    b1.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                    b1.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                    b1.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                    b1.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
                    b1.newLayout = VK_IMAGE_LAYOUT_GENERAL;
                    b1.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    b1.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    b1.image = impl_->pass2TempImg.image;
                    b1.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                    impl_->vk.vkCmdPipelineBarrier(
                        cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        0, 0, nullptr, 0, nullptr, 1, &b1);

                    // Stage 1: Vertical scatter + Back-reflection injection
                    impl_->vk.vkCmdBindDescriptorSets(
                        cb, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->halationPl,
                        0, 1, &impl_->halationVDs, 0, nullptr);
                    impl_->vk.vkCmdPushConstants(
                        cb, impl_->halationPl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(vPc), &vPc);
                    impl_->vk.vkCmdDispatch(cb, gx, gy, 1u);

                    VkImageMemoryBarrier b2 = b1;
                    b2.image = impl_->pass2OutImg.image;
                    impl_->vk.vkCmdPipelineBarrier(
                        cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        0, 0, nullptr, 0, nullptr, 1, &b2);
                },
                out.telemetry.pass2Ms,
                &out.error)) {
            out.telemetry.cancelled = isCancelledOrYielded();
            return out;
        }
    }

    // -------------------------------------------------------------------------
    // Pass 3: Film Emulsion (3A Hybrid vs 3B Tile-Chunked Monte Carlo)
    // -------------------------------------------------------------------------
    if (!impl_->scheduler.yieldIfNeeded(priority, impl_->cancelRequested)) {
        out.telemetry.cancelled = true;
        return out;
    }

    bool pass4AlreadyRendered = false;
    if (params.emulsionMode == EmulsionMode::MONTE_CARLO) {
        vk::TileDispatchContext tileCtx{};
        tileCtx.vk = &impl_->vk;
        tileCtx.device = impl_->device;
        tileCtx.computeQueue = impl_->computeQueue;
        tileCtx.cmdBuf = impl_->cmdBuf;
        tileCtx.fence = impl_->fence;
        tileCtx.queryPool = impl_->queryPool;
        tileCtx.timestampPeriodNs = impl_->timestampPeriodNs;
        tileCtx.timestampsSupported = impl_->timestampsSupported;
        tileCtx.mcPipeline = impl_->mcPipe;
        tileCtx.mcPipelineLayout = impl_->mcPl;
        tileCtx.mcDescSet = impl_->emulsionDs;
        tileCtx.outputPipeline = impl_->outputPipe;
        tileCtx.outputPipelineLayout = impl_->outputPl;
        tileCtx.outputDescSet = impl_->outputPreviewDs;
        tileCtx.pass3Image = impl_->pass3RawImg.image;
        tileCtx.rgbaOutMemory = impl_->rgbaOutBuf.memory;
        tileCtx.rgbaOutMapped = static_cast<const uint8_t*>(impl_->rgbaOutBuf.mapped);
        tileCtx.rgbaOutHostCoherent = impl_->rgbaOutBuf.hostCoherent;
        tileCtx.scheduler = &impl_->scheduler;
        tileCtx.cancelFlag = &impl_->cancelRequested;

        const vk::TileRunResult tr = vk::TileScheduler::executeMonteCarloTiles(
            tileCtx, reqW, reqH, roiX, roiY, effectiveShortEdge, params, priority, onTile);

        out.telemetry.pass3Ms = tr.totalMcGpuMs;
        out.telemetry.pass4Ms = tr.totalOutputGpuMs;
        out.telemetry.tilesCompleted = tr.tilesCompleted;
        out.telemetry.cancelled = tr.cancelled;

        if (!tr.ok) {
            out.error = tr.error;
            return out;
        }
        pass4AlreadyRendered = tr.progressiveOutputRendered;
    } else {
        HybridPushConstants hybPc{};
        hybPc.width = reqW;
        hybPc.height = reqH;
        hybPc.roiOriginX = roiX;
        hybPc.roiOriginY = roiY;
        hybPc.effectiveShortEdge = effectiveShortEdge;
        hybPc.userGrainStrength = params.grainStrength;
        hybPc.seed = params.mcSeed;

        if (!impl_->submitTimedCommands(
                priority,
                [&](VkCommandBuffer cb) {
                    impl_->vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->hybridPipe);
                    impl_->vk.vkCmdBindDescriptorSets(
                        cb, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->hybridPl,
                        0, 1, &impl_->emulsionDs, 0, nullptr);
                    impl_->vk.vkCmdPushConstants(
                        cb, impl_->hybridPl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(hybPc), &hybPc);
                    impl_->vk.vkCmdDispatch(cb, divCeil(reqW, 16u), divCeil(reqH, 16u), 1u);

                    VkImageMemoryBarrier barrier{};
                    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                    barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
                    barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
                    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    barrier.image = impl_->pass3RawImg.image;
                    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                    impl_->vk.vkCmdPipelineBarrier(
                        cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        0, 0, nullptr, 0, nullptr, 1, &barrier);
                },
                out.telemetry.pass3Ms,
                &out.error)) {
            out.telemetry.cancelled = isCancelledOrYielded();
            return out;
        }
        out.telemetry.tilesCompleted = 1u;
    }

    // -------------------------------------------------------------------------
    // Pass 3C: Spatial DIR Coupler Chemical Diffusion & Mackie-Line Edge Acutance
    // (runs seamlessly over the full working frame after BOTH Pass 3A and Pass 3B)
    // -------------------------------------------------------------------------
    if (!impl_->scheduler.yieldIfNeeded(priority, impl_->cancelRequested)) {
        out.telemetry.cancelled = true;
        return out;
    }

    {
        DirDiffusionPushConstants dirHPc{};
        dirHPc.width = reqW;
        dirHPc.height = reqH;
        dirHPc.passStage = 0u;
        dirHPc.effectiveShortEdge = effectiveShortEdge;

        DirDiffusionPushConstants dirVPc = dirHPc;
        dirVPc.passStage = 1u;

        float dirMs = 0.0f;
        if (!impl_->submitTimedCommands(
                priority,
                [&](VkCommandBuffer cb) {
                    const uint32_t gx = divCeil(reqW, 16u);
                    const uint32_t gy = divCeil(reqH, 16u);

                    // Stage 0: Horizontal chemical spread (pass3Raw -> pass2Temp)
                    impl_->vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->dirPipe);
                    impl_->vk.vkCmdBindDescriptorSets(
                        cb, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->dirPl,
                        0, 1, &impl_->dirHDs, 0, nullptr);
                    impl_->vk.vkCmdPushConstants(
                        cb, impl_->dirPl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(dirHPc), &dirHPc);
                    impl_->vk.vkCmdDispatch(cb, gx, gy, 1u);

                    VkImageMemoryBarrier b1{};
                    b1.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                    b1.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                    b1.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                    b1.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
                    b1.newLayout = VK_IMAGE_LAYOUT_GENERAL;
                    b1.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    b1.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    b1.image = impl_->pass2TempImg.image;
                    b1.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                    impl_->vk.vkCmdPipelineBarrier(
                        cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        0, 0, nullptr, 0, nullptr, 1, &b1);

                    // Stage 1: Vertical spread + cross-layer DIR + intra-layer Mackie lines (pass3Out)
                    impl_->vk.vkCmdBindDescriptorSets(
                        cb, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->dirPl,
                        0, 1, &impl_->dirVDs, 0, nullptr);
                    impl_->vk.vkCmdPushConstants(
                        cb, impl_->dirPl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(dirVPc), &dirVPc);
                    impl_->vk.vkCmdDispatch(cb, gx, gy, 1u);

                    VkImageMemoryBarrier b2 = b1;
                    b2.image = impl_->pass3OutImg.image;
                    impl_->vk.vkCmdPipelineBarrier(
                        cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        0, 0, nullptr, 0, nullptr, 1, &b2);
                },
                dirMs,
                &out.error)) {
            out.telemetry.cancelled = isCancelledOrYielded();
            return out;
        }
        out.telemetry.pass3Ms += dirMs;
    }

    // -------------------------------------------------------------------------
    // Pass 4: Print / Scanner Curve, X-Ray Visualizer & Target Output Transform
    // -------------------------------------------------------------------------
    const uint32_t p010StrideY = (reqW + 1u) & ~1u;
    if (!pass4AlreadyRendered) {
        if (!impl_->scheduler.yieldIfNeeded(priority, impl_->cancelRequested)) {
            out.telemetry.cancelled = true;
            return out;
        }

        vk::OutputPushConstants outPc{};
        outPc.workWidth = reqW;
        outPc.workHeight = reqH;
        outPc.tileOriginX = 0u;
        outPc.tileOriginY = 0u;
        outPc.tileWidth = reqW;
        outPc.tileHeight = reqH;
        outPc.outputTarget = static_cast<uint32_t>(params.outputTarget);
        outPc.xrayStage = static_cast<uint32_t>(params.xrayStage);
        outPc.wbMode = static_cast<uint32_t>(params.wbMode);
        outPc.p010StrideY = p010StrideY;
        outPc.enlargerC = params.enlargerC;
        outPc.enlargerM = params.enlargerM;
        outPc.enlargerY = params.enlargerY;
        outPc.applyInlineDir = 0u;

        float pass4Ms = 0.0f;
        if (!impl_->submitTimedCommands(
                priority,
                [&](VkCommandBuffer cb) {
                    impl_->vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->outputPipe);
                    impl_->vk.vkCmdBindDescriptorSets(
                        cb, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->outputPl,
                        0, 1, &impl_->outputDs, 0, nullptr);
                    impl_->vk.vkCmdPushConstants(
                        cb, impl_->outputPl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(outPc), &outPc);
                    impl_->vk.vkCmdDispatch(cb, divCeil(reqW, 16u), divCeil(reqH, 16u), 1u);

                    VkMemoryBarrier hostBarrier{};
                    hostBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
                    hostBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                    hostBarrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
                    impl_->vk.vkCmdPipelineBarrier(
                        cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                        0, 1, &hostBarrier, 0, nullptr, 0, nullptr);
                },
                pass4Ms,
                &out.error)) {
            out.telemetry.cancelled = isCancelledOrYielded();
            return out;
        }
        out.telemetry.pass4Ms += pass4Ms;
    }

    // -------------------------------------------------------------------------
    // Host Readback into FrameOutput
    // -------------------------------------------------------------------------
    out.width = reqW;
    out.height = reqH;

    if (params.outputTarget == OutputTarget::DISPLAY_RGBA8) {
        impl_->invalidateBuffer(impl_->rgbaOutBuf);
        const size_t totalBytes = static_cast<size_t>(reqW) * reqH * 4u;
        out.rgba8.resize(totalBytes);
        std::memcpy(out.rgba8.data(), impl_->rgbaOutBuf.mapped, totalBytes);
    } else if (params.outputTarget == OutputTarget::EXPORT_SRGB_RGB8) {
        impl_->invalidateBuffer(impl_->rgbaOutBuf);
        const size_t pixelCount = static_cast<size_t>(reqW) * reqH;
        out.rgb8.resize(pixelCount * 3u);
        const auto* src = static_cast<const uint8_t*>(impl_->rgbaOutBuf.mapped);
        uint8_t* dst = out.rgb8.data();
        for (size_t i = 0; i < pixelCount; ++i) {
            dst[i * 3u + 0u] = src[i * 4u + 0u];
            dst[i * 3u + 1u] = src[i * 4u + 1u];
            dst[i * 3u + 2u] = src[i * 4u + 2u];
        }
    } else if (params.outputTarget == OutputTarget::EXPORT_P010_P3) {
        impl_->invalidateBuffer(impl_->p010YOutBuf);
        impl_->invalidateBuffer(impl_->p010UVOutBuf);

        const size_t yCount = static_cast<size_t>(p010StrideY) * reqH;
        const size_t uvCount = static_cast<size_t>(p010StrideY) * ((reqH + 1u) / 2u);
        out.p010Y.resize(yCount);
        out.p010UV.resize(uvCount);
        std::memcpy(out.p010Y.data(), impl_->p010YOutBuf.mapped, yCount * sizeof(uint16_t));
        std::memcpy(out.p010UV.data(), impl_->p010UVOutBuf.mapped, uvCount * sizeof(uint16_t));
    }

    const auto totalEnd = std::chrono::steady_clock::now();
    out.telemetry.totalMs =
        std::chrono::duration<float, std::milli>(totalEnd - totalStart).count();
    out.ok = true;
    return out;
}

void FilmPipeline::cancelCurrentRender() {
    impl_->cancelRequested.store(true, std::memory_order_release);
    impl_->scheduler.notifyAll();
}

void FilmPipeline::setForegroundActive(bool active) {
    impl_->scheduler.setForegroundActive(active);
}

Lut3DData FilmPipeline::bakeViewfinderLut3D(StockId stock, float exposureEv) {
    Lut3DData out{};
    out.size = 33u;

    std::lock_guard<std::mutex> lock(impl_->lutMutex);
    if (!impl_->initialized) {
        return out;
    }

    const FilmStockUBO& stockData = impl_->resolveStockUbo(stock);
    std::memcpy(impl_->lutStockUbo.mapped, &stockData, sizeof(FilmStockUBO));
    impl_->flushBuffer(impl_->lutStockUbo);

    std::atomic<bool> noCancel{false};
    vk::ScopedQueueSlice slice(impl_->scheduler, GpuPriority::FOREGROUND_DARKROOM, noCancel);
    if (!slice.acquired()) {
        return out;
    }

    const auto wallStart = std::chrono::steady_clock::now();

    impl_->vk.vkResetFences(impl_->device, 1, &impl_->lutFence);
    impl_->vk.vkResetCommandBuffer(impl_->lutCmdBuf, 0);

    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    impl_->vk.vkBeginCommandBuffer(impl_->lutCmdBuf, &bi);

    if (impl_->timestampsSupported && impl_->lutQueryPool != VK_NULL_HANDLE) {
        impl_->vk.vkCmdResetQueryPool(impl_->lutCmdBuf, impl_->lutQueryPool, 0, 2);
        impl_->vk.vkCmdWriteTimestamp(
            impl_->lutCmdBuf, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, impl_->lutQueryPool, 0);
    }

    impl_->vk.vkCmdBindPipeline(impl_->lutCmdBuf, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->lutPipe);
    impl_->vk.vkCmdBindDescriptorSets(
        impl_->lutCmdBuf, VK_PIPELINE_BIND_POINT_COMPUTE, impl_->lutPl,
        0, 1, &impl_->lutDs, 0, nullptr);

    BakeLutPushConstants pc{};
    pc.lutSize = 33u;
    pc.exposureScale = std::pow(2.0f, exposureEv);
    impl_->vk.vkCmdPushConstants(
        impl_->lutCmdBuf, impl_->lutPl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);

    const uint32_t groups = divCeil(33u, 4u);
    impl_->vk.vkCmdDispatch(impl_->lutCmdBuf, groups, groups, groups);

    VkMemoryBarrier hostBarrier{};
    hostBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    hostBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    hostBarrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    impl_->vk.vkCmdPipelineBarrier(
        impl_->lutCmdBuf, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &hostBarrier, 0, nullptr, 0, nullptr);

    if (impl_->timestampsSupported && impl_->lutQueryPool != VK_NULL_HANDLE) {
        impl_->vk.vkCmdWriteTimestamp(
            impl_->lutCmdBuf, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, impl_->lutQueryPool, 1);
    }

    impl_->vk.vkEndCommandBuffer(impl_->lutCmdBuf);

    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &impl_->lutCmdBuf;
    if (impl_->vk.vkQueueSubmit(impl_->computeQueue, 1, &si, impl_->lutFence) != VK_SUCCESS) {
        return out;
    }
    if (impl_->vk.vkWaitForFences(impl_->device, 1, &impl_->lutFence, VK_TRUE, 5'000'000'000ULL) != VK_SUCCESS) {
        return out;
    }

    const auto wallEnd = std::chrono::steady_clock::now();
    out.gpuDurationMs = std::chrono::duration<float, std::milli>(wallEnd - wallStart).count();

    if (impl_->timestampsSupported && impl_->lutQueryPool != VK_NULL_HANDLE && impl_->timestampPeriodNs > 0.0f) {
        uint64_t ts[2] = {0, 0};
        if (impl_->vk.vkGetQueryPoolResults(
                impl_->device, impl_->lutQueryPool, 0, 2, sizeof(ts), ts, sizeof(uint64_t),
                VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS && ts[1] >= ts[0]) {
            out.gpuDurationMs = static_cast<float>(ts[1] - ts[0]) * impl_->timestampPeriodNs * 1e-6f;
        }
    }

    impl_->invalidateBuffer(impl_->lutOutBuf);
    constexpr size_t kLutBytes = 33u * 33u * 33u * 4u;
    out.rgba8.resize(kLutBytes);
    std::memcpy(out.rgba8.data(), impl_->lutOutBuf.mapped, kLutBytes);
    return out;
}

bool FilmPipeline::hasActiveNegative() const {
    return impl_->hasNegative;
}

const DngMetadata& FilmPipeline::activeMetadata() const {
    return impl_->activeMeta;
}

void FilmPipeline::setStockUboOverride(StockId stock, const FilmStockUBO* overrideUbo) {
    const size_t idx = static_cast<size_t>(stock);
    if (idx >= static_cast<size_t>(StockId::COUNT)) return;
    std::lock_guard<std::mutex> lock(impl_->stateMutex);
    if (overrideUbo) {
        impl_->overrideUbos[idx] = *overrideUbo;
        impl_->hasOverride[idx] = true;
    } else {
        impl_->hasOverride[idx] = false;
    }
}

std::string FilmPipeline::deviceName() const {
    return impl_->gpuName;
}

} // namespace agx

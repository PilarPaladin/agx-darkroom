#pragma once

#include "gpu_scheduler.h"
#include "vk_loader.h"

#include <agx/film_pipeline.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace agx::vk {

// Must match layout(push_constant) in emulsion_montecarlo.comp
struct MonteCarloPushConstants {
    uint32_t tileOriginX = 0;
    uint32_t tileOriginY = 0;
    uint32_t tileWidth = 0;
    uint32_t tileHeight = 0;
    uint32_t workWidth = 0;
    uint32_t workHeight = 0;
    uint32_t roiOriginX = 0;
    uint32_t roiOriginY = 0;
    float effectiveShortEdge = 1000.0f;
    float userGrainStrength = 1.0f;
    uint32_t mcSeed = 1337u;
};

// Must match layout(push_constant) in output_transform.comp
struct OutputPushConstants {
    uint32_t workWidth = 0;
    uint32_t workHeight = 0;
    uint32_t tileOriginX = 0;
    uint32_t tileOriginY = 0;
    uint32_t tileWidth = 0;
    uint32_t tileHeight = 0;
    uint32_t outputTarget = 0;
    uint32_t xrayStage = 0;
    uint32_t wbMode = 0;
    uint32_t p010StrideY = 0;
    float enlargerC = 0.0f;
    float enlargerM = 0.0f;
    float enlargerY = 0.0f;
    uint32_t applyInlineDir = 0;
};

struct TileDispatchContext {
    const VkDispatch* vk = nullptr;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue computeQueue = VK_NULL_HANDLE;
    VkCommandBuffer cmdBuf = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkQueryPool queryPool = VK_NULL_HANDLE;
    float timestampPeriodNs = 0.0f;
    bool timestampsSupported = false;

    VkPipeline mcPipeline = VK_NULL_HANDLE;
    VkPipelineLayout mcPipelineLayout = VK_NULL_HANDLE;
    VkDescriptorSet mcDescSet = VK_NULL_HANDLE;

    VkPipeline outputPipeline = VK_NULL_HANDLE;
    VkPipelineLayout outputPipelineLayout = VK_NULL_HANDLE;
    VkDescriptorSet outputDescSet = VK_NULL_HANDLE;

    VkImage pass3Image = VK_NULL_HANDLE;
    VkDeviceMemory rgbaOutMemory = VK_NULL_HANDLE;
    const uint8_t* rgbaOutMapped = nullptr;
    bool rgbaOutHostCoherent = true;

    GpuScheduler* scheduler = nullptr;
    const std::atomic<bool>* cancelFlag = nullptr;
};

struct TileRunResult {
    bool ok = false;
    bool cancelled = false;
    bool progressiveOutputRendered = false;
    uint32_t tilesCompleted = 0;
    float totalMcGpuMs = 0.0f;
    float totalOutputGpuMs = 0.0f;
    std::string error;
};

// Strictly dispatches Pass 3B (Monte Carlo) in 128x128 spatial tiles per vkQueueSubmit
// (Adreno 740 TDR guardrail) with VkFence wait, atomic cancel check, GPU priority yield,
// VkQueryPool per-tile timing, and optional live progressive RGBA8 tile callback.
class TileScheduler {
public:
    static constexpr uint32_t kTileSize = 128u;

    static TileRunResult executeMonteCarloTiles(
        const TileDispatchContext& ctx,
        uint32_t workWidth,
        uint32_t workHeight,
        uint32_t roiOriginX,
        uint32_t roiOriginY,
        float effectiveShortEdge,
        const DarkroomParams& params,
        GpuPriority priority,
        const std::function<void(const TileProgressEvent&, const uint8_t*)>& onTile);
};

} // namespace agx::vk

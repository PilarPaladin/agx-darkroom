#include "tile_scheduler.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <vector>

namespace agx::vk {

namespace {

uint32_t divCeil(uint32_t a, uint32_t b) {
    return (a + b - 1u) / b;
}

} // namespace

TileRunResult TileScheduler::executeMonteCarloTiles(
    const TileDispatchContext& ctx,
    uint32_t workWidth,
    uint32_t workHeight,
    uint32_t roiOriginX,
    uint32_t roiOriginY,
    float effectiveShortEdge,
    const DarkroomParams& params,
    GpuPriority priority,
    const std::function<void(const TileProgressEvent&, const uint8_t*)>& onTile) {

    TileRunResult result{};
    if (!ctx.vk || ctx.device == VK_NULL_HANDLE || ctx.computeQueue == VK_NULL_HANDLE ||
        ctx.mcPipeline == VK_NULL_HANDLE || !ctx.scheduler || !ctx.cancelFlag) {
        result.error = "Invalid TileDispatchContext";
        return result;
    }

    const uint32_t tilesX = divCeil(workWidth, kTileSize);
    const uint32_t tilesY = divCeil(workHeight, kTileSize);
    const uint32_t totalTiles = tilesX * tilesY;

    // If a live tile callback is attached, also render each tile's Display P3 RGBA8 preview
    // immediately so the Darkroom UI displays live progressive Monte Carlo convergence.
    const bool runTilePreview =
        static_cast<bool>(onTile) &&
        ctx.outputPipeline != VK_NULL_HANDLE &&
        ctx.rgbaOutMapped != nullptr;
    // Always run full-frame Pass 3C spatial DIR + Pass 4 after all tiles complete so
    // Mackie lines and chemical spread have zero tile-boundary seams.
    const bool previewIsFinalTarget = false;

    std::vector<uint8_t> tileRgbaScratch;
    if (runTilePreview) {
        tileRgbaScratch.resize(static_cast<size_t>(kTileSize) * kTileSize * 4u);
    }

    const uint32_t p010StrideY = (workWidth + 1u) & ~1u;
    uint32_t completed = 0u;

    for (uint32_t ty = 0; ty < tilesY; ++ty) {
        for (uint32_t tx = 0; tx < tilesX; ++tx) {
            if (ctx.cancelFlag->load(std::memory_order_acquire)) {
                result.cancelled = true;
                result.ok = false;
                result.tilesCompleted = completed;
                return result;
            }

            // Yield immediately between tiles if background task and foreground Darkroom is active
            if (!ctx.scheduler->yieldIfNeeded(priority, *ctx.cancelFlag)) {
                result.cancelled = true;
                result.ok = false;
                result.tilesCompleted = completed;
                return result;
            }

            const uint32_t tileX = tx * kTileSize;
            const uint32_t tileY = ty * kTileSize;
            const uint32_t tileW = std::min(kTileSize, workWidth - tileX);
            const uint32_t tileH = std::min(kTileSize, workHeight - tileY);

            float tileMcMs = 0.0f;
            float tileOutMs = 0.0f;

            {
                ScopedQueueSlice queueSlice(*ctx.scheduler, priority, *ctx.cancelFlag);
                if (!queueSlice.acquired()) {
                    result.cancelled = true;
                    result.ok = false;
                    result.tilesCompleted = completed;
                    return result;
                }

                const auto wallStart = std::chrono::steady_clock::now();

                VkResult vr = ctx.vk->vkResetFences(ctx.device, 1, &ctx.fence);
                if (vr != VK_SUCCESS) {
                    result.error = "vkResetFences failed during MC tile dispatch";
                    return result;
                }
                vr = ctx.vk->vkResetCommandBuffer(ctx.cmdBuf, 0);
                if (vr != VK_SUCCESS) {
                    result.error = "vkResetCommandBuffer failed during MC tile dispatch";
                    return result;
                }

                VkCommandBufferBeginInfo beginInfo{};
                beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
                beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                vr = ctx.vk->vkBeginCommandBuffer(ctx.cmdBuf, &beginInfo);
                if (vr != VK_SUCCESS) {
                    result.error = "vkBeginCommandBuffer failed during MC tile dispatch";
                    return result;
                }

                if (ctx.timestampsSupported && ctx.queryPool != VK_NULL_HANDLE) {
                    ctx.vk->vkCmdResetQueryPool(ctx.cmdBuf, ctx.queryPool, 0, 4);
                    ctx.vk->vkCmdWriteTimestamp(
                        ctx.cmdBuf, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, ctx.queryPool, 0);
                }

                // Dispatch single 128x128 Pass 3B Monte Carlo tile
                ctx.vk->vkCmdBindPipeline(ctx.cmdBuf, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.mcPipeline);
                ctx.vk->vkCmdBindDescriptorSets(
                    ctx.cmdBuf, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.mcPipelineLayout,
                    0, 1, &ctx.mcDescSet, 0, nullptr);

                MonteCarloPushConstants mcPc{};
                mcPc.tileOriginX = tileX;
                mcPc.tileOriginY = tileY;
                mcPc.tileWidth = tileW;
                mcPc.tileHeight = tileH;
                mcPc.workWidth = workWidth;
                mcPc.workHeight = workHeight;
                mcPc.roiOriginX = roiOriginX;
                mcPc.roiOriginY = roiOriginY;
                mcPc.effectiveShortEdge = effectiveShortEdge;
                mcPc.userGrainStrength = params.grainStrength;
                mcPc.mcSeed = params.mcSeed;

                ctx.vk->vkCmdPushConstants(
                    ctx.cmdBuf, ctx.mcPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT,
                    0, sizeof(MonteCarloPushConstants), &mcPc);

                ctx.vk->vkCmdDispatch(ctx.cmdBuf, divCeil(tileW, 16u), divCeil(tileH, 16u), 1u);

                // Memory barrier making Pass 3B density writes visible to Pass 4
                VkImageMemoryBarrier pass3Barrier{};
                pass3Barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                pass3Barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                pass3Barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                pass3Barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
                pass3Barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
                pass3Barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                pass3Barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                pass3Barrier.image = ctx.pass3Image;
                pass3Barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

                ctx.vk->vkCmdPipelineBarrier(
                    ctx.cmdBuf,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                    0, 0, nullptr, 0, nullptr, 1, &pass3Barrier);

                if (ctx.timestampsSupported && ctx.queryPool != VK_NULL_HANDLE) {
                    ctx.vk->vkCmdWriteTimestamp(
                        ctx.cmdBuf, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, ctx.queryPool, 1);
                }

                if (runTilePreview) {
                    ctx.vk->vkCmdBindPipeline(
                        ctx.cmdBuf, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.outputPipeline);
                    ctx.vk->vkCmdBindDescriptorSets(
                        ctx.cmdBuf, VK_PIPELINE_BIND_POINT_COMPUTE, ctx.outputPipelineLayout,
                        0, 1, &ctx.outputDescSet, 0, nullptr);

                    OutputPushConstants outPc{};
                    outPc.workWidth = workWidth;
                    outPc.workHeight = workHeight;
                    outPc.tileOriginX = tileX;
                    outPc.tileOriginY = tileY;
                    outPc.tileWidth = tileW;
                    outPc.tileHeight = tileH;
                    outPc.outputTarget = static_cast<uint32_t>(OutputTarget::DISPLAY_RGBA8);
                    outPc.xrayStage = static_cast<uint32_t>(params.xrayStage);
                    outPc.wbMode = static_cast<uint32_t>(params.wbMode);
                    outPc.p010StrideY = p010StrideY;
                    outPc.enlargerC = params.enlargerC;
                    outPc.enlargerM = params.enlargerM;
                    outPc.enlargerY = params.enlargerY;
                    outPc.applyInlineDir = 1u;

                    ctx.vk->vkCmdPushConstants(
                        ctx.cmdBuf, ctx.outputPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT,
                        0, sizeof(OutputPushConstants), &outPc);

                    ctx.vk->vkCmdDispatch(ctx.cmdBuf, divCeil(tileW, 16u), divCeil(tileH, 16u), 1u);

                    // Make RGBA8 output buffer writes visible to host readback
                    VkMemoryBarrier hostBarrier{};
                    hostBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
                    hostBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                    hostBarrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
                    ctx.vk->vkCmdPipelineBarrier(
                        ctx.cmdBuf,
                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        VK_PIPELINE_STAGE_HOST_BIT,
                        0, 1, &hostBarrier, 0, nullptr, 0, nullptr);

                    if (ctx.timestampsSupported && ctx.queryPool != VK_NULL_HANDLE) {
                        ctx.vk->vkCmdWriteTimestamp(
                            ctx.cmdBuf, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, ctx.queryPool, 2);
                    }
                }

                vr = ctx.vk->vkEndCommandBuffer(ctx.cmdBuf);
                if (vr != VK_SUCCESS) {
                    result.error = "vkEndCommandBuffer failed during MC tile dispatch";
                    return result;
                }

                VkSubmitInfo submitInfo{};
                submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
                submitInfo.commandBufferCount = 1;
                submitInfo.pCommandBuffers = &ctx.cmdBuf;

                vr = ctx.vk->vkQueueSubmit(ctx.computeQueue, 1, &submitInfo, ctx.fence);
                if (vr != VK_SUCCESS) {
                    result.error = "vkQueueSubmit failed during MC tile dispatch";
                    return result;
                }

                // Wait per 128x128 tile (5s generous timeout; individual tiles complete in ~5-40 ms)
                constexpr uint64_t kTileTimeoutNs = 5'000'000'000ULL;
                vr = ctx.vk->vkWaitForFences(ctx.device, 1, &ctx.fence, VK_TRUE, kTileTimeoutNs);
                if (vr != VK_SUCCESS) {
                    result.error = "vkWaitForFences timed out or failed on MC tile";
                    return result;
                }

                const auto wallEnd = std::chrono::steady_clock::now();
                const float wallMs =
                    std::chrono::duration<float, std::milli>(wallEnd - wallStart).count();

                bool gotGpuTime = false;
                if (ctx.timestampsSupported && ctx.queryPool != VK_NULL_HANDLE &&
                    ctx.timestampPeriodNs > 0.0f) {
                    uint64_t ts[3] = {0, 0, 0};
                    const uint32_t qCount = runTilePreview ? 3u : 2u;
                    const VkResult qr = ctx.vk->vkGetQueryPoolResults(
                        ctx.device, ctx.queryPool, 0, qCount,
                        sizeof(uint64_t) * qCount, ts, sizeof(uint64_t),
                        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
                    if (qr == VK_SUCCESS && ts[1] >= ts[0]) {
                        tileMcMs = static_cast<float>(ts[1] - ts[0]) * ctx.timestampPeriodNs * 1e-6f;
                        if (runTilePreview && ts[2] >= ts[1]) {
                            tileOutMs = static_cast<float>(ts[2] - ts[1]) * ctx.timestampPeriodNs * 1e-6f;
                        }
                        gotGpuTime = true;
                    }
                }
                if (!gotGpuTime) {
                    tileMcMs = wallMs;
                }

                if (runTilePreview && !ctx.rgbaOutHostCoherent && ctx.rgbaOutMemory != VK_NULL_HANDLE) {
                    VkMappedMemoryRange range{};
                    range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
                    range.memory = ctx.rgbaOutMemory;
                    range.offset = 0;
                    range.size = VK_WHOLE_SIZE;
                    ctx.vk->vkInvalidateMappedMemoryRanges(ctx.device, 1, &range);
                }

                if (runTilePreview) {
                    const size_t rowBytes = static_cast<size_t>(tileW) * 4u;
                    for (uint32_t row = 0; row < tileH; ++row) {
                        const size_t srcOffset =
                            (static_cast<size_t>(tileY + row) * workWidth + tileX) * 4u;
                        const size_t dstOffset = static_cast<size_t>(row) * rowBytes;
                        std::memcpy(tileRgbaScratch.data() + dstOffset,
                                    ctx.rgbaOutMapped + srcOffset,
                                    rowBytes);
                    }
                }
            } // release GPU queue slice before invoking callback

            ++completed;
            result.totalMcGpuMs += tileMcMs;
            result.totalOutputGpuMs += tileOutMs;

            if (onTile) {
                TileProgressEvent ev{};
                ev.tileX = tileX;
                ev.tileY = tileY;
                ev.tileW = tileW;
                ev.tileH = tileH;
                ev.completedTiles = completed;
                ev.totalTiles = totalTiles;
                ev.gpuDurationMs = tileMcMs;
                onTile(ev, runTilePreview ? tileRgbaScratch.data() : nullptr);
            }
        }
    }

    result.ok = true;
    result.tilesCompleted = completed;
    result.progressiveOutputRendered = previewIsFinalTarget;
    return result;
}

} // namespace agx::vk

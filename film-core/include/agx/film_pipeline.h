#pragma once

#include <agx/dng_types.h>
#include <agx/stock_types.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace agx {

struct TileProgressEvent {
    uint32_t tileX = 0;
    uint32_t tileY = 0;
    uint32_t tileW = 0;
    uint32_t tileH = 0;
    uint32_t completedTiles = 0;
    uint32_t totalTiles = 0;
    float gpuDurationMs = 0.0f;
};

struct PipelineTelemetry {
    float pass1Ms = 0.0f;
    float pass2Ms = 0.0f;
    float pass3Ms = 0.0f;
    float pass4Ms = 0.0f;
    float totalMs = 0.0f;
    uint32_t tilesCompleted = 0;
    bool cancelled = false;
    std::string gpuName;
};

struct FrameOutput {
    bool ok = false;
    std::string error;
    uint32_t width = 0;
    uint32_t height = 0;
    OutputTarget target = OutputTarget::DISPLAY_RGBA8;
    std::vector<uint8_t> rgba8;
    std::vector<uint8_t> rgb8;
    std::vector<uint16_t> p010Y;
    std::vector<uint16_t> p010UV;
    PipelineTelemetry telemetry;
};

struct Lut3DData {
    uint32_t size = 33;
    std::vector<uint8_t> rgba8;
    float gpuDurationMs = 0.0f;
};

class FilmPipeline {
public:
    FilmPipeline();
    ~FilmPipeline();

    FilmPipeline(const FilmPipeline&) = delete;
    FilmPipeline& operator=(const FilmPipeline&) = delete;

    bool initialize(std::string* err = nullptr);
    void shutdown();
    bool isInitialized() const;

    bool loadNegative(const RawImage& raw, std::string* err = nullptr);

    FrameOutput render(
        const DarkroomParams& params,
        GpuPriority priority = GpuPriority::FOREGROUND_DARKROOM,
        std::function<void(const TileProgressEvent&, const uint8_t*)> onTile = nullptr);

    void cancelCurrentRender();
    void setForegroundActive(bool active);

    Lut3DData bakeViewfinderLut3D(StockId stock, float exposureEv = 0.0f);

    bool hasActiveNegative() const;
    const DngMetadata& activeMetadata() const;

    // Optional calibration hook for tools/film-cli (--calibrate-stock)
    void setStockUboOverride(StockId stock, const FilmStockUBO* overrideUbo);
    std::string deviceName() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace agx

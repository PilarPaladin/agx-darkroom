#include <agx/dng_loader.h>
#include <agx/film_pipeline.h>
#include <agx/stock_types.h>

#include "calibration.h"
#include "image_writer.h"

#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

void printUsage() {
    std::cout
        << "AgX Darkroom Film CLI Harness (Vulkan 1.3 Compute)\n"
        << "Usage:\n"
        << "  film-cli --input <file.dng> [options] --out <output.png|output.ppm>\n"
        << "  film-cli --synthetic [WxH] [options] --out <output.png>\n"
        << "  film-cli --calibrate-stock <portra400|cinestill800t|trix400|velvia50|gold200|all>\n\n"
        << "Options:\n"
        << "  --stock <name>         Film stock (portra400, cinestill800t, trix400, velvia50, gold200)\n"
        << "  --mode <hybrid|mc>     Emulsion engine (default: hybrid)\n"
        << "  --wb <assisted|analog> WB routing (default: assisted)\n"
        << "  --xray <stage>         final | raw | halation | density (default: final)\n"
        << "  --dump-xray <prefix>   Dump all 4 X-Ray stages (<prefix>_raw/halation/density/final.png)\n"
        << "  --scale <scale>        proxy | full | roi (default: full)\n"
        << "  --roi <x,y,w,h>        1:1 ROI tile rect (implies --scale roi)\n"
        << "  --target <fmt>         rgba8 | srgb | p010 (default: rgba8)\n"
        << "  --ev <float>           Exposure compensation EV (default: 0.0)\n"
        << "  --halation <float>     Halation strength multiplier (default: 1.0)\n"
        << "  --grain <float>        Grain strength multiplier (default: 1.0)\n"
        << "  --temp <float>         WB Temp shift Kelvin (default: 0.0)\n"
        << "  --tint <float>         WB Tint shift (default: 0.0)\n"
        << "  --enlarger <C,M,Y>     Pure Analog CMY enlarger filtration\n"
        << "  --seed <uint>          Monte Carlo / grain PRNG seed (default: 1337)\n"
        << "  --bake-lut <file.bin>  Bake 33x33x33 RGBA8 3D viewfinder LUT via Vulkan\n";
}

bool parseRoi(const std::string& s, agx::RoiRect& out) {
    char c1 = 0, c2 = 0, c3 = 0;
    std::istringstream iss(s);
    return static_cast<bool>(iss >> out.x >> c1 >> out.y >> c2 >> out.width >> c3 >> out.height);
}

bool parseVec3(const std::string& s, float& a, float& b, float& c) {
    char c1 = 0, c2 = 0;
    std::istringstream iss(s);
    return static_cast<bool>(iss >> a >> c1 >> b >> c2 >> c);
}

bool parseSizeWxH(const std::string& s, uint32_t& w, uint32_t& h) {
    char sep = 0;
    std::istringstream iss(s);
    return static_cast<bool>(iss >> w >> sep >> h) && w > 0 && h > 0;
}

bool saveFrameOutput(const std::string& outPath, const agx::FrameOutput& frame) {
    if (frame.target == agx::OutputTarget::EXPORT_P010_P3) {
        std::ofstream f(outPath, std::ios::binary);
        if (!f) return false;
        f.write(reinterpret_cast<const char*>(frame.p010Y.data()),
                static_cast<std::streamsize>(frame.p010Y.size() * sizeof(uint16_t)));
        f.write(reinterpret_cast<const char*>(frame.p010UV.data()),
                static_cast<std::streamsize>(frame.p010UV.size() * sizeof(uint16_t)));
        return f.good();
    }

    const bool isPpm = outPath.size() >= 4 &&
                       outPath.substr(outPath.size() - 4) == ".ppm";

    if (frame.target == agx::OutputTarget::EXPORT_SRGB_RGB8) {
        if (isPpm) {
            return agx::cli::writePpmRgb8(outPath, frame.width, frame.height, frame.rgb8.data());
        }
        return agx::cli::writePngRgba8(outPath, frame.width, frame.height, frame.rgb8.data(), 3u);
    }

    if (isPpm) {
        std::vector<uint8_t> rgb(static_cast<size_t>(frame.width) * frame.height * 3u);
        for (size_t i = 0; i < static_cast<size_t>(frame.width) * frame.height; ++i) {
            rgb[i * 3u + 0u] = frame.rgba8[i * 4u + 0u];
            rgb[i * 3u + 1u] = frame.rgba8[i * 4u + 1u];
            rgb[i * 3u + 2u] = frame.rgba8[i * 4u + 2u];
        }
        return agx::cli::writePpmRgb8(outPath, frame.width, frame.height, rgb.data());
    }
    return agx::cli::writePngRgba8(outPath, frame.width, frame.height, frame.rgba8.data(), 4u);
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        printUsage();
        return 0;
    }

    std::string inputPath;
    std::string outPath = "output.png";
    std::string dumpXrayPrefix;
    std::string bakeLutPath;
    std::string calibrateStockArg;
    bool useSynthetic = false;
    uint32_t synthW = 640u;
    uint32_t synthH = 480u;

    agx::DarkroomParams params{};
    params.renderScale = agx::RenderScale::FULL_RES;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto nextVal = [&](std::string& dst) -> bool {
            if (i + 1 >= argc) return false;
            dst = argv[++i];
            return true;
        };

        if (arg == "--help" || arg == "-h") {
            printUsage();
            return 0;
        } else if (arg == "--input" || arg == "-i") {
            nextVal(inputPath);
        } else if (arg == "--out" || arg == "-o") {
            nextVal(outPath);
        } else if (arg == "--synthetic") {
            useSynthetic = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                uint32_t w = 0, h = 0;
                if (parseSizeWxH(argv[i + 1], w, h)) {
                    synthW = w;
                    synthH = h;
                    ++i;
                }
            }
        } else if (arg == "--calibrate-stock") {
            nextVal(calibrateStockArg);
        } else if (arg == "--stock") {
            std::string v;
            if (nextVal(v) && !agx::stockIdFromString(v.c_str(), params.stock)) {
                std::cerr << "Unknown stock: " << v << "\n";
                return 1;
            }
        } else if (arg == "--mode") {
            std::string v;
            if (nextVal(v)) {
                params.emulsionMode = (v == "mc" || v == "montecarlo" || v == "monte_carlo")
                    ? agx::EmulsionMode::MONTE_CARLO
                    : agx::EmulsionMode::HYBRID;
            }
        } else if (arg == "--wb") {
            std::string v;
            if (nextVal(v)) {
                params.wbMode = (v == "analog" || v == "pure")
                    ? agx::WbMode::PURE_ANALOG_ENLARGER
                    : agx::WbMode::ASSISTED_STOCK_NATIVE;
            }
        } else if (arg == "--xray") {
            std::string v;
            if (nextVal(v)) {
                if (v == "raw") params.xrayStage = agx::XRayStage::PASS1_LINEAR_RAW;
                else if (v == "halation") params.xrayStage = agx::XRayStage::PASS2_HALATION_MAP;
                else if (v == "density") params.xrayStage = agx::XRayStage::PASS3_EMULSION_DENSITY;
                else params.xrayStage = agx::XRayStage::FINAL;
            }
        } else if (arg == "--dump-xray") {
            nextVal(dumpXrayPrefix);
        } else if (arg == "--scale") {
            std::string v;
            if (nextVal(v)) {
                if (v == "proxy") params.renderScale = agx::RenderScale::PROXY_2MP;
                else if (v == "roi") params.renderScale = agx::RenderScale::ROI_TILE_1TO1;
                else params.renderScale = agx::RenderScale::FULL_RES;
            }
        } else if (arg == "--roi") {
            std::string v;
            if (nextVal(v) && parseRoi(v, params.roi)) {
                params.renderScale = agx::RenderScale::ROI_TILE_1TO1;
            }
        } else if (arg == "--target") {
            std::string v;
            if (nextVal(v)) {
                if (v == "p010") params.outputTarget = agx::OutputTarget::EXPORT_P010_P3;
                else if (v == "srgb") params.outputTarget = agx::OutputTarget::EXPORT_SRGB_RGB8;
                else params.outputTarget = agx::OutputTarget::DISPLAY_RGBA8;
            }
        } else if (arg == "--ev") {
            std::string v;
            if (nextVal(v)) params.exposureEv = std::stof(v);
        } else if (arg == "--halation") {
            std::string v;
            if (nextVal(v)) params.halationStrength = std::stof(v);
        } else if (arg == "--grain") {
            std::string v;
            if (nextVal(v)) params.grainStrength = std::stof(v);
        } else if (arg == "--temp") {
            std::string v;
            if (nextVal(v)) params.tempShiftK = std::stof(v);
        } else if (arg == "--tint") {
            std::string v;
            if (nextVal(v)) params.tintShift = std::stof(v);
        } else if (arg == "--enlarger") {
            std::string v;
            if (nextVal(v)) parseVec3(v, params.enlargerC, params.enlargerM, params.enlargerY);
        } else if (arg == "--seed") {
            std::string v;
            if (nextVal(v)) params.mcSeed = static_cast<uint32_t>(std::stoul(v));
        } else if (arg == "--bake-lut") {
            nextVal(bakeLutPath);
        }
    }

    // 1. Calibration mode (16-stop exposure wedge MC -> Hybrid parity fitter)
    if (!calibrateStockArg.empty()) {
        if (calibrateStockArg == "all") {
            for (uint32_t s = 0; s < static_cast<uint32_t>(agx::StockId::COUNT); ++s) {
                auto rep = agx::cli::calibrateStockHybridToMc(static_cast<agx::StockId>(s));
                agx::cli::printCalibrationReport(rep);
            }
        } else {
            agx::StockId sid = agx::StockId::PORTRA_400;
            if (!agx::stockIdFromString(calibrateStockArg.c_str(), sid)) {
                std::cerr << "Unknown calibration stock: " << calibrateStockArg << "\n";
                return 1;
            }
            auto rep = agx::cli::calibrateStockHybridToMc(sid);
            agx::cli::printCalibrationReport(rep);
        }
        return 0;
    }

    // 2. Initialize Vulkan 1.3 Compute Pipeline
    agx::FilmPipeline pipeline;
    std::string err;
    if (!pipeline.initialize(&err)) {
        std::cerr << "[ERROR] FilmPipeline::initialize failed: " << err << "\n";
        return 1;
    }
    std::cout << "[AgX CLI] Vulkan Compute GPU: " << pipeline.deviceName() << "\n";

    // Optional 33x33x33 3D LUT bake
    if (!bakeLutPath.empty()) {
        agx::Lut3DData lut = pipeline.bakeViewfinderLut3D(params.stock, params.exposureEv);
        if (lut.rgba8.empty()) {
            std::cerr << "[ERROR] bakeViewfinderLut3D failed\n";
            return 1;
        }
        std::ofstream f(bakeLutPath, std::ios::binary);
        f.write(reinterpret_cast<const char*>(lut.rgba8.data()),
                static_cast<std::streamsize>(lut.rgba8.size()));
        std::cout << "[AgX CLI] Baked " << lut.size << "^3 LUT (" << lut.rgba8.size()
                  << " bytes) in " << std::fixed << std::setprecision(2)
                  << lut.gpuDurationMs << " ms -> " << bakeLutPath << "\n";
        if (inputPath.empty() && !useSynthetic) {
            return 0;
        }
    }

    // 3. Load DNG or Synthetic Bayer+GainMap Negative
    agx::RawImage raw;
    if (useSynthetic) {
        std::cout << "[AgX CLI] Generating synthetic Bayer CFA + GainMap test image ("
                  << synthW << "x" << synthH << ")...\n";
        raw = agx::makeSyntheticBayerTestImage(synthW, synthH);
    } else if (!inputPath.empty()) {
        std::cout << "[AgX CLI] Loading DNG: " << inputPath << "\n";
        agx::DngLoadResult dng = agx::loadDngFromFile(inputPath);
        if (!dng.ok) {
            std::cerr << "[ERROR] loadDngFromFile failed: " << dng.error << "\n";
            return 1;
        }
        raw = std::move(dng.image);
        std::cout << "[AgX CLI] Loaded " << raw.meta.width << "x" << raw.meta.height
                  << " format=" << (raw.meta.format == agx::RawPixelFormat::LINEAR_RAW_RGB16 ? "LinearRaw-RGB16" : "Bayer-CFA-U16")
                  << " compression=" << raw.meta.compression
                  << " gainMaps=" << raw.meta.opcodeList2GainMaps.size()
                  << " orient=" << raw.meta.orientation << "\n";
    } else {
        std::cerr << "[ERROR] Specify --input <file.dng>, --synthetic, --bake-lut, or --calibrate-stock\n";
        return 1;
    }

    if (!pipeline.loadNegative(raw, &err)) {
        std::cerr << "[ERROR] loadNegative failed: " << err << "\n";
        return 1;
    }

    // 4. Optional X-Ray 4-stage dump
    if (!dumpXrayPrefix.empty()) {
        const std::pair<agx::XRayStage, const char*> stages[] = {
            {agx::XRayStage::PASS1_LINEAR_RAW, "raw"},
            {agx::XRayStage::PASS2_HALATION_MAP, "halation"},
            {agx::XRayStage::PASS3_EMULSION_DENSITY, "density"},
            {agx::XRayStage::FINAL, "final"},
        };
        for (const auto& [stage, suffix] : stages) {
            agx::DarkroomParams xp = params;
            xp.xrayStage = stage;
            xp.outputTarget = agx::OutputTarget::DISPLAY_RGBA8;
            auto res = pipeline.render(xp, agx::GpuPriority::FOREGROUND_DARKROOM);
            if (!res.ok) {
                std::cerr << "[ERROR] X-Ray stage " << suffix << " failed: " << res.error << "\n";
                return 1;
            }
            const std::string p = dumpXrayPrefix + "_" + suffix + ".png";
            if (!saveFrameOutput(p, res)) {
                std::cerr << "[ERROR] Failed writing " << p << "\n";
                return 1;
            }
            std::cout << "[AgX CLI] Wrote X-Ray " << suffix << " -> " << p
                      << " (total=" << std::fixed << std::setprecision(2) << res.telemetry.totalMs << " ms)\n";
        }
        return 0;
    }

    // 5. Render Single Frame with optional MC Tile Telemetry
    std::function<void(const agx::TileProgressEvent&, const uint8_t*)> tileCb;
    if (params.emulsionMode == agx::EmulsionMode::MONTE_CARLO) {
        tileCb = [&](const agx::TileProgressEvent& ev, const uint8_t*) {
            if (ev.completedTiles == 1u || ev.completedTiles == ev.totalTiles || (ev.completedTiles % 16u) == 0u) {
                std::cout << "  [MC Tile " << ev.completedTiles << "/" << ev.totalTiles << "] rect=("
                          << ev.tileX << "," << ev.tileY << "," << ev.tileW << "x" << ev.tileH
                          << ") gpu=" << std::fixed << std::setprecision(2) << ev.gpuDurationMs << " ms\n";
            }
        };
    }

    agx::FrameOutput frame = pipeline.render(
        params,
        agx::GpuPriority::FOREGROUND_DARKROOM,
        tileCb);

    if (!frame.ok) {
        std::cerr << "[ERROR] render failed: " << frame.error << "\n";
        return 1;
    }

    std::cout << std::fixed << std::setprecision(2)
              << "[AgX CLI] Render OK (" << frame.width << "x" << frame.height << ")\n"
              << "  Pass 1 (Demosaic/ACEScg): " << frame.telemetry.pass1Ms << " ms\n"
              << "  Pass 2 (Halation):        " << frame.telemetry.pass2Ms << " ms\n"
              << "  Pass 3 (Emulsion):        " << frame.telemetry.pass3Ms << " ms"
              << " (" << frame.telemetry.tilesCompleted << " tile(s))\n"
              << "  Pass 4 (Print/Output):    " << frame.telemetry.pass4Ms << " ms\n"
              << "  Total wall time:          " << frame.telemetry.totalMs << " ms\n";

    if (!saveFrameOutput(outPath, frame)) {
        std::cerr << "[ERROR] Failed to write output: " << outPath << "\n";
        return 1;
    }
    std::cout << "[AgX CLI] Saved -> " << outPath << "\n";
    return 0;
}

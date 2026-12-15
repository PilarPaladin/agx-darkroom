#pragma once

#include "agx/dng_types.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace agx {

DngLoadResult loadDngFromFile(const std::string& path);
DngLoadResult loadDngFromMemory(const uint8_t* data, size_t size);

bool parseOpcodeList2GainMaps(const uint8_t* data,
                              size_t size,
                              std::vector<GainMap>& outMaps,
                              std::string* err = nullptr);

float evaluateGainMap(const GainMap& gm,
                      uint32_t row,
                      uint32_t col,
                      uint32_t planeIdx = 0);

ColorTransformResult computeCameraToAcescg(const DngMetadata& meta,
                                           bool assistedMode,
                                           float stockNativeKelvin,
                                           float tempShiftKelvin = 0.f,
                                           float tintShift = 0.f);

RawImage makeSyntheticBayerTestImage(uint32_t width, uint32_t height);

} // namespace agx

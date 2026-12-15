#pragma once

#include <cstdint>
#include <vector>

namespace agx::android_export {

// Builds a standards-compliant ICC v2.1 RGB profile for Display P3
// (D65 white point Bradford-adapted to D50 PCS, sRGB transfer curve).
std::vector<uint8_t> buildDisplayP3IccProfile();

// Builds a standards-compliant ICC v2.1 RGB profile for sRGB IEC61966-2.1
// (D65 white point Bradford-adapted to D50 PCS, sRGB transfer curve).
std::vector<uint8_t> buildSrgbIccProfile();

} // namespace agx::android_export

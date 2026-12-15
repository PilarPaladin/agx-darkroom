# Converts a compiled SPIR-V binary (.spv) into a C++20 header defining a constexpr uint32_t array.
# Usage: cmake -DIN_SPV=... -DOUT_HEADER=... -DVAR_NAME=... -P embed_spv.cmake

if(NOT DEFINED IN_SPV OR NOT DEFINED OUT_HEADER OR NOT DEFINED VAR_NAME)
    message(FATAL_ERROR "embed_spv.cmake requires IN_SPV, OUT_HEADER, and VAR_NAME")
endif()

file(READ "${IN_SPV}" HEX_CONTENT HEX)
string(LENGTH "${HEX_CONTENT}" HEX_LEN)

math(EXPR BYTE_LEN "${HEX_LEN} / 2")
math(EXPR REM "${BYTE_LEN} % 4")
if(NOT REM EQUAL 0)
    message(FATAL_ERROR "SPIR-V file ${IN_SPV} byte size (${BYTE_LEN}) is not a multiple of 4")
endif()
math(EXPR WORD_COUNT "${BYTE_LEN} / 4")

# Convert little-endian hex byte stream into 0x????????u uint32_t words
string(REGEX REPLACE "([0-9a-f][0-9a-f])([0-9a-f][0-9a-f])([0-9a-f][0-9a-f])([0-9a-f][0-9a-f])"
       "0x\\4\\3\\2\\1u, " WORDS_STR "${HEX_CONTENT}")

# Wrap lines nicely every 8 words
string(REGEX REPLACE "((0x[0-9a-f]+u, ){8})" "    \\1\n" WORDS_WRAPPED "${WORDS_STR}")

file(WRITE "${OUT_HEADER}"
"// Auto-generated from ${IN_SPV} -- do not edit manually.
#pragma once
#include <cstddef>
#include <cstdint>

namespace agx::spv {

inline constexpr uint32_t ${VAR_NAME}[${WORD_COUNT}] = {
${WORDS_WRAPPED}
};

inline constexpr size_t ${VAR_NAME}_size = sizeof(${VAR_NAME});

} // namespace agx::spv
")

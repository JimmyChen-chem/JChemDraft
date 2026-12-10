# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later

# CMake script: converts SDF and Image SPIR-V binaries into a C++ uint32_t array header
file(READ "${VERT_SPV}" VERT_HEX HEX)
file(READ "${FRAG_SPV}" FRAG_HEX HEX)
file(READ "${IMG_VERT_SPV}" IMG_VERT_HEX HEX)
file(READ "${IMG_FRAG_SPV}" IMG_FRAG_HEX HEX)

function(hex_to_u32_list HEX_STR OUT_VAR)
    string(LENGTH "${HEX_STR}" LEN)
    set(ITEMS "")
    math(EXPR WORDS "${LEN} / 8")
    set(IDX 0)
    while(IDX LESS WORDS)
        math(EXPR POS "${IDX} * 8")
        string(SUBSTRING "${HEX_STR}" ${POS} 2 B0)
        math(EXPR POS1 "${POS} + 2")
        string(SUBSTRING "${HEX_STR}" ${POS1} 2 B1)
        math(EXPR POS2 "${POS} + 4")
        string(SUBSTRING "${HEX_STR}" ${POS2} 2 B2)
        math(EXPR POS3 "${POS} + 6")
        string(SUBSTRING "${HEX_STR}" ${POS3} 2 B3)
        # Little-endian 32-bit SPIR-V word
        list(APPEND ITEMS "0x${B3}${B2}${B1}${B0}u")
        math(EXPR IDX "${IDX} + 1")
    endwhile()
    string(JOIN ", " JOINED ${ITEMS})
    set(${OUT_VAR} "${JOINED}" PARENT_SCOPE)
endfunction()

hex_to_u32_list("${VERT_HEX}" VERT_WORDS)
hex_to_u32_list("${FRAG_HEX}" FRAG_WORDS)
hex_to_u32_list("${IMG_VERT_HEX}" IMG_VERT_WORDS)
hex_to_u32_list("${IMG_FRAG_HEX}" IMG_FRAG_WORDS)

file(WRITE "${OUT_HEADER}"
"#pragma once
#include <cstdint>

namespace xdc::shaders {

alignas(4) inline constexpr uint32_t kSdfVertSpv[] = {
    ${VERT_WORDS}
};

alignas(4) inline constexpr uint32_t kSdfFragSpv[] = {
    ${FRAG_WORDS}
};

alignas(4) inline constexpr uint32_t kImageVertSpv[] = {
    ${IMG_VERT_WORDS}
};

alignas(4) inline constexpr uint32_t kImageFragSpv[] = {
    ${IMG_FRAG_WORDS}
};

} // namespace xdc::shaders
")

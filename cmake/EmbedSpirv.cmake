# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later

# CMake script: validates and embeds 2D SDF, Image, 3D Impostor/Mesh, and 3D Orbital Compute SPIR-V binaries
# into a single aligned C++20 uint32_t array header (`generated_shaders.hpp`, schema v200).

function(load_and_validate_spirv PATH_VAR ARRAY_NAME OUT_VAR)
    if(NOT DEFINED ${PATH_VAR} OR NOT EXISTS "${${PATH_VAR}}")
        message(FATAL_ERROR "EmbedSpirv.cmake: missing SPIR-V binary for ${ARRAY_NAME}: '${${PATH_VAR}}'")
    endif()
    file(SIZE "${${PATH_VAR}}" BYTE_LEN)
    if(BYTE_LEN LESS 20)
        message(FATAL_ERROR "EmbedSpirv.cmake: SPIR-V binary '${${PATH_VAR}}' is empty or truncated (${BYTE_LEN} bytes)")
    endif()
    math(EXPR REM "${BYTE_LEN} % 4")
    if(NOT REM EQUAL 0)
        message(FATAL_ERROR "EmbedSpirv.cmake: SPIR-V binary '${${PATH_VAR}}' byte length (${BYTE_LEN}) is not a multiple of 4")
    endif()

    file(READ "${${PATH_VAR}}" HEX_STR HEX)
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
        set(WORD_LIT "0x${B3}${B2}${B1}${B0}u")
        if(IDX EQUAL 0)
            string(TOLOWER "${WORD_LIT}" MAGIC_LOWER)
            if(NOT MAGIC_LOWER STREQUAL "0x07230203u")
                message(FATAL_ERROR "EmbedSpirv.cmake: invalid SPIR-V magic word (${WORD_LIT}) in '${${PATH_VAR}}'")
            endif()
        endif()
        list(APPEND ITEMS "${WORD_LIT}")
        math(EXPR IDX "${IDX} + 1")
    endwhile()
    string(JOIN ", " JOINED ${ITEMS})
    set(${OUT_VAR} "alignas(4) inline constexpr uint32_t ${ARRAY_NAME}[] = {\n    ${JOINED}\n};\n" PARENT_SCOPE)
endfunction()

load_and_validate_spirv(VERT_SPV         "kSdfVertSpv"           BLK_SDF_VERT)
load_and_validate_spirv(FRAG_SPV         "kSdfFragSpv"           BLK_SDF_FRAG)
load_and_validate_spirv(IMG_VERT_SPV     "kImageVertSpv"         BLK_IMG_VERT)
load_and_validate_spirv(IMG_FRAG_SPV     "kImageFragSpv"         BLK_IMG_FRAG)
load_and_validate_spirv(SPH3D_VERT_SPV   "kMol3DSphereVertSpv"   BLK_SPH_VERT)
load_and_validate_spirv(SPH3D_FRAG_SPV   "kMol3DSphereFragSpv"   BLK_SPH_FRAG)
load_and_validate_spirv(CYL3D_VERT_SPV   "kMol3DCylinderVertSpv" BLK_CYL_VERT)
load_and_validate_spirv(CYL3D_FRAG_SPV   "kMol3DCylinderFragSpv" BLK_CYL_FRAG)
load_and_validate_spirv(MSH3D_VERT_SPV   "kMol3DMeshVertSpv"     BLK_MSH_VERT)
load_and_validate_spirv(MSH3D_FRAG_SPV   "kMol3DMeshFragSpv"     BLK_MSH_FRAG)
load_and_validate_spirv(ORB3D_COMP_SPV   "kOrbitalGridCompSpv"   BLK_ORB_COMP)

file(WRITE "${OUT_HEADER}"
"#pragma once
#include <cstdint>

#define JCHEMDRAFT_GENERATED_SHADERS_SCHEMA 210

namespace xdc::shaders {

${BLK_SDF_VERT}
${BLK_SDF_FRAG}
${BLK_IMG_VERT}
${BLK_IMG_FRAG}
${BLK_SPH_VERT}
${BLK_SPH_FRAG}
${BLK_CYL_VERT}
${BLK_CYL_FRAG}
${BLK_MSH_VERT}
${BLK_MSH_FRAG}
${BLK_ORB_COMP}

} // namespace xdc::shaders
")

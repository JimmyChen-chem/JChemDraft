# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.22)
project(jchemdraft VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

option(JCHEMDRAFT_BUILD_TESTS "Build JChemDraft CTest verification suite" ON)
set(JCHEMDRAFT_DEFAULT_UPDATE_API_URL
    "https://api.github.com/repos/JimmyChen-chem/JChemDraft/releases/latest"
    CACHE STRING "Default release API endpoint for update checks")

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

if(MSVC)
    add_compile_options(/W3 /utf-8 /permissive-)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

set(QT_COMPONENTS Core Gui Widgets Svg PrintSupport)
if(JCHEMDRAFT_BUILD_TESTS)
    list(APPEND QT_COMPONENTS Test)
endif()
find_package(Qt6 REQUIRED COMPONENTS ${QT_COMPONENTS})
find_package(Vulkan REQUIRED)
find_package(ZLIB REQUIRED)

set(SHADER_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated_shaders")
file(MAKE_DIRECTORY "${SHADER_GEN_DIR}")
set(GENERATED_SHADER_HDR "${SHADER_GEN_DIR}/generated_shaders.hpp")

if(PREBUILT_GENERATED_SHADER_HDR AND EXISTS "${PREBUILT_GENERATED_SHADER_HDR}")
    add_custom_command(
        OUTPUT "${GENERATED_SHADER_HDR}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${PREBUILT_GENERATED_SHADER_HDR}" "${GENERATED_SHADER_HDR}"
        DEPENDS "${PREBUILT_GENERATED_SHADER_HDR}"
        COMMENT "Copying pre-baked cross-platform SPIR-V shader header"
    )
else()
    # Locate Qt6 Shader Baker (qsb) from host Qt kit or system paths
    find_program(QT_QSB_EXECUTABLE
        NAMES qsb qsb-qt6
        HINTS
            "${QT_HOST_PATH}/bin"
            "${QT_HOST_PATH}/libexec"
            /usr/lib64/qt6/bin
            /usr/lib/qt6/bin
            /usr/libexec/qt6
        REQUIRED
    )

    set(VERT_SRC "${CMAKE_CURRENT_SOURCE_DIR}/shaders/sdf_primitive.vert")
    set(FRAG_SRC "${CMAKE_CURRENT_SOURCE_DIR}/shaders/sdf_primitive.frag")
    set(IMG_VERT_SRC "${CMAKE_CURRENT_SOURCE_DIR}/shaders/image_quad.vert")
    set(IMG_FRAG_SRC "${CMAKE_CURRENT_SOURCE_DIR}/shaders/image_quad.frag")
    set(VERT_QSB "${SHADER_GEN_DIR}/sdf_primitive.vert.qsb")
    set(FRAG_QSB "${SHADER_GEN_DIR}/sdf_primitive.frag.qsb")
    set(IMG_VERT_QSB "${SHADER_GEN_DIR}/image_quad.vert.qsb")
    set(IMG_FRAG_QSB "${SHADER_GEN_DIR}/image_quad.frag.qsb")
    set(VERT_SPV "${SHADER_GEN_DIR}/sdf_primitive.vert.spv")
    set(FRAG_SPV "${SHADER_GEN_DIR}/sdf_primitive.frag.spv")
    set(IMG_VERT_SPV "${SHADER_GEN_DIR}/image_quad.vert.spv")
    set(IMG_FRAG_SPV "${SHADER_GEN_DIR}/image_quad.frag.spv")

    add_custom_command(
        OUTPUT "${VERT_QSB}" "${VERT_SPV}"
        COMMAND "${QT_QSB_EXECUTABLE}" -s --glsl "330,300 es" --hlsl 50 --msl 12 -o "${VERT_QSB}" "${VERT_SRC}"
        COMMAND "${QT_QSB_EXECUTABLE}" -s -x spirv,100 -o "${VERT_SPV}" "${VERT_QSB}"
        DEPENDS "${VERT_SRC}"
        COMMENT "Compiling sdf_primitive.vert -> SPIR-V / Metal MSL / HLSL / GLSL"
    )

    add_custom_command(
        OUTPUT "${FRAG_QSB}" "${FRAG_SPV}"
        COMMAND "${QT_QSB_EXECUTABLE}" -s --glsl "330,300 es" --hlsl 50 --msl 12 -o "${FRAG_QSB}" "${FRAG_SRC}"
        COMMAND "${QT_QSB_EXECUTABLE}" -s -x spirv,100 -o "${FRAG_SPV}" "${FRAG_QSB}"
        DEPENDS "${FRAG_SRC}"
        COMMENT "Compiling sdf_primitive.frag -> SPIR-V / Metal MSL / HLSL / GLSL"
    )

    add_custom_command(
        OUTPUT "${IMG_VERT_QSB}" "${IMG_VERT_SPV}"
        COMMAND "${QT_QSB_EXECUTABLE}" -s --glsl "330,300 es" --hlsl 50 --msl 12 -o "${IMG_VERT_QSB}" "${IMG_VERT_SRC}"
        COMMAND "${QT_QSB_EXECUTABLE}" -s -x spirv,100 -o "${IMG_VERT_SPV}" "${IMG_VERT_QSB}"
        DEPENDS "${IMG_VERT_SRC}"
        COMMENT "Compiling image_quad.vert -> SPIR-V / Metal MSL / HLSL / GLSL"
    )

    add_custom_command(
        OUTPUT "${IMG_FRAG_QSB}" "${IMG_FRAG_SPV}"
        COMMAND "${QT_QSB_EXECUTABLE}" -s --glsl "330,300 es" --hlsl 50 --msl 12 -o "${IMG_FRAG_QSB}" "${IMG_FRAG_SRC}"
        COMMAND "${QT_QSB_EXECUTABLE}" -s -x spirv,100 -o "${IMG_FRAG_SPV}" "${IMG_FRAG_QSB}"
        DEPENDS "${IMG_FRAG_SRC}"
        COMMENT "Compiling image_quad.frag -> SPIR-V / Metal MSL / HLSL / GLSL"
    )

    add_custom_command(
        OUTPUT "${GENERATED_SHADER_HDR}"
        COMMAND "${CMAKE_COMMAND}"
                "-DVERT_SPV=${VERT_SPV}"
                "-DFRAG_SPV=${FRAG_SPV}"
                "-DIMG_VERT_SPV=${IMG_VERT_SPV}"
                "-DIMG_FRAG_SPV=${IMG_FRAG_SPV}"
                "-DOUT_HEADER=${GENERATED_SHADER_HDR}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedSpirv.cmake"
        DEPENDS "${VERT_SPV}" "${FRAG_SPV}" "${IMG_VERT_SPV}" "${IMG_FRAG_SPV}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedSpirv.cmake"
        COMMENT "Embedding SPIR-V shaders into generated_shaders.hpp"
    )
endif()

add_custom_target(xdc_shaders DEPENDS "${GENERATED_SHADER_HDR}")

add_library(xdc_engine STATIC
    resources/jchemdraft.qrc
    src/core/StyleSheet.cpp
    src/core/PageGrid.cpp
    src/core/ChemGraph.cpp
    src/core/Stoichiometry.cpp
    src/core/CdxmlCompat.cpp
    src/core/SpatialIndex.cpp
    src/core/IupacNomenclature.cpp
    src/core/IoOpenBabel.cpp
    src/core/ClipboardCodec.cpp
    src/core/UpdateChecker.cpp
    src/gpu/SdfGlyphAtlas.cpp
    src/gpu/SceneBatchBuilder.cpp
    src/gpu/VulkanDeviceSelector.cpp
    src/gpu/VulkanChemWindow.cpp
    src/ui/ChemCanvasController.cpp
    src/ui/I18n.cpp
    src/ui/MainWindow.cpp
)
add_dependencies(xdc_engine xdc_shaders)
target_compile_definitions(xdc_engine PUBLIC
    JCHEMDRAFT_VERSION_STRING="${PROJECT_VERSION}"
    JCHEMDRAFT_DEFAULT_UPDATE_API_URL="${JCHEMDRAFT_DEFAULT_UPDATE_API_URL}"
)

if(APPLE)
    enable_language(OBJC)
    target_sources(xdc_engine PRIVATE src/core/UpdateTransportMac.m)
    set_source_files_properties(src/core/UpdateTransportMac.m PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(xdc_engine PUBLIC "-framework Foundation" "-framework AppKit")
elseif(WIN32)
    target_link_libraries(xdc_engine PRIVATE winhttp)
endif()

target_include_directories(xdc_engine PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${SHADER_GEN_DIR}"
)

target_link_libraries(xdc_engine PUBLIC
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Svg
    Qt6::PrintSupport
    Vulkan::Vulkan
    ZLIB::ZLIB
)

if(WIN32)
    enable_language(RC)
    set(JCHEMDRAFT_WIN_RC "${CMAKE_CURRENT_BINARY_DIR}/jchemdraft_win.rc")
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/jchemdraft_win.rc.in"
        "${JCHEMDRAFT_WIN_RC}"
        @ONLY
    )
    add_executable(jchemdraft WIN32
        src/ui/main.cpp
        "${JCHEMDRAFT_WIN_RC}"
    )
elseif(APPLE)
    set(MACOSX_ICON_FILE "${CMAKE_CURRENT_SOURCE_DIR}/resources/icons/JChemDraft.icns")
    set_source_files_properties("${MACOSX_ICON_FILE}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    add_executable(jchemdraft MACOSX_BUNDLE
        src/ui/main.cpp
        "${MACOSX_ICON_FILE}"
    )
    set_target_properties(jchemdraft PROPERTIES
        OUTPUT_NAME "JChemDraft"
        MACOSX_BUNDLE_GUI_IDENTIFIER "com.jimmy.jchemdraft"
        MACOSX_BUNDLE_BUNDLE_NAME "JChemDraft"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_BUNDLE_COPYRIGHT "Copyright © 2026 Jimmy Chen (GPL-3.0-or-later)"
        MACOSX_BUNDLE_ICON_FILE "JChemDraft.icns"
    )
else()
    add_executable(jchemdraft src/ui/main.cpp)
endif()

target_link_libraries(jchemdraft PRIVATE xdc_engine)

if(JCHEMDRAFT_BUILD_TESTS)
    enable_testing()
    add_executable(test_core_and_gpu tests/test_core_and_gpu.cpp)
    target_link_libraries(test_core_and_gpu PRIVATE xdc_engine Qt6::Test)
    add_test(NAME CoreAndGpuVerification COMMAND test_core_and_gpu)
    if(WIN32)
        set(_OPSIN_HELPER_REL "${CMAKE_CURRENT_SOURCE_DIR}/build-opsin-cache/windows-x86_64/jchemdraft-opsin.exe")
    elseif(APPLE)
        set(_OPSIN_HELPER_REL "${CMAKE_CURRENT_SOURCE_DIR}/build-opsin-cache/macos-arm64/jchemdraft-opsin")
    else()
        set(_OPSIN_HELPER_REL "${CMAKE_CURRENT_SOURCE_DIR}/build-opsin-cache/linux-x86_64/jchemdraft-opsin")
    endif()
    set_tests_properties(CoreAndGpuVerification PROPERTIES
        ENVIRONMENT "JCHEMDRAFT_OPSIN_BIN=${_OPSIN_HELPER_REL};JCHEMDRAFT_OPSIN_JAR=${CMAKE_CURRENT_SOURCE_DIR}/build-opsin-cache/jchemdraft-opsin-2.9.0.jar"
    )
endif()

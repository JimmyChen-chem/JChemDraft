# SPDX-FileCopyrightText: 2026 Jimmy Chen
# SPDX-License-Identifier: GPL-3.0-or-later

cmake_minimum_required(VERSION 3.22)
project(jchemdraft VERSION 2.0.0 LANGUAGES CXX)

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
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PREBUILT_GENERATED_SHADER_HDR}")
    file(READ "${PREBUILT_GENERATED_SHADER_HDR}" _PREBUILT_HDR_TEXT LIMIT 512)
    if(NOT _PREBUILT_HDR_TEXT MATCHES "JCHEMDRAFT_GENERATED_SHADERS_SCHEMA 210")
        message(FATAL_ERROR "PREBUILT_GENERATED_SHADER_HDR is stale (missing JCHEMDRAFT_GENERATED_SHADERS_SCHEMA 210): ${PREBUILT_GENERATED_SHADER_HDR}")
    endif()
    add_custom_command(
        OUTPUT "${GENERATED_SHADER_HDR}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${PREBUILT_GENERATED_SHADER_HDR}" "${GENERATED_SHADER_HDR}"
        DEPENDS "${PREBUILT_GENERATED_SHADER_HDR}"
        COMMENT "Copying pre-baked cross-platform SPIR-V shader header (schema v210)"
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

    function(bake_graphics_shader SHADER_REL OUT_SPV_VAR)
        get_filename_component(_NAME "${SHADER_REL}" NAME)
        set(_SRC "${CMAKE_CURRENT_SOURCE_DIR}/${SHADER_REL}")
        set(_QSB "${SHADER_GEN_DIR}/${_NAME}.qsb")
        set(_SPV "${SHADER_GEN_DIR}/${_NAME}.spv")
        add_custom_command(
            OUTPUT "${_QSB}" "${_SPV}"
            COMMAND "${QT_QSB_EXECUTABLE}" -s --glsl "330,300 es" --hlsl 50 --msl 12 -o "${_QSB}" "${_SRC}"
            COMMAND "${QT_QSB_EXECUTABLE}" -s -x spirv,100 -o "${_SPV}" "${_QSB}"
            DEPENDS "${_SRC}"
            COMMENT "Compiling ${_NAME} -> SPIR-V / Metal MSL / HLSL / GLSL"
        )
        set(${OUT_SPV_VAR} "${_SPV}" PARENT_SCOPE)
    endfunction()

    bake_graphics_shader("shaders/sdf_primitive.vert"   VERT_SPV)
    bake_graphics_shader("shaders/sdf_primitive.frag"   FRAG_SPV)
    bake_graphics_shader("shaders/image_quad.vert"      IMG_VERT_SPV)
    bake_graphics_shader("shaders/image_quad.frag"      IMG_FRAG_SPV)
    bake_graphics_shader("shaders/mol3d_sphere.vert"    SPH3D_VERT_SPV)
    bake_graphics_shader("shaders/mol3d_sphere.frag"    SPH3D_FRAG_SPV)
    bake_graphics_shader("shaders/mol3d_cylinder.vert"  CYL3D_VERT_SPV)
    bake_graphics_shader("shaders/mol3d_cylinder.frag"  CYL3D_FRAG_SPV)
    bake_graphics_shader("shaders/mol3d_mesh.vert"      MSH3D_VERT_SPV)
    bake_graphics_shader("shaders/mol3d_mesh.frag"      MSH3D_FRAG_SPV)

    # Vulkan 1.2 GTO Molecular Orbital / Electron Density / Coulomb ESP Compute Shader (SPIR-V target)
    set(ORB3D_COMP_SRC "${CMAKE_CURRENT_SOURCE_DIR}/shaders/orbital_grid.comp")
    set(ORB3D_COMP_QSB "${SHADER_GEN_DIR}/orbital_grid.comp.qsb")
    set(ORB3D_COMP_SPV "${SHADER_GEN_DIR}/orbital_grid.comp.spv")
    add_custom_command(
        OUTPUT "${ORB3D_COMP_QSB}" "${ORB3D_COMP_SPV}"
        COMMAND "${QT_QSB_EXECUTABLE}" -s -o "${ORB3D_COMP_QSB}" "${ORB3D_COMP_SRC}"
        COMMAND "${QT_QSB_EXECUTABLE}" -s -x spirv,100 -o "${ORB3D_COMP_SPV}" "${ORB3D_COMP_QSB}"
        DEPENDS "${ORB3D_COMP_SRC}"
        COMMENT "Compiling orbital_grid.comp -> Vulkan 1.2 Compute SPIR-V"
    )

    add_custom_command(
        OUTPUT "${GENERATED_SHADER_HDR}"
        COMMAND "${CMAKE_COMMAND}"
                "-DVERT_SPV=${VERT_SPV}"
                "-DFRAG_SPV=${FRAG_SPV}"
                "-DIMG_VERT_SPV=${IMG_VERT_SPV}"
                "-DIMG_FRAG_SPV=${IMG_FRAG_SPV}"
                "-DSPH3D_VERT_SPV=${SPH3D_VERT_SPV}"
                "-DSPH3D_FRAG_SPV=${SPH3D_FRAG_SPV}"
                "-DCYL3D_VERT_SPV=${CYL3D_VERT_SPV}"
                "-DCYL3D_FRAG_SPV=${CYL3D_FRAG_SPV}"
                "-DMSH3D_VERT_SPV=${MSH3D_VERT_SPV}"
                "-DMSH3D_FRAG_SPV=${MSH3D_FRAG_SPV}"
                "-DORB3D_COMP_SPV=${ORB3D_COMP_SPV}"
                "-DOUT_HEADER=${GENERATED_SHADER_HDR}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedSpirv.cmake"
        DEPENDS
            "${VERT_SPV}" "${FRAG_SPV}" "${IMG_VERT_SPV}" "${IMG_FRAG_SPV}"
            "${SPH3D_VERT_SPV}" "${SPH3D_FRAG_SPV}"
            "${CYL3D_VERT_SPV}" "${CYL3D_FRAG_SPV}"
            "${MSH3D_VERT_SPV}" "${MSH3D_FRAG_SPV}"
            "${ORB3D_COMP_SPV}"
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedSpirv.cmake"
        COMMENT "Embedding 11 2D/3D/Compute SPIR-V shaders into generated_shaders.hpp"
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
    src/mol3d/Mol3DTypes.cpp
    src/mol3d/ForceFieldUFF.cpp
    src/mol3d/Builder2DTo3D.cpp
    src/mol3d/Builder3DOps.cpp
    src/mol3d/WavefunctionCore.cpp
    src/mol3d/WavefunctionPlugins.cpp
    src/mol3d/ExtendedHuckel.cpp
    src/mol3d/SpectroscopyAndHessian.cpp
    src/mol3d/QmIo.cpp
    src/gpu3d/VulkanMol3DTypes.cpp
    src/gpu3d/VulkanOrbitalCompute.cpp
    src/gpu3d/VulkanOffscreen3D.cpp
    src/gpu3d/VulkanMol3DWindow.cpp
    src/ui3d/QmInputDialog.cpp
    src/ui3d/AnalysisPlotsDialog.cpp
    src/ui3d/Mol3DColorPrefsWidget.cpp
    src/ui3d/Mol3DWorkbenchWindow.cpp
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
    if(WIN32)
        set(_OPSIN_HELPER_REL "${CMAKE_CURRENT_SOURCE_DIR}/build-opsin-cache/windows-x86_64/jchemdraft-opsin.exe")
    elseif(APPLE)
        set(_OPSIN_HELPER_REL "${CMAKE_CURRENT_SOURCE_DIR}/build-opsin-cache/macos-arm64/jchemdraft-opsin")
    else()
        set(_OPSIN_HELPER_REL "${CMAKE_CURRENT_SOURCE_DIR}/build-opsin-cache/linux-x86_64/jchemdraft-opsin")
    endif()

    add_executable(test_core_and_gpu tests/test_core_and_gpu.cpp)
    target_link_libraries(test_core_and_gpu PRIVATE xdc_engine Qt6::Test)
    add_test(NAME CoreAndGpuVerification COMMAND test_core_and_gpu)
    set_tests_properties(CoreAndGpuVerification PROPERTIES
        ENVIRONMENT "JCHEMDRAFT_OPSIN_BIN=${_OPSIN_HELPER_REL};JCHEMDRAFT_OPSIN_JAR=${CMAKE_CURRENT_SOURCE_DIR}/build-opsin-cache/jchemdraft-opsin-2.9.0.jar"
    )

    add_executable(test_mol3d_and_qm tests/test_mol3d_and_qm.cpp)
    target_link_libraries(test_mol3d_and_qm PRIVATE xdc_engine Qt6::Test)
    add_test(NAME Mol3DAndQmVerification COMMAND test_mol3d_and_qm)
    set_tests_properties(Mol3DAndQmVerification PROPERTIES
        ENVIRONMENT "JCHEMDRAFT_OPSIN_BIN=${_OPSIN_HELPER_REL};JCHEMDRAFT_OPSIN_JAR=${CMAKE_CURRENT_SOURCE_DIR}/build-opsin-cache/jchemdraft-opsin-2.9.0.jar"
    )
endif()

cmake_minimum_required(VERSION 3.28)

project(harmonia VERSION 1.3.0 LANGUAGES C CXX)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

include(CTest)
include(FetchContent)
# Include the shared CMake modules by absolute path so that, when Harmonia is
# pulled in via FetchContent by a consumer (Hyperion/Theia) that has its own
# identically-named modules earlier on CMAKE_MODULE_PATH, we still load ours
# (harmonia_configure_target lives only in Harmonia's Platform.cmake).
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/Platform.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/VulkanSDK.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/CompileShaders.cmake")

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_definitions(VK_NO_PROTOTYPES)
# VK_EXT_opacity_micromap types/functions are still behind VK_ENABLE_BETA_EXTENSIONS
# in the SDK 1.4 headers (the extension ships widely but is not yet "stable" in the
# header sense). Define it project-wide so the OMM structs (VkMicromapEXT,
# VkMicromapBuildInfoEXT, VkAccelerationStructureTrianglesOpacityMicromapEXT, …)
# and the volk function pointers (vkCreateMicromapEXT, vkCmdBuildMicromapsEXT, …)
# are visible.
add_compile_definitions(VK_ENABLE_BETA_EXTENSIONS)

# ============================================================
# AI-first static analysis (clang-tidy / cppcheck / clang-format)
#
# Canonical setup shared by every repo in the pipeline, ported from the
# Hephaestus cpp/ template. Analysis runs only when the generator emits a
# compile database (Ninja/Makefiles) and the compiler is Clang/GNU-
# compatible; otherwise it is skipped and the project configures/builds
# normally. The analysis *targets* are opt-in; in-build analysis is OFF by
# default so the build is never blocked by findings.
#
# Guarded on PROJECT_IS_TOP_LEVEL so the targets are only defined when this
# project is built standalone: several of these repos are consumed via
# FetchContent by downstream pipeline repos, where redefining the targets
# would clash with the consumer's own.
# ============================================================
if(PROJECT_IS_TOP_LEVEL)
    set(PROJECT_REPORTS_DIR ${CMAKE_BINARY_DIR}/reports)
    file(MAKE_DIRECTORY ${PROJECT_REPORTS_DIR})

    set(PROJECT_ANALYSIS_AVAILABLE FALSE)
    if(CMAKE_EXPORT_COMPILE_COMMANDS
       AND (CMAKE_GENERATOR MATCHES "Ninja" OR CMAKE_GENERATOR MATCHES "Makefiles")
       AND (CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR CMAKE_CXX_COMPILER_ID MATCHES "GNU"))
        set(PROJECT_ANALYSIS_AVAILABLE TRUE)
        message(STATUS "AI-first static analysis enabled (${CMAKE_GENERATOR}, ${CMAKE_CXX_COMPILER_ID})")
    else()
        message(STATUS "AI-first static analysis skipped for this toolchain "
            "(${CMAKE_GENERATOR}, ${CMAKE_CXX_COMPILER_ID}); "
            "use Ninja/Makefiles with a Clang- or GNU-compatible compiler to enable it")
    endif()

    file(GENERATE
        OUTPUT ${PROJECT_REPORTS_DIR}/analysis-status.txt
        CONTENT "analysis=$<BOOL:${PROJECT_ANALYSIS_AVAILABLE}>\ngenerator=${CMAKE_GENERATOR}\ncompiler=${CMAKE_CXX_COMPILER_ID}\n"
    )

    option(ENABLE_CLANG_TIDY "Enable clang-tidy static analysis" ON)
    option(ENABLE_CLANG_TIDY_IN_BUILD "Run clang-tidy during compilation" OFF)
    option(ENABLE_CLANG_FORMAT "Enable clang-format targets" ON)
    option(ENABLE_CPPCHECK "Enable cppcheck static analysis target" ON)
    option(ENABLE_CPPCHECK_IN_BUILD "Run cppcheck alongside the compiler" OFF)

    # Sanitizer lane (Clang/GCC only):
    #   cmake -DHARMONIA_SANITIZER=address|undefined|thread ...
    set(HARMONIA_SANITIZER "" CACHE STRING "Sanitizer: address, undefined, or thread (Clang/GCC only)")
    if(HARMONIA_SANITIZER)
        if(MSVC)
            message(FATAL_ERROR "HARMONIA_SANITIZER requires Clang/GCC (use a Ninja+clang or WSL configure)")
        endif()
        add_compile_options("-fsanitize=${HARMONIA_SANITIZER}" -fno-omit-frame-pointer)
        add_link_options("-fsanitize=${HARMONIA_SANITIZER}")
    endif()
    # Coverage lane (Clang/GCC only):
    #   cmake -DHARMONIA_COVERAGE=ON -B build/coverage ...   then: python tools/coverage.py
    set(HARMONIA_COVERAGE OFF CACHE BOOL "Instrument for source coverage (Clang/GCC only)")
    if(HARMONIA_COVERAGE)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
            message(FATAL_ERROR "HARMONIA_COVERAGE requires Clang/GCC (use a Ninja+clang or WSL configure)")
        endif()
        if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
            add_compile_options(-fprofile-instr-generate -fcoverage-mapping)
            if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
                # clang-cl + MSVC linker: the profile runtime only links when
                # lld-link drives the link step
                add_link_options(-fprofile-instr-generate -fuse-ld=lld)
            else()
                add_link_options(-fprofile-instr-generate)
            endif()
        else()
            add_compile_options(--coverage)
            add_link_options(--coverage)
        endif()
    endif()


    # All first-party C/C++ sources (clang-format); compiled translation units
    # only (clang-tidy) — headers are analysed transitively via HeaderFilterRegex.
    file(GLOB_RECURSE PROJECT_CXX_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/include/*.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/*.hh"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/*.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/include/*.hxx"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cc"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cxx"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hh"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hxx"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cc"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cxx"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.hh"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.hxx"
    )
    file(GLOB_RECURSE PROJECT_CXX_TUS CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cc"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cxx"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cc"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cxx"
    )

    # Drop single-TU third-party implementation wrappers (stb, VMA) from the
    # clang-tidy set: they hold no first-party logic (just a #define + the
    # vendor include) and clang-tidy cannot always resolve the vendored path.
    list(REMOVE_ITEM PROJECT_CXX_TUS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/harmonia/stb_image_impl.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/harmonia/vma_impl.cpp"
    )

    # ----- clang-tidy -----
    if(ENABLE_CLANG_TIDY AND PROJECT_ANALYSIS_AVAILABLE)
        find_program(CLANG_TIDY_EXE NAMES clang-tidy)
        if(CLANG_TIDY_EXE)
            if(ENABLE_CLANG_TIDY_IN_BUILD)
                set(CMAKE_CXX_CLANG_TIDY "${CLANG_TIDY_EXE}")
                message(STATUS "clang-tidy enabled during build: ${CLANG_TIDY_EXE}")
            else()
                message(STATUS "clang-tidy target enabled: ${CLANG_TIDY_EXE}")
            endif()

            set(CLANG_TIDY_REPORT_DIR ${PROJECT_REPORTS_DIR}/clang-tidy)
            file(MAKE_DIRECTORY ${CLANG_TIDY_REPORT_DIR})

            add_custom_target(tidy
                COMMAND ${CLANG_TIDY_EXE}
                    -p ${CMAKE_BINARY_DIR}
                    --export-fixes=${CLANG_TIDY_REPORT_DIR}/fixes.yaml
                    ${PROJECT_CXX_TUS}
                WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                COMMENT "Running clang-tidy; fixes -> ${CLANG_TIDY_REPORT_DIR}/fixes.yaml"
                VERBATIM
            )
        else()
            message(STATUS "clang-tidy not found")
        endif()
    endif()

    # ----- cppcheck -----
    if(ENABLE_CPPCHECK AND PROJECT_ANALYSIS_AVAILABLE)
        list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
        include(cppcheck)
    endif()

    # ----- clang-format -----
    if(ENABLE_CLANG_FORMAT)
        find_program(CLANG_FORMAT_EXE NAMES clang-format)
        if(CLANG_FORMAT_EXE)
            add_custom_target(format
                COMMAND ${CLANG_FORMAT_EXE}
                    -i
                    --style=file
                    ${PROJECT_CXX_SOURCES}
                WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                COMMENT "Formatting source files with clang-format"
                VERBATIM
            )

            add_custom_target(format-check
                COMMAND ${CLANG_FORMAT_EXE}
                    --dry-run
                    --Werror
                    --style=file
                    ${PROJECT_CXX_SOURCES}
                WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
                COMMENT "Checking source formatting with clang-format"
                VERBATIM
            )

            message(STATUS "clang-format enabled: ${CLANG_FORMAT_EXE}")
        else()
            message(STATUS "clang-format not found")
        endif()
    endif()

    # ----- Aggregate verification targets -----
    # verify:      build + test (fast default).
    # verify-full: verify + format-check + tidy + cppcheck (opt-in strict).
    add_custom_target(verify
        COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --config $<CONFIG>
        COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure --build-config $<CONFIG>
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        COMMENT "Fast verification: build + test"
        VERBATIM
    )

    add_custom_target(verify-full
        COMMENT "Full verification: verify + format-check + tidy + cppcheck"
    )
    add_dependencies(verify-full verify)
    if(TARGET format-check)
        add_dependencies(verify-full format-check)
    endif()
    if(TARGET cppcheck)
        add_dependencies(verify-full cppcheck)
    endif()
    if(TARGET tidy)
        add_dependencies(verify-full tidy)
    endif()
endif()

# ── Aether (file-format library) ─────────────────────────────────────────────
# Consumed via FetchContent, pinned to a published release tag.  For local
# development against a working copy, override FETCHCONTENT_SOURCE_DIR_AETHER
# (e.g. -DFETCHCONTENT_SOURCE_DIR_AETHER=../Aether).
FetchContent_Declare(
    aether
    GIT_REPOSITORY https://github.com/McNopper/Aether.git
    GIT_TAG v1.3.0-pre-alpha
)
FetchContent_MakeAvailable(aether)

FetchContent_Declare(
    slang_math
    GIT_REPOSITORY https://github.com/McNopper/slang-math.git
    GIT_TAG v1.0.0-pre-alpha
)
FetchContent_MakeAvailable(slang_math)

# ── NVIDIA Real-Time Denoisers (native host API, no NRI) ─────────────────────
# Pin immutable archives, not a moving branch/tag. NRD's own declaration of
# MathLib uses the v11 tag; declaring the dependency here first replaces that
# declaration with the reviewed commit resolved by the external NRD proof.
FetchContent_Declare(
    mathlib
    DOWNLOAD_EXTRACT_TIMESTAMP 1
    DOWNLOAD_NO_PROGRESS 1
    URL "https://github.com/NVIDIA-RTX/MathLib/archive/f8a21ea27028f34864f725f65b260a9384d75acb.zip"
)
FetchContent_Declare(
    nrd
    DOWNLOAD_EXTRACT_TIMESTAMP 1
    DOWNLOAD_NO_PROGRESS 1
    URL "https://github.com/NVIDIA-RTX/NRD/archive/8f12a22fc90e6a3c7f5da4c9c3103633c842963a.zip"
)

# Match the externally validated ReLAX host/SPIR-V proof. NRD's custom NVIDIA
# RTX SDK license and third-party notices remain separate from Harmonia's MIT
# license; see THIRD-PARTY-NOTICES.md and licenses/NVIDIA-RTX-SDK.txt.
set(NRD_STATIC_LIBRARY ON CACHE BOOL "Build NRD as a static library" FORCE)
set(NRD_NRI OFF CACHE BOOL "NRD native API without NRI" FORCE)
set(NRD_EMBEDS_DXBC_SHADERS OFF CACHE BOOL "NRD does not embed DXBC" FORCE)
set(NRD_EMBEDS_DXIL_SHADERS OFF CACHE BOOL "NRD does not embed DXIL" FORCE)
set(NRD_EMBEDS_SPIRV_SHADERS ON CACHE BOOL "NRD embeds SPIR-V" FORCE)
set(NRD_SUPPORTS_VIEWPORT_OFFSET OFF CACHE BOOL "NRD viewport offsets disabled" FORCE)
set(NRD_SUPPORTS_CHECKERBOARD OFF CACHE BOOL "NRD checkerboard disabled" FORCE)
set(NRD_SUPPORTS_HISTORY_CONFIDENCE OFF CACHE BOOL "NRD confidence inputs disabled" FORCE)
set(NRD_SUPPORTS_DISOCCLUSION_THRESHOLD_MIX OFF CACHE BOOL "NRD disocclusion mix disabled" FORCE)
set(NRD_SUPPORTS_ANTIFIREFLY ON CACHE BOOL "NRD anti-firefly support" FORCE)
set(NRD_SUPPORTS_QUAD_INTRINSICS OFF CACHE BOOL "NRD quad intrinsics disabled; no derivative extension" FORCE)
set(REBLUR_PERFORMANCE_MODE OFF CACHE BOOL "ReBLUR performance mode disabled" FORCE)
set(NRD_NORMAL_ENCODING 2 CACHE STRING "R10_G10_B10_A2_UNORM normals and material IDs" FORCE)
set(NRD_ROUGHNESS_ENCODING 1 CACHE STRING "Linear roughness" FORCE)
set(NRD_SHADERS_PATH "${CMAKE_BINARY_DIR}/nrd-shaders" CACHE STRING "NRD generated shader directory" FORCE)

# Use the SDK compiler selected by Harmonia rather than downloading an unrelated
# compiler or finding FXC. A missing SDK DXC is a hard configure error.
set(SHADERMAKE_FIND_COMPILERS ON CACHE BOOL "ShaderMake compiler discovery" FORCE)
set(SHADERMAKE_FIND_FXC OFF CACHE BOOL "Do not find FXC" FORCE)
set(SHADERMAKE_FIND_DXC OFF CACHE BOOL "Do not download DXC" FORCE)
set(SHADERMAKE_FIND_DXC_VK ON CACHE BOOL "Use Vulkan SDK DXC" FORCE)
set(SHADERMAKE_FIND_SLANG OFF CACHE BOOL "Use Harmonia's existing Slang" FORCE)
if(WIN32)
    set(_harmonia_nrd_dxc "${VULKANSDK_BIN_DIR}/dxc.exe")
else()
    set(_harmonia_nrd_dxc "${VULKANSDK_BIN_DIR}/dxc")
endif()
if(NOT EXISTS "${_harmonia_nrd_dxc}")
    message(FATAL_ERROR "NRD SPIR-V build requires Vulkan SDK DXC at: ${_harmonia_nrd_dxc}")
endif()
set(SHADERMAKE_DXC_VK_PATH "${_harmonia_nrd_dxc}" CACHE FILEPATH "DXC used for NRD SPIR-V" FORCE)
unset(_harmonia_nrd_dxc)

FetchContent_MakeAvailable(nrd)

# NRD v4.18.0 adds -mssse3 only for non-MSVC frontends, while MathLib's
# intrinsics require it under ClangCL too. Keep the workaround on NRD alone.
if(MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|X86_64)$")
    target_compile_options(NRD PRIVATE -mssse3)
endif()

set(HARMONIA_SHADER_OUTPUT_DIR "${CMAKE_BINARY_DIR}/shaders")
set(HARMONIA_ENTRY_SHADERS
    accumulation.slang
    sms_queue_control.slang
    sms_queue_validate.slang
    denoiser.slang
    nrd_pack.slang
    nrd_compose.slang
    tonemap_vert.slang
    tonemap.slang
    glare.slang:prefilterMain
    glare.slang:downsampleMain
    glare.slang:upsampleMain
    subgroup_bench_atomic.comp.slang
    subgroup_bench_scan.comp.slang
    pipeline_binary_probe.comp.slang
    deform.comp.slang
    perf4_probe.rgen.slang
    perf4_probe.rchit.slang
    perf4_probe.rmiss.slang
)

# Layered targets (AR2): the include-DAG of ARCHITECTURE.md expressed as
# target_link_libraries - an upward include is now a COMPILE error, a
# cross-layer link a LINK error. Bottom-up; harmonia::harmonia stays the
# consumer-facing alias (now the app-layer target).
set(HARMONIA_vocab_SOURCES
    src/harmonia/vma_impl.cpp
)
set(HARMONIA_utils_SOURCES
    src/harmonia/utils/Aces.cpp
    src/harmonia/utils/ColorSpace.cpp
)
set(HARMONIA_core_SOURCES
    src/harmonia/core/Buffer.cpp
    src/harmonia/core/CommandPool.cpp
    src/harmonia/core/DescriptorBufferWriter.cpp
    src/harmonia/core/DdsImage.cpp
    src/harmonia/core/HostImageUpload.cpp
    src/harmonia/core/HostMemoryBudget.cpp
    src/harmonia/core/HostThreads.cpp
    src/harmonia/core/Image.cpp
    src/harmonia/core/Logger.cpp
    src/harmonia/core/MemoryBudget.cpp
    src/harmonia/core/PipelineBinaryCache.cpp
    src/harmonia/core/ShaderModule.cpp
)
set(HARMONIA_low_level_SOURCES
    src/harmonia/vulkan_init/Capabilities.cpp
    src/harmonia/vulkan_init/Context.cpp
    src/harmonia/vulkan_init/ContextLifecycle.cpp
    src/harmonia/vulkan_init/DeviceFault.cpp
    src/harmonia/vulkan_init/PhysicalDevice.cpp
    src/harmonia/vulkan_init/DebugUtils.cpp
)
set(HARMONIA_rt_SOURCES
    src/harmonia/rt/AccelerationStructure.cpp
    src/harmonia/rt/MicromapBuilder.cpp
    src/harmonia/rt/TlasBuilder.cpp
)
set(HARMONIA_scene_reader_SOURCES
    src/harmonia/scene_reader/AetherSceneReader.cpp
)
set(HARMONIA_scene_SOURCES
    src/harmonia/scene/Geometry.cpp
    src/harmonia/scene/IblProbe.cpp
    src/harmonia/scene/Light.cpp
    src/harmonia/scene/Mesh.cpp
    src/harmonia/scene/MaterialLibrary.cpp
    src/harmonia/scene/ProceduralGeometry.cpp
    src/harmonia/scene/DeformPass.cpp
    src/harmonia/scene/SceneBase.cpp
    src/harmonia/scene/SceneLoader.cpp
    src/harmonia/scene/Texture.cpp
)
set(HARMONIA_scene_rt_SOURCES
    src/harmonia/scene_rt/TriangleMesh.hpp
    src/harmonia/scene_rt/Sphere.hpp
    src/harmonia/scene_rt/EmissiveBuilder.hpp
    src/harmonia/scene_rt/SceneRt.hpp
    src/harmonia/scene_rt/GeometryRt.cpp
    src/harmonia/scene_rt/SceneRt.cpp
    src/harmonia/scene_rt/EmissiveBuilder.cpp
)
set(HARMONIA_passes_SOURCES
    src/harmonia/renderer/Camera.cpp
    src/harmonia/renderer/CameraAssembly.cpp
    src/harmonia/renderer/Descriptors.cpp
    src/harmonia/renderer/Pipeline.cpp
    src/harmonia/pipeline/AccumulationPass.cpp
    src/harmonia/pipeline/GlarePass.cpp
    src/harmonia/pipeline/SmsPass.cpp
    src/harmonia/pipeline/DenoisingResources.cpp
    src/harmonia/pipeline/NrdAdapter.cpp
    src/harmonia/pipeline/NrdVulkanAdapter.cpp
    src/harmonia/pipeline/NrdGuidePipeline.cpp
    src/harmonia/pipeline/SceneOutputCopyPass.cpp
    src/harmonia/pipeline/SceneOutputCopyPassDenoise.cpp
    src/harmonia/pipeline/SceneOutputCopyPassDN3.cpp
    src/harmonia/presentation/ImageCapture.cpp
    src/harmonia/presentation/Swapchain.cpp
    src/harmonia/presentation/ToneMapper.cpp
)
set(HARMONIA_app_SOURCES
    src/harmonia/app/App.cpp
    src/harmonia/app/AppPresent.cpp
    src/harmonia/app/CliParser.cpp
    src/harmonia/app/FrameSync.cpp
    src/harmonia/app/GreenScreenRenderer.cpp
    src/harmonia/app/OffscreenCapture.cpp
    src/harmonia/app/RenderSession.cpp
    src/harmonia/app/RenderSessionCapture.cpp
    src/harmonia/app/RenderSessionScene.cpp
)

# Volk — compiled from the Vulkan SDK source.
if(NOT TARGET volk)
    add_library(volk STATIC "${VULKANSDK_VOLK_SOURCE}")
    target_include_directories(volk SYSTEM PUBLIC "${VULKANSDK_INCLUDE_DIR}")
    set_target_properties(volk PROPERTIES LINKER_LANGUAGE C)
endif()

add_library(harmonia_project_options INTERFACE)
harmonia_configure_target(harmonia_project_options)

add_library(harmonia_vulkan_sdk INTERFACE)
target_include_directories(harmonia_vulkan_sdk SYSTEM INTERFACE "${VULKANSDK_INCLUDE_DIR}")
target_link_libraries(harmonia_vulkan_sdk INTERFACE ${VULKANSDK_LIBRARIES})

find_package(OpenImageIO REQUIRED)
find_package(tomlplusplus CONFIG REQUIRED)

# Resolve Harmonia's shaders relative to Harmonia's own source tree so the
# tonemap shaders compile correctly when Harmonia is consumed via FetchContent
# (CMAKE_SOURCE_DIR would otherwise point at the consumer project).
# Also expose the source dir so consumers (Hyperion, Theia) can add it to
# COMPILE_SLANG_EXTRA_INCLUDE_DIRS and import shared Slang modules directly.
set(HARMONIA_SHADER_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
    CACHE INTERNAL "Harmonia Slang shader source directory for consumer include paths")
set(COMPILE_SLANG_SHADER_ROOT "${HARMONIA_SHADER_SOURCE_DIR}")
# NRD guide entries include the unmodified pinned helper and its generated
# configuration; no NRD formula is copied into Harmonia's shader modules.
set(COMPILE_SLANG_EXTRA_INCLUDE_DIRS "${nrd_SOURCE_DIR}/Shaders")
set(COMPILE_SLANG_EXTRA_DEPENDS
    "${nrd_SOURCE_DIR}/Shaders/NRD.hlsli"
    "${nrd_SOURCE_DIR}/Shaders/NRDConfig.hlsli")
compile_slang_shaders(harmonia_shaders "${HARMONIA_SHADER_OUTPUT_DIR}" ${HARMONIA_ENTRY_SHADERS})
unset(COMPILE_SLANG_EXTRA_DEPENDS)
unset(COMPILE_SLANG_EXTRA_INCLUDE_DIRS)
unset(COMPILE_SLANG_SHADER_ROOT)

add_library(harmonia_vocab STATIC ${HARMONIA_vocab_SOURCES})
add_library(harmonia::vocab ALIAS harmonia_vocab)
add_library(harmonia_utils STATIC ${HARMONIA_utils_SOURCES})
add_library(harmonia::utils ALIAS harmonia_utils)
target_link_libraries(harmonia_utils PUBLIC harmonia::vocab slang-math)
add_library(harmonia_core STATIC ${HARMONIA_core_SOURCES})
add_library(harmonia::core ALIAS harmonia_core)
target_link_libraries(harmonia_core PUBLIC harmonia::utils volk)
add_library(harmonia_low_level STATIC ${HARMONIA_low_level_SOURCES})
add_library(harmonia::low_level ALIAS harmonia_low_level)
target_link_libraries(harmonia_low_level PUBLIC harmonia::core)
add_library(harmonia_rt STATIC ${HARMONIA_rt_SOURCES})
add_library(harmonia::rt ALIAS harmonia_rt)
target_link_libraries(harmonia_rt PUBLIC harmonia::core aether)
# The reader module of the scene description interface (seam 1): the one module whose files
# include the description's reader layer (aether/format), whose headers include toml++ (a public
# dependency of the description library, so it arrives through aether::aether). It depends on the
# vocabulary (the include root and the compile options) and on the description library only, so
# scene (and everything above) reaches a format through its two ports.
add_library(harmonia_scene_reader STATIC ${HARMONIA_scene_reader_SOURCES})
add_library(harmonia::scene_reader ALIAS harmonia_scene_reader)
target_link_libraries(harmonia_scene_reader PUBLIC harmonia::vocab aether::aether)

add_library(harmonia_scene STATIC ${HARMONIA_scene_SOURCES})
add_library(harmonia::scene ALIAS harmonia_scene)
# scene interprets the description the reader produced; it reads no TOML itself (no toml++ link).
target_link_libraries(harmonia_scene PUBLIC harmonia::scene_reader harmonia::rt aether
    PRIVATE OpenImageIO::OpenImageIO)
add_library(harmonia_scene_rt STATIC ${HARMONIA_scene_rt_SOURCES})
add_library(harmonia::scene_rt ALIAS harmonia_scene_rt)
target_link_libraries(harmonia_scene_rt PUBLIC harmonia::scene harmonia::rt)
add_library(harmonia_passes STATIC ${HARMONIA_passes_SOURCES})
add_library(harmonia::passes ALIAS harmonia_passes)
target_link_libraries(harmonia_passes PUBLIC harmonia::scene harmonia::core OpenImageIO::OpenImageIO NRD)
add_library(harmonia_app STATIC ${HARMONIA_app_SOURCES})
add_library(harmonia::app_layer ALIAS harmonia_app)
target_link_libraries(harmonia_app PUBLIC harmonia::passes harmonia::scene_rt)
add_dependencies(harmonia_app harmonia_shaders)
add_library(harmonia::harmonia ALIAS harmonia_app)

target_include_directories(harmonia_vocab
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(harmonia_vocab
    PUBLIC harmonia_project_options harmonia_vulkan_sdk volk
)
target_link_libraries(harmonia_utils
    PUBLIC slang-math::slang-math
)
target_link_libraries(harmonia_core
    PUBLIC
)
target_link_libraries(harmonia_scene
    PUBLIC aether::aether
)

target_link_libraries(harmonia_app
    PUBLIC harmonia_project_options harmonia_vulkan_sdk harmonia::low_level
)

target_compile_definitions(harmonia_app
    PUBLIC HARMONIA_SHADER_DIR=\"${HARMONIA_SHADER_OUTPUT_DIR}\"
           VK_ENABLE_BETA_EXTENSIONS # propagate to consumers (Hyperion/Theia) — OMM types are beta-flagged
)

# Tests only build when Harmonia is the top-level project.
if(PROJECT_IS_TOP_LEVEL AND BUILD_TESTING)
    find_package(GTest QUIET)
    if(NOT GTest_FOUND)
        set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
        FetchContent_Declare(
            googletest
            GIT_REPOSITORY https://github.com/google/googletest.git
            GIT_TAG v1.15.2
            GIT_SHALLOW TRUE
        )
        FetchContent_MakeAvailable(googletest)
        # gtest v1.15.2 has an implicit char8_t->char32_t conversion in C++23;
        # suppress it - but only where the compiler actually KNOWS
        # -Wno-character-conversion (clang added that group after the runner
        # images' bundled clang; unknown -Wno-* options are silent until
        # -Werror, where they hard-fail - observed in CI). The check runs with
        # -Werror so it fails exactly like the real build would; a compiler
        # whose check fails also cannot emit the warning, so flag and warning
        # stay coupled (clang-cl 22 warns AND knows the flag).
        include(CheckCXXCompilerFlag)
        set(_harmonia_saved_required_flags "${CMAKE_REQUIRED_FLAGS}")
        set(CMAKE_REQUIRED_FLAGS "${CMAKE_REQUIRED_FLAGS} -Werror")
        check_cxx_compiler_flag("-Wno-character-conversion" HARMONIA_HAVE_WNO_CHARACTER_CONVERSION)
        set(CMAKE_REQUIRED_FLAGS "${_harmonia_saved_required_flags}")
        if(HARMONIA_HAVE_WNO_CHARACTER_CONVERSION)
            foreach(_gt_tgt IN ITEMS gtest gtest_main gmock gmock_main)
                if(TARGET ${_gt_tgt})
                    target_compile_options(${_gt_tgt} PRIVATE
                        $<$<CXX_COMPILER_ID:Clang,MSVC>:-Wno-character-conversion>
                    )
                endif()
            endforeach()
        endif()
    endif()
    if(TARGET gtest)
        set_property(TARGET gtest PROPERTY SYSTEM ON)
    endif()
    if(TARGET gtest_main)
        set_property(TARGET gtest_main PROPERTY SYSTEM ON)
    endif()
    if(NOT TARGET GTest::gtest AND TARGET gtest)
        add_library(GTest::gtest ALIAS gtest)
    endif()
    if(NOT TARGET GTest::gtest_main AND TARGET gtest_main)
        add_library(GTest::gtest_main ALIAS gtest_main)
    endif()
    add_subdirectory(tests)
endif()

# Static-analysis ctest lane: parallel clang-tidy over
# build/compile_commands.json, classified per the .clang-tidy WarningsAsErrors
# contract. Skips (77) when clang-tidy / Python3 / the database is unavailable.
if(PROJECT_IS_TOP_LEVEL)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME test_tidy
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/check_tidy.py)
        set_tests_properties(test_tidy PROPERTIES SKIP_RETURN_CODE 77 LABELS analysis RUN_SERIAL TRUE)
        # The architecture gate: the engine (tools/check_arch.py) and the
        # ARCHITECTURE.md contract are vendored in this repository, so the
        # gate needs no per-user install and runs everywhere, CI included.
        add_test(NAME test_arch
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/check_arch.py
                         --repo "${CMAKE_SOURCE_DIR}" --doc "${CMAKE_SOURCE_DIR}/ARCHITECTURE.md")
        set_tests_properties(test_arch PROPERTIES SKIP_RETURN_CODE 77 LABELS analysis RUN_SERIAL TRUE)
        # The documentation gate: tools/check_docs_refs.py is vendored too.
        # A link that resolves to nothing always fails; --strict promotes a
        # dangling backticked path to a finding as well.
        add_test(NAME test_docs_refs
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/check_docs_refs.py
                         "${CMAKE_SOURCE_DIR}" --strict)
        set_tests_properties(test_docs_refs PROPERTIES SKIP_RETURN_CODE 77 LABELS analysis RUN_SERIAL TRUE)
        # The seam gate: tools/check_seams.py and its contract
        # tools/check_seams.toml are vendored too. It turns the include
        # rules of the family's seams (PLAN.md, "Architecture seams") into a
        # per-repository check - here, that the description's reader layer
        # (aether/format) is included by the reader module (scene_reader) only
        # and never by a header. test_check_seams.py is the gate's self-test
        # on synthetic trees (CPU only, no build).
        add_test(NAME test_seams
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/check_seams.py
                         --repo "${CMAKE_SOURCE_DIR}")
        set_tests_properties(test_seams PROPERTIES SKIP_RETURN_CODE 77 LABELS analysis RUN_SERIAL TRUE)
        add_test(NAME test_check_seams
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/test_check_seams.py)
        set_tests_properties(test_check_seams PROPERTIES LABELS analysis RUN_SERIAL TRUE)
        add_test(NAME test_check_dead
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/test_check_dead.py)
        set_tests_properties(test_check_dead PROPERTIES LABELS analysis RUN_SERIAL TRUE)
        # The diagram gate: tools/mermaid parses and renders every Mermaid block of the
        # tracked Markdown with the pinned Mermaid 13 (the CI lint job runs `npm ci` and
        # the check; locally install once with `npm ci` in tools/mermaid). Registered
        # where Node and that install exist.
        find_program(NODE_EXECUTABLE NAMES node)
        find_package(Git QUIET)
        if(NODE_EXECUTABLE AND Git_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/tools/mermaid/node_modules/mermaid/package.json")
            add_test(NAME test_mermaid
                     COMMAND ${NODE_EXECUTABLE} "${CMAKE_SOURCE_DIR}/tools/mermaid/check_mermaid.mjs" "${CMAKE_SOURCE_DIR}")
            set_tests_properties(test_mermaid PROPERTIES LABELS analysis RUN_SERIAL TRUE
                                 ENVIRONMENT "GIT=${GIT_EXECUTABLE}")
        endif()
        # The dead-code gate runs the vendored snapshot in family mode: a
        # header that only another repository includes is not dead, so the
        # gate needs the sibling checkouts next to this repository. A
        # checkout without siblings (a CI runner) skips the registration.
        get_filename_component(CHECK_DEAD_FAMILY "${CMAKE_SOURCE_DIR}" DIRECTORY)
        set(CHECK_DEAD_SIBLINGS "")
        file(GLOB _check_dead_entries LIST_DIRECTORIES true "${CHECK_DEAD_FAMILY}/*")
        foreach(_entry IN LISTS _check_dead_entries)
            get_filename_component(_entry_abs "${_entry}" ABSOLUTE)
            if(IS_DIRECTORY "${_entry_abs}" AND NOT _entry_abs STREQUAL CMAKE_SOURCE_DIR)
                list(APPEND CHECK_DEAD_SIBLINGS "${_entry_abs}")
            endif()
        endforeach()
        if(CHECK_DEAD_SIBLINGS)
            add_test(NAME test_dead
                     COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/check_dead.py
                             --repo "${CMAKE_SOURCE_DIR}"
                             --family "${CMAKE_SOURCE_DIR}/..")
            set_tests_properties(test_dead PROPERTIES SKIP_RETURN_CODE 77 LABELS analysis RUN_SERIAL TRUE)
        endif()
        # PAR1/PAR4 metric receipts (CPU-only, no GPU): the tone-mapped metric
        # layer (ACES/AgX operators + the tm_mean_diff gate hook) and the
        # BT.2100 ICtCp perceptual-uniformity distance in compare_renders.py.
        add_test(NAME test_compare_metrics
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/test_compare_metrics.py)
        set_tests_properties(test_compare_metrics PROPERTIES LABELS analysis RUN_SERIAL TRUE)
        # ANI6 sequence-gate receipts (CPU-only, no GPU): frame pairing, temporal
        # aggregates, strict-AND-across-frames and the PAR0 threshold mirror in
        # compare_sequences.py (the non-AI video metric - PLAN PAR3/ANI6).
        add_test(NAME test_compare_sequences
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/test_compare_sequences.py)
        set_tests_properties(test_compare_sequences PROPERTIES LABELS analysis RUN_SERIAL TRUE)
        # T1/T5 receipt (CPU-only, no GPU): the independent Python reference of the per-map texture
        # coordinates (UV transform, box/sphere/tube projections in Aether axes, with the Blender ->
        # Aether axis conversion checked) must equal the committed oracle header the GPU test
        # tests/component/test_texture_coordinates.cpp runs the shipped shader function against.
        add_test(NAME test_texture_coordinates_oracle
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/texture_coordinates_oracle.py --check)
        set_tests_properties(test_texture_coordinates_oracle PROPERTIES LABELS analysis RUN_SERIAL TRUE)
    endif()
endif()


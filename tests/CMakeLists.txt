include(GoogleTest)

# ---------------------------------------------------------------------------
# Unit tests — pure CPU, no Vulkan, no GPU resources
# ---------------------------------------------------------------------------
add_executable(harmonia_unit_tests
    unit/test_colorspace.cpp
    unit/test_colorspace_seams.cpp
    unit/test_app_args.cpp
    unit/test_tonemap.cpp
    unit/test_aces.cpp
    unit/test_math.cpp
    unit/test_rng.cpp
    unit/test_env_sampling_contract.cpp
    unit/test_procedural_geometry.cpp
    unit/test_emissive.cpp
    unit/test_device_fault.cpp
    unit/test_pipeline_creation_feedback.cpp
    unit/test_camera_assembly.cpp
    unit/test_scene_lights.cpp
    unit/test_scene_evaluation.cpp
    unit/test_scene_reader.cpp
    unit/test_dds_image.cpp
    unit/test_host_image_upload.cpp
    unit/test_nrd_adapter.cpp
    unit/test_texture_sampling.cpp
    unit/test_denoising_resources.cpp
    unit/test_env_bounds.cpp
    unit/test_quiesce_backoff.cpp
    unit/test_deadline.cpp
    unit/test_host_memory_budget.cpp
    unit/test_memory_budget.cpp
    unit/test_error_latch.cpp
    unit/test_host_threads.cpp
    unit/test_machine_profile.cpp
    unit/test_pipeline_binary_cache_policy.cpp
    unit/test_atomic_file.cpp
)

target_link_libraries(harmonia_unit_tests
    PRIVATE harmonia::harmonia harmonia::low_level harmonia_project_options GTest::gtest GTest::gtest_main
)

# The CPU-only DDS parser is pinned to the DirectXTex fixtures of tests/assets/dds; the reader
# port's differential receipts (unit/test_scene_reader.cpp) read the Aether fixture assets.
target_compile_definitions(harmonia_unit_tests
    PRIVATE HARMONIA_TEST_ASSETS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
            AETHER_ASSETS_DIR="${aether_SOURCE_DIR}/assets"
)

# Test discovery runs each fresh test executable once (a cold DLL load or a virus scan on
# its first start); the 5 s default fails a build on a loaded machine. The 3600 s bound is
# a scheduling bound far above every workload, not a test oracle.
gtest_discover_tests(harmonia_unit_tests DISCOVERY_TIMEOUT 60 PROPERTIES RUN_SERIAL TRUE TIMEOUT 3600)

# ---------------------------------------------------------------------------
# Component tests — single Vulkan object lifecycle (Buffer, Image, CommandPool)
#
# One Vulkan context is created in component/main.cpp and shared across all
# tests via the VulkanTestFixture infrastructure.  Tests GTEST_SKIP() when no
# Vulkan device is available.
# ---------------------------------------------------------------------------
add_executable(harmonia_component_tests
    component/main.cpp
    component/test_buffer.cpp
    component/test_image.cpp
    component/test_accumulation_pass.cpp
    component/test_scene_output_copy_pass.cpp
    component/test_scene_output_copy_pass_dn3m4.cpp
    component/test_subgroup_bench.cpp
    component/test_perf4_reorder_probe.cpp
    component/test_pipeline_binary_probe.cpp
    component/test_pipeline_binary_cache.cpp
    component/test_one_shot_timeout.cpp
    component/test_tlas_refit.cpp
    component/test_skin_runtime.cpp
    component/test_deform_gpu.cpp
    component/test_commandpool.cpp
    component/test_sms.cpp
    component/test_sms_queue.cpp
    component/test_frame_completion.cpp
    component/test_bsdf_measure.cpp
    component/test_thin_wall_probe.cpp
    component/test_bsdf_sampler_consistency.cpp
    component/test_aov_light_pass.cpp
    component/test_openpbr_conformance.cpp
    component/test_rect_light_mis.cpp
    component/test_thin_smooth_sample.cpp
    component/test_bump_terminator.cpp
    component/test_parity_batch1.cpp
    component/test_photon_map.cpp
    component/test_aces_gpu.cpp
    component/test_surface_frame.cpp
    component/test_extra_maps.cpp
    component/test_texture_coordinates.cpp
    component/test_sampler_cache.cpp
    component/test_texture_metadata_scene.cpp
    component/test_openpbr_input_maps.cpp
    component/test_glare_pass.cpp
    component/test_host_image_upload_dds.cpp
    component/test_nrd_vulkan_adapter.cpp
    component/test_nrd_guide_pipeline.cpp
)

target_link_libraries(harmonia_component_tests
    PRIVATE harmonia::harmonia harmonia::low_level harmonia_project_options GTest::gtest
)

target_include_directories(harmonia_component_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

set(COMPILE_SLANG_SHADER_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/shaders")
set(COMPILE_SLANG_EXTRA_INCLUDE_DIRS "${PROJECT_SOURCE_DIR}/shaders")
set(COMPILE_SLANG_EXTRA_DEPENDS "${PROJECT_SOURCE_DIR}/shaders/sms.slang"
    "${PROJECT_SOURCE_DIR}/shaders/sms_geometry.slang" "${PROJECT_SOURCE_DIR}/shaders/sms_solver.slang"
    "${PROJECT_SOURCE_DIR}/shaders/sms_queue.slang"
    "${PROJECT_SOURCE_DIR}/shaders/photon_map.slang" "${PROJECT_SOURCE_DIR}/shaders/photon_types.slang")
compile_slang_shaders(harmonia_test_shaders "${CMAKE_CURRENT_BINARY_DIR}/shaders"
    sms_test.slang sms_reciprocal_test.slang sms_trial_test.slang sms_geometry_test.slang
    sms_projected_test.slang sms_root_test.slang sms_measure_test.slang sms_queue_test.slang sms_queue_grid_test.slang
    sms_three_test.slang
    sms_three_root_test.slang
    sms_transport_test.slang
    sms_partition_test.slang
    sms_prior_test.slang
    sms_path_test.slang
    sms_queue_prior_test.slang
    "${PROJECT_SOURCE_DIR}/shaders/sms_queue_control.slang"
    "${PROJECT_SOURCE_DIR}/shaders/sms_queue_validate.slang"
    texture_level_readback_test.slang
    photon_map_test.slang)
unset(COMPILE_SLANG_EXTRA_DEPENDS)
unset(COMPILE_SLANG_SHADER_ROOT)
unset(COMPILE_SLANG_EXTRA_INCLUDE_DIRS)
add_dependencies(harmonia_component_tests harmonia_test_shaders)
# skin_deform.comp.spv is a harmonia_shaders entry (the shared pass loads it
# from HARMONIA_SHADER_DIR) - make the test target build it explicitly.
add_dependencies(harmonia_component_tests harmonia_shaders)
target_compile_definitions(harmonia_component_tests PRIVATE
    HARMONIA_TEST_SHADER_DIR="${CMAKE_CURRENT_BINARY_DIR}/shaders"
    HARMONIA_TEST_ASSETS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
)

# DISCOVERY_TIMEOUT and TIMEOUT as for harmonia_unit_tests: this GPU suite holds the slowest
# tests of the repository, about 10 s each.
gtest_discover_tests(harmonia_component_tests DISCOVERY_TIMEOUT 60 PROPERTIES RUN_SERIAL TRUE TIMEOUT 3600)

# Focused NRD/A-SVGF component binary. Keeping this separate from the unrelated
# BSDF measurement shader also makes the NRD stage independently buildable when
# that heavyweight research receipt is being changed in the dirty tree.
add_executable(harmonia_nrd_component_tests
    component/main.cpp
    component/test_nrd_vulkan_adapter.cpp
    component/test_nrd_guide_pipeline.cpp
    component/test_scene_output_copy_pass.cpp
)
target_link_libraries(harmonia_nrd_component_tests
    PRIVATE harmonia::harmonia harmonia::low_level harmonia_project_options GTest::gtest
)
target_include_directories(harmonia_nrd_component_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(harmonia_nrd_component_tests PRIVATE
    HARMONIA_SHADER_DIR="${HARMONIA_SHADER_OUTPUT_DIR}"
)
add_dependencies(harmonia_nrd_component_tests harmonia_shaders)
gtest_discover_tests(harmonia_nrd_component_tests DISCOVERY_TIMEOUT 60 PROPERTIES RUN_SERIAL TRUE TIMEOUT 3600)

set(COMPILE_SLANG_EXTRA_INCLUDE_DIRS "${PROJECT_SOURCE_DIR}/shaders")
# The measure test imports the shipped BSDF: a change to one of these modules recompiles the
# test, so it never measures stale SPIR-V.
set(COMPILE_SLANG_EXTRA_DEPENDS "${PROJECT_SOURCE_DIR}/shaders/bsdf.slang"
    "${PROJECT_SOURCE_DIR}/shaders/path_integrator.slang" "${PROJECT_SOURCE_DIR}/shaders/surface.slang"
    "${PROJECT_SOURCE_DIR}/shaders/env_sample.slang"
    "${PROJECT_SOURCE_DIR}/shaders/bsdf_shared.slang" "${PROJECT_SOURCE_DIR}/shaders/math.slang"
    "${PROJECT_SOURCE_DIR}/shaders/common.slang" "${PROJECT_SOURCE_DIR}/shaders/gpu_types.slang"
    "${PROJECT_SOURCE_DIR}/shaders/rng.slang" "${PROJECT_SOURCE_DIR}/shaders/aces.slang")
compile_slang_shaders(harmonia_bsdf_test_shaders "${CMAKE_CURRENT_BINARY_DIR}/shaders"
    # The measurement modes are spread over several entry points of the same file: one unsplit
    # entry point does not compile at -O2 (mode table: bsdf_measure_test.slang, kBsdfMeasureParts).
    # Every entry point is named explicitly, so no module carries the whole file.
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/bsdf_measure_test.slang:main"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/bsdf_measure_test.slang:part02"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/bsdf_measure_test.slang:part03"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/bsdf_measure_test.slang:part04"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/bsdf_measure_test.slang:part05"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/bsdf_measure_test.slang:part06"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/bsdf_measure_test.slang:part07"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/bsdf_measure_test.slang:part08"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/bsdf_measure_test.slang:part09"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/bsdf_measure_test.slang:part10"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/bsdf_measure_test.slang:part168"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/bsdf_measure_test.slang:part169"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/parity_batch1_test.slang"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/bsdf_cycles_probe.slang"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/medium_state_test.slang"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/thin_wall_probe_test.slang"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/bsdf_sampler_consistency_test.slang"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/aov_light_pass_test.slang"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/openpbr_conformance_test.slang"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/rect_light_mis_test.slang"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/thin_smooth_sample_test.slang"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/bump_terminator_test.slang"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/aces_test.slang")
unset(COMPILE_SLANG_EXTRA_DEPENDS)
unset(COMPILE_SLANG_EXTRA_INCLUDE_DIRS)
add_dependencies(harmonia_component_tests harmonia_bsdf_test_shaders)

set(COMPILE_SLANG_EXTRA_INCLUDE_DIRS "${PROJECT_SOURCE_DIR}/shaders")
set(COMPILE_SLANG_EXTRA_DEPENDS "${PROJECT_SOURCE_DIR}/shaders/surface.slang"
    "${PROJECT_SOURCE_DIR}/shaders/math.slang" "${PROJECT_SOURCE_DIR}/shaders/common.slang"
    "${PROJECT_SOURCE_DIR}/shaders/gpu_types.slang" "${PROJECT_SOURCE_DIR}/shaders/rng.slang")
compile_slang_shaders(harmonia_surface_test_shaders "${CMAKE_CURRENT_BINARY_DIR}/shaders"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/surface_frame_test.slang"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/extra_maps_test.slang"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/openpbr_input_maps_test.slang")
compile_slang_shaders(harmonia_texture_coordinates_shader "${CMAKE_CURRENT_BINARY_DIR}/shaders"
    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/texture_coordinates_test.slang")
add_dependencies(harmonia_component_tests harmonia_texture_coordinates_shader)
unset(COMPILE_SLANG_EXTRA_DEPENDS)
unset(COMPILE_SLANG_EXTRA_INCLUDE_DIRS)
add_dependencies(harmonia_component_tests harmonia_surface_test_shaders)
target_compile_definitions(harmonia_component_tests PRIVATE
    HARMONIA_TEST_SHADER_DIR="${CMAKE_CURRENT_BINARY_DIR}/shaders")

# ---------------------------------------------------------------------------
# Integration tests — full Context creation end-to-end
# ---------------------------------------------------------------------------
add_executable(harmonia_integration_tests
    integration/main.cpp
    integration/test_context.cpp
    integration/test_scene_loader.cpp
    integration/test_ibl_probe_encoding.cpp
    integration/test_frame_completion_capture.cpp
    integration/test_capture_failures.cpp
    integration/test_capture_shutter.cpp
    integration/test_capture_glare.cpp
    integration/test_render_session_headless.cpp
)

target_link_libraries(harmonia_integration_tests
    PRIVATE harmonia::harmonia harmonia::low_level harmonia_project_options GTest::gtest
)

target_include_directories(harmonia_integration_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

target_compile_definitions(harmonia_integration_tests
    PRIVATE AETHER_ASSETS_DIR="${aether_SOURCE_DIR}/assets"
)

gtest_discover_tests(harmonia_integration_tests DISCOVERY_TIMEOUT 60 PROPERTIES RUN_SERIAL TRUE TIMEOUT 3600)

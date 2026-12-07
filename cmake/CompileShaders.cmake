include_guard(GLOBAL)

# Shared Slang→SPIR-V build rule used identically by Harmonia, Hyperion and
# Theia: every entry shader is compiled at build time into <output_dir> (the
# project's *_SHADER_DIR compile definition), and the renderers load the .spv
# files from that absolute path — never from a working-directory-relative one.
#
# Set COMPILE_SLANG_SHADER_ROOT before calling to compile shaders from a
# different source tree (used when a project is consumed via FetchContent);
# it defaults to <project>/shaders.
#
# Set COMPILE_SLANG_OPTIMIZATION before calling to change the Slang optimizer
# flags for that call; the default is -O2. A renderer can compile one shader in
# a call of its own at another level - Theia's GI kernel in continuous
# integration, whose -O2 compile needs 24 GiB of memory.
function(compile_slang_shaders target output_dir)
    if(NOT SLANGC_EXECUTABLE)
        message(FATAL_ERROR "SLANGC_EXECUTABLE is not set. Include VulkanSDK.cmake before CompileShaders.cmake.")
    endif()

    if(ARGC LESS 3)
        message(FATAL_ERROR "compile_slang_shaders(target output_dir shader1 shader2 ...) requires at least one shader.")
    endif()

    if(DEFINED COMPILE_SLANG_SHADER_ROOT)
        set(_shader_root "${COMPILE_SLANG_SHADER_ROOT}")
    else()
        set(_shader_root "${CMAKE_SOURCE_DIR}/shaders")
    endif()

    if(DEFINED COMPILE_SLANG_OPTIMIZATION)
        set(_optimization "${COMPILE_SLANG_OPTIMIZATION}")
    else()
        set(_optimization "-O2")
    endif()

    # Build the list of extra -I flags from COMPILE_SLANG_EXTRA_INCLUDE_DIRS.
    # Consumers (Hyperion, Theia) set this to HARMONIA_SHADER_SOURCE_DIR so that
    # shared Slang modules (math, bsdf, env, env_sample, …) resolve to Harmonia's
    # source tree rather than requiring per-renderer copies.
    set(_extra_include_flags)
    if(DEFINED COMPILE_SLANG_EXTRA_INCLUDE_DIRS)
        foreach(_extra_dir IN LISTS COMPILE_SLANG_EXTRA_INCLUDE_DIRS)
            list(APPEND _extra_include_flags "-I" "${_extra_dir}")
        endforeach()
    endif()

    # Extra preprocessor defines (e.g. -DPOSITION_FETCH_ENABLED) and explicit
    # file dependencies (e.g. for shaders that #include another source file).
    set(_extra_define_flags)
    if(DEFINED COMPILE_SLANG_EXTRA_DEFINES)
        list(APPEND _extra_define_flags ${COMPILE_SLANG_EXTRA_DEFINES})
    endif()
    set(_extra_depends)
    if(DEFINED COMPILE_SLANG_EXTRA_DEPENDS)
        list(APPEND _extra_depends ${COMPILE_SLANG_EXTRA_DEPENDS})
    endif()

    # Every Slang source in the local and imported roots is a support dependency. A hand-maintained
    # module list silently omitted surface.slang: Hyperion kept rendering with stale closesthit.spv
    # after the shared OpenPBR texture-map semantics changed. Rebuilding the entries conservatively
    # is cheap compared with executing a shader that no longer matches the validated host/materials.
    set(_support_shaders)
    foreach(_dir "${_shader_root}" ${COMPILE_SLANG_EXTRA_INCLUDE_DIRS})
        if(EXISTS "${_dir}")
            file(GLOB _dir_shaders CONFIGURE_DEPENDS "${_dir}/*.slang")
            list(APPEND _support_shaders ${_dir_shaders})
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _support_shaders)

    set(_outputs)

    foreach(_shader IN LISTS ARGN)
        # "file.slang:entryName" compiles a SECOND entry point from the same
        # source module (one .spv per entry): <file_we>.<entryName>.spv. Plain
        # names keep the historical behaviour (entry "main", <file_we>.spv).
        set(_entry_flags "")
        if("${_shader}" MATCHES "^(.+):([A-Za-z_][A-Za-z0-9_]*)$")
            set(_shader "${CMAKE_MATCH_1}")
            set(_entry_flags "-entry" "${CMAKE_MATCH_2}")
            set(_entry_name "${CMAKE_MATCH_2}")
        else()
            set(_entry_name "")
        endif()

        if(IS_ABSOLUTE "${_shader}")
            set(_input_shader "${_shader}")
        else()
            set(_input_shader "${_shader_root}/${_shader}")
        endif()

        # Strip only the trailing ".slang" so multi-dot stage names survive
        # (forward_render.task.slang → forward_render.task.spv).
        get_filename_component(_shader_name "${_input_shader}" NAME)
        string(REGEX REPLACE "\\.slang$" "" _shader_name_we "${_shader_name}")
        if(_entry_name STREQUAL "")
            set(_output_shader "${output_dir}/${_shader_name_we}.spv")
        else()
            set(_output_shader "${output_dir}/${_shader_name_we}.${_entry_name}.spv")
        endif()

        add_custom_command(
            OUTPUT "${_output_shader}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${output_dir}"
            COMMAND "${SLANGC_EXECUTABLE}" "${_input_shader}"
                -target spirv
                -profile spirv_1_6
                -matrix-layout-row-major
                -g0 ${_optimization}
                -I "${_shader_root}"
                ${_extra_include_flags}
                    ${_extra_define_flags}
                    ${_entry_flags}
                    -o "${_output_shader}"
                    # 31000: [[vk::combinedImageSampler]] is HLSL/DXC syntax; Slang 2026.x does not
                    #        recognise it as a named attribute but still emits correct combined-image-
                    #        sampler SPIR-V.  The pairing is intentional — suppress the noise.
                    # 39001: explicit binding overlap is expected and correct for combined image
                    #        samplers where Texture2D and SamplerState share the same binding slot.
                    # 41012: Slang auto-promotes the effective profile to include standard SPIR-V
                    #        extensions (spvImageQuery, spvDerivativeControl, …) from its runtime.
                    #        The upgrade is harmless — suppress the informational diagnostic.
                    -warnings-disable 31000,39001,41012
                DEPENDS
                    "${_input_shader}"
                    ${_support_shaders}
                    ${_extra_depends}
            COMMENT "Compiling Slang shader ${_shader_name}"
            VERBATIM
            COMMAND_EXPAND_LISTS
        )

        list(APPEND _outputs "${_output_shader}")
    endforeach()

    add_custom_target(${target} DEPENDS ${_outputs})
    set(${target}_OUTPUTS "${_outputs}" PARENT_SCOPE)
endfunction()

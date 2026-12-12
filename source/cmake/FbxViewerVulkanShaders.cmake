function(ga_add_viewer_vulkan_shaders shader_root)
    if(CMAKE_VERSION VERSION_LESS 3.19)
        message(FATAL_ERROR "Building Vulkan Viewer shaders requires CMake 3.19 for JSON manifest support.")
    endif()
    set(dxc "${ga_vulkan_sdk}/Bin/dxc.exe")
    set(validator "${ga_vulkan_sdk}/Bin/spirv-val.exe")
    if(NOT EXISTS "${dxc}" OR NOT EXISTS "${validator}")
        message(FATAL_ERROR "The Vulkan SDK must include Bin/dxc.exe and Bin/spirv-val.exe.")
    endif()

    file(GLOB shader_manifests CONFIGURE_DEPENDS "${shader_root}/*.shader")
    if(NOT shader_manifests)
        message(FATAL_ERROR "No .shader manifests found under ${shader_root}")
    endif()
    file(GLOB shader_includes CONFIGURE_DEPENDS "${shader_root}/*.hlsli")
    set(artifact_dir "${CMAKE_CURRENT_BINARY_DIR}/fbxviewer-vulkan-spirv")
    set(spirv_files "")

    foreach(manifest IN LISTS shader_manifests)
        file(READ "${manifest}" shader)
        string(JSON shader_id GET "${shader}" "id")
        string(JSON shader_pass GET "${shader}" "pass")
        if(shader_pass STREQUAL "Compute")
            string(JSON source GET "${shader}" "compute" "file")
            string(JSON entry ERROR_VARIABLE missing_entry GET "${shader}" "compute" "entry")
            if(missing_entry)
                set(entry "Main")
            endif()
            set(output "${artifact_dir}/${shader_id}.cs.spv")
            add_custom_command(OUTPUT "${output}"
                COMMAND ${CMAKE_COMMAND} -E make_directory "${artifact_dir}"
                COMMAND "${dxc}" -spirv -fspv-target-env=vulkan1.1 -T cs_6_0 -E "${entry}"
                    -fvk-b-shift 0 0 -fvk-t-shift 32 0 -fvk-u-shift 160 0
                    -Fo "${output}.tmp" "${shader_root}/${source}"
                COMMAND "${validator}" --target-env vulkan1.1 "${output}.tmp"
                COMMAND ${CMAKE_COMMAND} -E rename "${output}.tmp" "${output}"
                DEPENDS "${manifest}" "${shader_root}/${source}" ${shader_includes} "${dxc}" "${validator}"
                COMMENT "Compiling ${shader_id} compute for Vulkan 1.1"
                VERBATIM)
            list(APPEND spirv_files "${output}")
        else()
            foreach(stage vertex pixel)
                string(JSON source ERROR_VARIABLE missing_stage GET "${shader}" "${stage}" "file")
                if(missing_stage)
                    if(stage STREQUAL "vertex")
                        message(FATAL_ERROR "${manifest}: missing vertex stage")
                    endif()
                    continue()
                endif()
                if(stage STREQUAL "vertex")
                    set(profile vs)
                    set(stage_base 0)
                else()
                    set(profile ps)
                    set(stage_base 256)
                endif()
                string(JSON entry ERROR_VARIABLE missing_entry GET "${shader}" "${stage}" "entry")
                if(missing_entry)
                    set(entry "Main")
                endif()
                math(EXPR textures "${stage_base} + 32")
                math(EXPR samplers "${stage_base} + 160")
                set(output "${artifact_dir}/${shader_id}.${profile}.spv")
                add_custom_command(OUTPUT "${output}"
                    COMMAND ${CMAKE_COMMAND} -E make_directory "${artifact_dir}"
                    COMMAND "${dxc}" -spirv -fspv-target-env=vulkan1.1 -T "${profile}_6_0" -E "${entry}"
                        -fvk-b-shift "${stage_base}" 0 -fvk-t-shift "${textures}" 0 -fvk-s-shift "${samplers}" 0
                        -Fo "${output}.tmp" "${shader_root}/${source}"
                    COMMAND "${validator}" --target-env vulkan1.1 "${output}.tmp"
                    COMMAND ${CMAKE_COMMAND} -E rename "${output}.tmp" "${output}"
                    DEPENDS "${manifest}" "${shader_root}/${source}" ${shader_includes} "${dxc}" "${validator}"
                    COMMENT "Compiling ${shader_id} ${stage} for Vulkan 1.1"
                    VERBATIM)
                list(APPEND spirv_files "${output}")
            endforeach()
        endif()
    endforeach()

    set(viewer_dir "${CMAKE_CURRENT_BINARY_DIR}")
    if(CMAKE_CONFIGURATION_TYPES)
        string(APPEND viewer_dir "/$<CONFIG>")
    endif()
    set(shader_dir "${viewer_dir}/fbxviewer.vulkan")
    add_custom_target(FBXViewerVulkanShaders
        COMMAND ${CMAKE_COMMAND} -E make_directory "${shader_dir}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${shader_manifests} ${spirv_files} "${shader_dir}"
        DEPENDS ${shader_manifests} ${spirv_files}
        VERBATIM)
    add_dependencies(FBXViewer FBXViewerVulkanShaders)
endfunction()

function(ga_add_vulkan_rhi_test_shader output_dir)
    set(source_dir "${CMAKE_CURRENT_SOURCE_DIR}/../tests/assets/vulkan")
    set(dxc "${ga_vulkan_sdk}/Bin/dxc.exe")
    set(validator "${ga_vulkan_sdk}/Bin/spirv-val.exe")
    set(source "${source_dir}/rhi-compute.cs.hlsl")
    set(manifest "${source_dir}/rhi-compute.shader")
    set(spirv "${output_dir}/rhi-compute.cs.spv")
    set(output_manifest "${output_dir}/rhi-compute.shader")
    add_custom_command(OUTPUT "${spirv}" "${output_manifest}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${output_dir}"
        COMMAND "${dxc}" -spirv -fspv-target-env=vulkan1.1 -T cs_6_0 -E Main
            -fvk-b-shift 0 0 -fvk-t-shift 32 0 -fvk-u-shift 160 0
            -Fo "${spirv}.tmp" "${source}"
        COMMAND "${validator}" --target-env vulkan1.1 "${spirv}.tmp"
        COMMAND ${CMAKE_COMMAND} -E rename "${spirv}.tmp" "${spirv}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${manifest}" "${output_manifest}"
        DEPENDS "${source}" "${manifest}" "${dxc}" "${validator}"
        COMMENT "Compiling the Vulkan RHI compute test shader"
        VERBATIM)
    add_custom_target(VulkanRhiTestShaders DEPENDS "${spirv}" "${output_manifest}")
endfunction()

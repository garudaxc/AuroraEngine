# TextureGen has no runtime dependency on the Viewer or shader compilers.
if(WIN32 AND (USE_DX11 OR USE_VULKAN))
    target_sources(engine PRIVATE
        engine/Render/TextureGen/TextureGenerator.cpp)
    set(texture_root "${CMAKE_CURRENT_SOURCE_DIR}/../dev/data/shader/texturegen")
    file(GLOB texture_manifests CONFIGURE_DEPENDS "${texture_root}/*.shader")
    file(GLOB texture_sources CONFIGURE_DEPENDS "${texture_root}/*.hlsl" "${texture_root}/*.hlsli")
    # Config expressions in add_custom_command(OUTPUT) require CMake 3.20.
    set(texture_dir "${CMAKE_CURRENT_BINARY_DIR}/texturegen-assets")
    if(NOT CMAKE_VERSION VERSION_LESS 3.20)
        string(APPEND texture_dir "/$<CONFIG>")
    elseif(CMAKE_BUILD_TYPE)
        string(APPEND texture_dir "/${CMAKE_BUILD_TYPE}")
    endif()
    add_custom_target(TextureGenPublish)
    if(USE_DX11)
        add_custom_command(OUTPUT "${texture_dir}/texturegen.shaderpack"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${texture_dir}"
            COMMAND ShaderPackDX11 "${texture_root}" "${texture_dir}/texturegen.shaderpack"
            DEPENDS ShaderPackDX11 ${texture_manifests} ${texture_sources}
            VERBATIM)
        add_custom_target(TextureGenPublishDX11 DEPENDS "${texture_dir}/texturegen.shaderpack")
        add_dependencies(TextureGenPublish TextureGenPublishDX11)
    endif()
    if(USE_VULKAN)
        set(texture_vk "${texture_dir}/spirv")
        set(texture_spirv "")
        foreach(manifest IN LISTS texture_manifests)
            get_filename_component(id "${manifest}" NAME_WE)
            set(binary "${texture_vk}/${id}.cs.spv")
            add_custom_command(OUTPUT "${binary}" "${texture_vk}/${id}.shader"
                COMMAND ${CMAKE_COMMAND} -E make_directory "${texture_vk}"
                COMMAND "${ga_vulkan_sdk}/Bin/dxc.exe" -spirv -fspv-target-env=vulkan1.1
                    -T cs_6_0 -E Main -fvk-b-shift 0 0 -fvk-t-shift 32 0 -fvk-u-shift 160 0 -fvk-s-shift 192 0
                    -Fo "${binary}.tmp" "${texture_root}/${id}.cs.hlsl"
                COMMAND "${ga_vulkan_sdk}/Bin/spirv-val.exe" --target-env vulkan1.1 "${binary}.tmp"
                COMMAND ${CMAKE_COMMAND} -E rename "${binary}.tmp" "${binary}"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${manifest}" "${texture_vk}/${id}.shader"
                DEPENDS "${manifest}" ${texture_sources} "${ga_vulkan_sdk}/Bin/dxc.exe" "${ga_vulkan_sdk}/Bin/spirv-val.exe"
                VERBATIM)
            list(APPEND texture_spirv "${binary}" "${texture_vk}/${id}.shader")
        endforeach()
        add_custom_command(OUTPUT "${texture_dir}/texturegen.vulkan.shaderpack"
            COMMAND ShaderPackVulkan "${texture_vk}" "${texture_dir}/texturegen.vulkan.shaderpack"
            DEPENDS ShaderPackVulkan ${texture_spirv}
            VERBATIM)
        add_custom_target(TextureGenPublishVulkan DEPENDS "${texture_dir}/texturegen.vulkan.shaderpack")
        add_dependencies(TextureGenPublish TextureGenPublishVulkan)
    endif()
endif()

if(WIN32 AND BUILD_TESTING AND TARGET TextureGenPublish)
    add_executable(TextureGenTest ../tests/TextureGenTest.cpp ../tests/SurfacePlanTests.cpp ../tests/SurfaceGpuTests.cpp sample/FBXViewer/FbxPreviewPlatformWin.cpp)
    target_include_directories(TextureGenTest PRIVATE sample/FBXViewer)
    target_link_libraries(TextureGenTest PRIVATE engine winmm ole32 windowscodecs)
    add_dependencies(TextureGenTest TextureGenPublish ViewerShaderPacks)
    set(recipe_dir "${CMAKE_CURRENT_SOURCE_DIR}/../dev/data/texturegen")
    add_test(NAME TextureGraphCPU COMMAND TextureGenTest cpu "${recipe_dir}")
    set_tests_properties(TextureGraphCPU PROPERTIES LABELS "cpu")
    foreach(backend IN ITEMS dx11 vulkan)
        if((backend STREQUAL "dx11" AND USE_DX11) OR (backend STREQUAL "vulkan" AND USE_VULKAN))
            add_test(NAME TextureGen_${backend} COMMAND TextureGenTest ${backend} "${recipe_dir}"
                "${texture_dir}" "${viewerArtifactDir}" "${CMAKE_CURRENT_BINARY_DIR}/texturegen-results/${backend}")
            set_tests_properties(TextureGen_${backend} PROPERTIES LABELS "gpu" RUN_SERIAL TRUE)
        endif()
    endforeach()
    if(USE_DX11 AND USE_VULKAN)
        set_tests_properties(TextureGen_dx11 TextureGen_vulkan PROPERTIES FIXTURES_SETUP TextureImages)
        add_test(NAME TextureGen_compare COMMAND TextureGenTest compare "${CMAKE_CURRENT_BINARY_DIR}/texturegen-results")
        set_tests_properties(TextureGen_compare PROPERTIES FIXTURES_REQUIRED TextureImages LABELS "gpu")
    endif()
endif()

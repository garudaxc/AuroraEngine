if(WIN32 AND TARGET TextureGenPublish)
    add_executable(ParticleViewer WIN32 sample/ParticleViewer/ParticleViewer.cpp sample/FBXViewer/FbxPreviewPlatformWin.cpp)
    target_compile_options(ParticleViewer PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
    target_link_options(ParticleViewer PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/ENTRY:wmainCRTStartup>)
    target_include_directories(ParticleViewer PRIVATE sample/FBXViewer)
    target_link_libraries(ParticleViewer PRIVATE engine winmm ole32 windowscodecs)
    add_custom_target(ParticleViewerAssets
        DEPENDS ViewerShaderPacks TextureGenPublish
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/../dev/data/texturegen/clouds.json"
            "${viewerArtifactDir}/particle-clouds.json"
        VERBATIM)
    if(USE_DX11)
        add_custom_command(TARGET ParticleViewerAssets POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${texture_dir}/texturegen.shaderpack" "${viewerArtifactDir}" VERBATIM)
    endif()
    if(USE_VULKAN)
        add_custom_command(TARGET ParticleViewerAssets POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${texture_dir}/texturegen.vulkan.shaderpack" "${viewerArtifactDir}" VERBATIM)
    endif()
    add_dependencies(ParticleViewer ParticleViewerAssets)
    set(particle_publish "${CMAKE_CURRENT_BINARY_DIR}/particleviewer-publish")
    if(CMAKE_CONFIGURATION_TYPES)
        string(APPEND particle_publish "/$<CONFIG>")
    endif()
    set(particle_assets "$<TARGET_FILE_DIR:ParticleViewer>/particle-clouds.json")
    if(USE_DX11)
        list(APPEND particle_assets "$<TARGET_FILE_DIR:ParticleViewer>/fbxviewer.shaderpack"
            "$<TARGET_FILE_DIR:ParticleViewer>/texturegen.shaderpack")
    endif()
    if(USE_VULKAN)
        list(APPEND particle_assets "$<TARGET_FILE_DIR:ParticleViewer>/fbxviewer.vulkan.shaderpack"
            "$<TARGET_FILE_DIR:ParticleViewer>/texturegen.vulkan.shaderpack")
    endif()
    add_custom_target(ParticleViewerPublish
        COMMAND ${CMAKE_COMMAND} -E make_directory "${particle_publish}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:ParticleViewer>"
            ${particle_assets} "${particle_publish}"
        DEPENDS ParticleViewer
        VERBATIM)
    if(BUILD_TESTING)
        foreach(backend IN ITEMS dx11 vulkan)
            if((backend STREQUAL "dx11" AND USE_DX11) OR (backend STREQUAL "vulkan" AND USE_VULKAN))
                add_test(NAME ParticleViewer_${backend} COMMAND ParticleViewer --renderer ${backend} --smoke --width 640 --height 360)
                set_tests_properties(ParticleViewer_${backend} PROPERTIES LABELS "gpu" RUN_SERIAL TRUE TIMEOUT 60)
            endif()
        endforeach()
    endif()
endif()

if(WIN32 AND TARGET ViewerShaderPacks)
    add_executable(CharacterSample WIN32
        sample/CharacterSample/CharacterSample.cpp
        sample/CharacterSample/MobilePreview.cpp
        sample/CharacterSample/DemoSession.cpp
        sample/CharacterSample/NightLighting.cpp
        sample/CharacterSample/InspectionSession.cpp
        sample/CharacterSample/CharacterLocomotion.cpp
    )
    target_compile_options(CharacterSample PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
    target_link_options(CharacterSample PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/ENTRY:wmainCRTStartup>)
    target_include_directories(CharacterSample PRIVATE sample/CharacterSample)
    target_link_libraries(CharacterSample PRIVATE engine winmm bcrypt)

    set(character_src_assets "${CMAKE_CURRENT_SOURCE_DIR}/../dev/data/sample/character")
    set(character_runtime_assets "${viewerArtifactDir}/assets")

    set(character_demo_resources
        "${CMAKE_CURRENT_SOURCE_DIR}/../dev/data/texturegen/clouds.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/../dev/data/texturegen/energy.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/../dev/data/texturegen/fire.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/../dev/data/texturegen/lightning.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/../tools/agent/examples/p2_cargo.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/../tools/agent/examples/p4_motion.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/../dev/data/audio/catalog.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/../tools/agent/examples/p2_depot.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/../tools/agent/examples/nordic_terrain.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/../tools/agent/examples/nordic_boulder_field.json")

    add_custom_target(CharacterSampleAssets
        DEPENDS ViewerShaderPacks
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${character_src_assets}" "${character_runtime_assets}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${character_demo_resources} "${character_runtime_assets}/demos/"
        VERBATIM)
    if(TARGET TextureGenPublish)
        add_dependencies(CharacterSampleAssets TextureGenPublish)
        if(USE_DX11)
            add_custom_command(TARGET CharacterSampleAssets POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${texture_dir}/texturegen.shaderpack" "${viewerArtifactDir}" VERBATIM)
        endif()
        if(USE_VULKAN)
            add_custom_command(TARGET CharacterSampleAssets POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${texture_dir}/texturegen.vulkan.shaderpack" "${viewerArtifactDir}" VERBATIM)
        endif()
    endif()
    add_dependencies(CharacterSample CharacterSampleAssets)

    set(character_publish "${CMAKE_CURRENT_BINARY_DIR}/charactersample-publish")
    if(CMAKE_CONFIGURATION_TYPES)
        string(APPEND character_publish "/$<CONFIG>")
    endif()
    set(character_packs "")
    if(USE_DX11)
        list(APPEND character_packs "$<TARGET_FILE_DIR:CharacterSample>/fbxviewer.shaderpack")
        if(TARGET TextureGenPublish)
            list(APPEND character_packs "$<TARGET_FILE_DIR:CharacterSample>/texturegen.shaderpack")
        endif()
    endif()
    if(USE_VULKAN)
        list(APPEND character_packs "$<TARGET_FILE_DIR:CharacterSample>/fbxviewer.vulkan.shaderpack")
        if(TARGET TextureGenPublish)
            list(APPEND character_packs "$<TARGET_FILE_DIR:CharacterSample>/texturegen.vulkan.shaderpack")
        endif()
    endif()

    add_custom_target(CharacterSamplePublish
        COMMAND ${CMAKE_COMMAND} -E make_directory "${character_publish}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:CharacterSample>"
            ${character_packs} "${character_publish}"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${character_src_assets}" "${character_publish}/assets"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${character_demo_resources} "${character_publish}/assets/demos/"
        DEPENDS CharacterSample
        VERBATIM)

    if(BUILD_TESTING)
        foreach(backend IN ITEMS dx11 vulkan)
            if((backend STREQUAL "dx11" AND USE_DX11) OR (backend STREQUAL "vulkan" AND USE_VULKAN))
                add_test(NAME CharacterSample_${backend}
                    COMMAND CharacterSample --renderer ${backend} --smoke --width 640 --height 360)
                set_tests_properties(CharacterSample_${backend} PROPERTIES LABELS "gpu" RUN_SERIAL TRUE TIMEOUT 60)
            endif()
        endforeach()
    endif()
endif()

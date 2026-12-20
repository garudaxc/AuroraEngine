if(WIN32 AND USE_VULKAN AND TARGET ViewerShaderPacks)
    add_library(ga_digitalhuman_core STATIC
        sample/DigitalHuman/DigitalHumanProfile.cpp
        sample/DigitalHuman/DigitalHumanModel.cpp
        sample/DigitalHuman/PortraitCamera.cpp
        sample/DigitalHuman/DigitalHumanRenderer.cpp
        sample/DigitalHuman/DigitalHumanUi.cpp
    )
    target_compile_options(ga_digitalhuman_core PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
    target_include_directories(ga_digitalhuman_core PUBLIC sample/DigitalHuman)
    target_link_libraries(ga_digitalhuman_core PUBLIC engine)

    add_executable(DigitalHumanSample WIN32
        sample/DigitalHuman/DigitalHumanMain.cpp
    )
    target_compile_options(DigitalHumanSample PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
    target_link_options(DigitalHumanSample PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/ENTRY:wmainCRTStartup>)
    target_link_libraries(DigitalHumanSample PRIVATE ga_digitalhuman_core winmm)

    set(dh_src_assets "${CMAKE_CURRENT_SOURCE_DIR}/../dev/data/sample/digitalhuman")
    set(dh_runtime_assets "${viewerArtifactDir}/assets/digitalhuman")

    add_custom_target(DigitalHumanSampleAssets
        DEPENDS ViewerShaderPacks
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${dh_src_assets}" "${dh_runtime_assets}"
        VERBATIM)
    add_dependencies(DigitalHumanSample DigitalHumanSampleAssets)

    set(dh_publish "${CMAKE_CURRENT_BINARY_DIR}/digitalhumansample-publish")
    if(CMAKE_CONFIGURATION_TYPES)
        string(APPEND dh_publish "/$<CONFIG>")
    endif()

    add_custom_target(DigitalHumanPublish
        COMMAND ${CMAKE_COMMAND} -E make_directory "${dh_publish}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:DigitalHumanSample>"
            "$<TARGET_FILE_DIR:DigitalHumanSample>/fbxviewer.vulkan.shaderpack" "${dh_publish}"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${dh_src_assets}" "${dh_publish}/assets/digitalhuman"
        DEPENDS DigitalHumanSample
        VERBATIM)

    if(BUILD_TESTING)
        add_test(NAME DigitalHumanSample_vulkan
            COMMAND DigitalHumanSample --renderer vulkan --smoke --width 640 --height 360)
        set_tests_properties(DigitalHumanSample_vulkan PROPERTIES LABELS "gpu" RUN_SERIAL TRUE TIMEOUT 60)
    endif()
endif()

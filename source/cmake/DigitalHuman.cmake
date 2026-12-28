if(WIN32 AND USE_VULKAN AND TARGET ViewerShaderPacks)
    add_library(ga_digitalhuman_core STATIC
        sample/DigitalHuman/DigitalHumanProfile.cpp
        sample/DigitalHuman/PortraitStudio.cpp
        sample/DigitalHuman/DigitalHumanModel.cpp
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

    # The studio pack is local-only. No model or texture belongs in the build or publish stage.
    add_dependencies(DigitalHumanSample ViewerShaderPacks)

    set(dh_publish "${CMAKE_CURRENT_BINARY_DIR}/digitalhumansample-publish")
    if(CMAKE_CONFIGURATION_TYPES)
        string(APPEND dh_publish "/$<CONFIG>")
    endif()

    add_custom_target(DigitalHumanPublish
        COMMAND ${CMAKE_COMMAND} -E make_directory "${dh_publish}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:DigitalHumanSample>"
            "$<TARGET_FILE_DIR:DigitalHumanSample>/fbxviewer.vulkan.shaderpack" "${dh_publish}"
        DEPENDS DigitalHumanSample
        VERBATIM)

    if(BUILD_TESTING)
        add_test(NAME DigitalHumanSample_vulkan
            COMMAND DigitalHumanSample --renderer vulkan --smoke --width 640 --height 360)
        # Only a missing local default profile returns 77. Broken packs must fail.
        set_tests_properties(DigitalHumanSample_vulkan PROPERTIES
            LABELS "gpu" RUN_SERIAL TRUE SKIP_RETURN_CODE 77 TIMEOUT 180)
    endif()
endif()

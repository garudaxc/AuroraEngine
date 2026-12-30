if(WIN32 AND USE_VULKAN AND TARGET ga_digitalhuman_core)
    target_sources(ga_core_common PRIVATE engine/Render/Characters/HairPass.cpp)
    add_executable(HairSample WIN32
        sample/HairSample/HairMain.cpp
        sample/HairSample/HairMotion.cpp
        sample/HairSample/ShoulderGroom.cpp
    )
    target_compile_options(HairSample PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
    target_link_options(HairSample PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/ENTRY:wmainCRTStartup>)
    target_link_libraries(HairSample PRIVATE ga_digitalhuman_core winmm)
    add_dependencies(HairSample ViewerShaderPacks)

    set(hair_publish "${CMAKE_CURRENT_BINARY_DIR}/hairsample-publish")
    if(CMAKE_CONFIGURATION_TYPES)
        string(APPEND hair_publish "/$<CONFIG>")
    endif()

    # Like DigitalHuman, use the local studio profile without redistributing its assets.
    add_custom_target(HairSamplePublish
        COMMAND ${CMAKE_COMMAND} -E make_directory "${hair_publish}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:HairSample>"
            "$<TARGET_FILE_DIR:HairSample>/fbxviewer.vulkan.shaderpack" "${hair_publish}"
        DEPENDS HairSample
        VERBATIM)

    if(BUILD_TESTING)
        add_test(NAME HairSample_groom COMMAND HairSample --check-groom)
        set_tests_properties(HairSample_groom PROPERTIES LABELS "cpu" TIMEOUT 60)
        add_test(NAME HairSample_vulkan COMMAND HairSample --smoke --width 640 --height 360)
        add_test(NAME HairSample_vulkan_motion COMMAND HairSample --smoke --width 640 --height 360
            --motion whip --warmup 12 --frames 45)
        set_tests_properties(HairSample_vulkan HairSample_vulkan_motion PROPERTIES
            LABELS "gpu" RUN_SERIAL TRUE SKIP_RETURN_CODE 77 TIMEOUT 180)
    endif()
endif()

option(GA_ENABLE_AUDIO "Build procedural audio, streaming and Windows device output" ON)
if(GA_ENABLE_AUDIO)
    add_library(ga_audio STATIC
        engine/Audio/AudioCatalog.cpp
        engine/Audio/AudioPackage.cpp
        engine/Audio/AudioMixer.cpp
        engine/Audio/SceneAudio.cpp
        engine/Audio/AudioAgent.cpp
        engine/Audio/AudioState.cpp
        engine/Audio/AudioStream.cpp
        engine/Audio/AudioBackend.cpp
    )
    target_link_libraries(ga_audio PUBLIC ga_core_common)
    target_compile_definitions(ga_audio PUBLIC GA_ENABLE_AUDIO=1)
    target_link_libraries(engine PUBLIC ga_audio)
    add_executable(AudioProbe tools/AudioProbe.cpp)
    target_link_libraries(AudioProbe PRIVATE ga_audio)
else()
    target_compile_definitions(engine PUBLIC GA_ENABLE_AUDIO=0)
endif()

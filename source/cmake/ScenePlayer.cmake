# A recipe package needs the native scene runtime and the two shader packs.
# There is no dependency on the CharacterSample rig or the Agent control plane.
if(WIN32 AND TARGET ViewerShaderPacks AND TARGET TextureGenPublish)
    add_executable(ScenePlayer WIN32 EXCLUDE_FROM_ALL sample/ScenePlayer/ScenePlayer.cpp)
    target_compile_options(ScenePlayer PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
    target_link_options(ScenePlayer PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/ENTRY:wmainCRTStartup>)
    target_link_libraries(ScenePlayer PRIVATE engine winmm)
    add_dependencies(ScenePlayer ViewerShaderPacks TextureGenPublish)
endif()

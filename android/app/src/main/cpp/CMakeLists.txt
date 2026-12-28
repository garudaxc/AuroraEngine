cmake_minimum_required(VERSION 3.22)
project(gaengine_native LANGUAGES C CXX)

# A debuggable APK permits run-as readback. Keep native optimization independent
# of the CMake configuration selected by the Android Gradle Plugin.
option(GA_ANDROID_PROFILE "Optimize native code for device profiling" OFF)
if(GA_ANDROID_PROFILE)
    add_compile_options(-O2 -DNDEBUG -UJPH_ENABLE_ASSERTS)
endif()

include(../../../../../source/cmake/AndroidEngine.cmake)

add_library(gaengine_native SHARED native_bridge.cpp)
target_compile_features(gaengine_native PRIVATE cxx_std_17)
if(GA_ANDROID_SAMPLE STREQUAL "CharacterSample")
    target_sources(gaengine_native PRIVATE AndroidCharacterApp.cpp)
    target_link_libraries(gaengine_native PRIVATE ga_character_core)
else()
    target_sources(gaengine_native PRIVATE AndroidFbxViewerApp.cpp)
    target_link_libraries(gaengine_native PRIVATE ga_fbxviewer_core)
endif()
target_link_libraries(gaengine_native PRIVATE gaengine_core android ${android-vulkan-lib} ${android-log-lib})

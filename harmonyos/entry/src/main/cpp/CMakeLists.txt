cmake_minimum_required(VERSION 3.19)
project(GaFbxViewerHarmony LANGUAGES C CXX)

include(../../../../../source/cmake/HarmonyEngine.cmake)

add_library(ga_fbxviewer SHARED ViewerBridge.cpp)
target_link_libraries(ga_fbxviewer PRIVATE ga_fbxviewer_core ace_napi.z)
target_link_options(ga_fbxviewer PRIVATE "LINKER:--no-undefined")

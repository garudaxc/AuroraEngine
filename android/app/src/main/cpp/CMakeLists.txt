cmake_minimum_required(VERSION 3.22)
project(gaengine_native LANGUAGES CXX)

add_library(gaengine_native SHARED native_bridge.cpp)

target_compile_features(gaengine_native PRIVATE cxx_std_17)

find_library(log-lib log)
target_link_libraries(gaengine_native android EGL GLESv3 ${log-lib})

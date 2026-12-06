cmake_minimum_required(VERSION 3.15)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(PROJ_NAME AuroraEngine)

project(${PROJ_NAME})

message("CMAKE_HOST_WIN32 " ${CMAKE_HOST_WIN32})
message("project name " ${CMAKE_PROJECT_NAME})
message("project binary dir " ${PROJECT_BINARY_DIR})
message("use vulkan " ${USE_VULKAN})
message("use DX11 " ${USE_DX11})


macro(source_group_by_dir source_files)
    if(MSVC)
        set(sgbd_cur_dir ${CMAKE_CURRENT_SOURCE_DIR})
		
        foreach(sgbd_file ${${source_files}})
            string(REGEX REPLACE ${sgbd_cur_dir}/\(.*\) \\1 sgbd_fpath ${sgbd_file})
            string(REGEX REPLACE "\(.*\)/.*" \\1 sgbd_group_name ${sgbd_fpath})
            string(COMPARE EQUAL ${sgbd_fpath} ${sgbd_group_name} sgbd_nogroup)
            string(REPLACE "/" "\\" sgbd_group_name ${sgbd_group_name})
            if(sgbd_nogroup)
                set(sgbd_group_name "\\")
            endif(sgbd_nogroup)
            source_group(${sgbd_group_name} FILES ${sgbd_file})
        endforeach(sgbd_file)
    endif(MSVC)
endmacro(source_group_by_dir)


message("project binary dir " ${PROJECT_BINARY_DIR})
message("CMAKE_CURRENT_SOURCE_DIR " ${CMAKE_CURRENT_SOURCE_DIR})

include_directories(engine)
include_directories(ThirdParty)
include_directories(ThirdParty/TinyXml)
include_directories(ThirdParty/dxTools)
include_directories(ThirdParty/imgui)
include_directories(ThirdParty/tinygltf)

aux_source_directory(engine/Core srcs)
aux_source_directory(engine/System srcs)
aux_source_directory(engine/Math srcs)
aux_source_directory(engine/Render srcs)
aux_source_directory(engine/Resource srcs)
aux_source_directory(engine/Scene srcs)
aux_source_directory(engine/Animation srcs)
aux_source_directory(engine/Shader srcs)
aux_source_directory(engine/Shader/ShaderSystem srcs)
aux_source_directory(engine/Shader/framework srcs)
aux_source_directory(ThirdParty/TinyXml srcs)
aux_source_directory(ThirdParty/zip srcs)
aux_source_directory(ThirdParty/stb srcs)
aux_source_directory(ThirdParty/dxTools srcs)
aux_source_directory(ThirdParty/imgui srcs)


file(GLOB_RECURSE H_FILES "engine/*.h" "ThirdParty/TinyXml/*.h" "ThirdParty/zip/*.h" "ThirdParty/stb/*.h" "ThirdParty/dxTools/*.h" "ThirdParty/imgui/*.h" "ThirdParty/tinygltf/*.h")
file(GLOB SHADER_FILES "../dev/data/shader/*.shader")


if(WIN32)
	message("WIN32 " ${WIN32})
	
    include_directories(platform/windows)
	file(GLOB PLATFORM_H_FILES "platform/windows/*.h" "engine/OpenGL/*.h")
	
	aux_source_directory(ThirdParty/imgui/win srcs)
	aux_source_directory(platform/windows srcs)
	
		# # # # include_directories(../code/win)
		# # # # aux_source_directory(../code/win srcs)
		# # # # link_directories(../libs/win32)
endif(WIN32)

if(USE_DX11)
	add_definitions(-DUSE_DX11=1)
	aux_source_directory(ThirdParty/imgui/dx11 srcs)
	aux_source_directory(engine/DX11 srcs)
endif(USE_DX11)


if(USE_VULKAN)
	if(NOT DEFINED ENV{VULKAN_SDK})
		message(FATAL_ERROR "not defined environment variable:VULKAN_SDK") 
	else()
		message("found vulkan sdk path " $ENV{VULKAN_SDK})
	endif()
	
	add_definitions(-DVK_USE_PLATFORM_WIN32_KHR -DVULKAN_HPP_NO_EXCEPTIONS)

	include_directories($ENV{VULKAN_SDK}/Include)
	link_directories($ENV{VULKAN_SDK}/Lib)

	aux_source_directory(ThirdParty/imgui/vulkan srcs)
	aux_source_directory(engine/vulkan srcs)
endif(USE_VULKAN)


aux_source_directory(engine/OpenGL srcs)

add_definitions(-D_CRT_SECURE_NO_WARNINGS)
if(MSVC)
	add_compile_options(/source-charset:utf-8)
endif()

if(WIN32 AND CMAKE_C_COMPILER_ID STREQUAL "MSVC" AND CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
	# Replace MSVC's default speed optimization in Release builds.
	foreach(language C CXX)
		string(REGEX REPLACE "(^|[ \t])[-/]O2([ \t]|$)" "\\1/O1\\2"
			CMAKE_${language}_FLAGS_RELEASE "${CMAKE_${language}_FLAGS_RELEASE}")
	endforeach()
	set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()

#########

source_group_by_dir(srcs)
source_group_by_dir(H_FILES)
source_group_by_dir(PLATFORM_H_FILES)
source_group_by_dir(SHADER_FILES)

# target_link_libraries(engine winmm.lib)
# set_target_properties(engine PROPERTIES RUNTIME_OUTPUT_DIRECTORY_DEBUG ${CMAKE_CURRENT_SOURCE_DIR}/../Binaries)
# set_target_properties(engine PROPERTIES PDB_OUTPUT_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/../Binaries)
# set_target_properties(engine PROPERTIES VS_DEBUGGER_WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/../Binaries)

add_library(engine STATIC ${srcs} ${H_FILES} ${SHADER_FILES} ${PLATFORM_H_FILES}
	ThirdParty/ImGuizmo/ImGuizmo.cpp)
target_compile_features(engine PUBLIC cxx_std_17)
if(WIN32)
	target_compile_definitions(engine PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX)
	target_link_libraries(engine PRIVATE advapi32)
endif()

######

function(DefineAProject projectName projsrc)	
	
	add_executable(${ARGV0} WIN32 ${ARGV1})
	target_link_libraries(${ARGV0} winmm.lib engine)
	set_target_properties(${ARGV0} PROPERTIES VS_DEBUGGER_WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/../Binaries)
endfunction()


DefineAProject(SampleDX11 sample/prelighting/SampleDX11.cpp)
DefineAProject(OpenGLTest sample/OpenGLTest/NewOpenGLTest.cpp)

if(WIN32 AND USE_DX11)
	add_library(ufbx STATIC ThirdParty/ufbx/ufbx.c)
	target_include_directories(ufbx PUBLIC ThirdParty/ufbx)
	set(fbxViewerModelSources
		tools/FBXViewer/FbxAnimation.cpp
		tools/FBXViewer/FbxScene.cpp
		tools/FBXViewer/FbxPreviewView.cpp
		tools/FBXViewer/FbxPreviewSession.cpp)
	add_executable(FBXViewer
		tools/FBXViewer/FBXViewer.cpp
		${fbxViewerModelSources}
		tools/FBXViewer/FbxPreview.cpp)
	target_compile_features(FBXViewer PRIVATE cxx_std_17)
	target_compile_options(FBXViewer PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
	set(fbxShaderRoot "${CMAKE_CURRENT_SOURCE_DIR}/../dev/data/shader/dx11")
	target_compile_definitions(FBXViewer PRIVATE "GA_FBX_SHADER_ROOT=L\"${fbxShaderRoot}\"")
	target_link_libraries(FBXViewer PRIVATE engine ufbx winmm ole32 shell32 windowscodecs)
	add_executable(ShaderPackDX11 tools/ShaderPackDX11.cpp)
	target_compile_options(ShaderPackDX11 PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
	target_link_libraries(ShaderPackDX11 PRIVATE engine dxguid)
	add_custom_target(FBXViewerPublish
		COMMAND ShaderPackDX11 "${fbxShaderRoot}" "$<TARGET_FILE_DIR:FBXViewer>/fbxviewer.shaderpack"
		DEPENDS FBXViewer ShaderPackDX11
		COMMENT "Publishing FBXViewer DX11 shaders"
		VERBATIM)
	add_executable(FBXViewerSwitchTest tools/FBXViewer/FbxPreviewSwitchTest.cpp ${fbxViewerModelSources})
	target_compile_options(FBXViewerSwitchTest PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
	target_link_libraries(FBXViewerSwitchTest PRIVATE engine ufbx winmm)
endif()

add_executable(ShaderSystemTest ${CMAKE_CURRENT_SOURCE_DIR}/sample/ShaderSystemTest/ShaderSystemTest.cpp)
target_link_libraries(ShaderSystemTest winmm.lib engine)
target_compile_features(ShaderSystemTest PUBLIC cxx_std_17)

# CMake VS generator sets LinkLibraryDependencies=false; MSBuild may skip relinking EXEs
# when only engine.lib changes. Import overrides (see cmake/MSBuildLinkLibraryDependencies.props).
if(MSVC)
	set(_ga_msvc_link_deps_props "${CMAKE_CURRENT_SOURCE_DIR}/cmake/MSBuildLinkLibraryDependencies.props")
	if(EXISTS "${_ga_msvc_link_deps_props}")
		set_property(TARGET OpenGLTest SampleDX11 ShaderSystemTest PROPERTY VS_PROJECT_IMPORT "${_ga_msvc_link_deps_props}")
		if(TARGET FBXViewer)
			set_property(TARGET FBXViewer FBXViewerSwitchTest ShaderPackDX11 PROPERTY VS_PROJECT_IMPORT "${_ga_msvc_link_deps_props}")
		endif()
	endif()
endif()

# DefineAProject(SampleVulkan sample/vulkan/SampleVulkan.cpp)





# set(PROJECT_BINARY_DIR ../Intermediate)

# message("CMAKE_CURRENT_SOURCE_DIR " ${CMAKE_CURRENT_SOURCE_DIR})

# set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
# set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
# set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# set(LIBRARY_OUTPUT_PATH ../Build/Libs) 
# set(EXECUTABLE_OUTPUT_PATH ../Binaries)

#set_target_properties(${PROJ_NAME} PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/../Binaries)
# set_target_properties(${PROJ_NAME} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/../Binaries/win)
# set_target_properties(${PROJ_NAME} PROPERTIES PDB_OUTPUT_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/../Binaries/win)

# set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_CURRENT_SOURCE_DIR}/../Binaries/win)
# set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG ${CMAKE_CURRENT_SOURCE_DIR}/../Binaries/win)




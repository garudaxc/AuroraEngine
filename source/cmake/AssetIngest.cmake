# Offline scanned asset ingestion tool (AssetIngest) and CPU unit tests.
# Third-party meshoptimizer and bc7enc_rdo are strictly isolated to offline targets
# and MUST NOT be linked into the runtime engine.lib.

set(GA_MESHOPTIMIZER_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/meshoptimizer/allocator.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/meshoptimizer/indexanalyzer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/meshoptimizer/indexgenerator.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/meshoptimizer/overdrawoptimizer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/meshoptimizer/simplifier.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/meshoptimizer/vcacheoptimizer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/meshoptimizer/vfetchoptimizer.cpp
)
add_library(ga_meshoptimizer STATIC ${GA_MESHOPTIMIZER_SOURCES})
target_include_directories(ga_meshoptimizer PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/meshoptimizer)
target_compile_features(ga_meshoptimizer PUBLIC cxx_std_17)
if(MSVC)
    target_compile_options(ga_meshoptimizer PRIVATE /W0)
endif()

set(GA_BC7ENC_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/bc7enc_rdo/bc7enc.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/bc7enc_rdo/rgbcx.cpp
)
add_library(ga_bc7enc STATIC ${GA_BC7ENC_SOURCES})
target_include_directories(ga_bc7enc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/ThirdParty/bc7enc_rdo)
target_compile_features(ga_bc7enc PUBLIC cxx_std_17)
if(MSVC)
    target_compile_options(ga_bc7enc PRIVATE /W0)
endif()

set(GA_ASSET_INGEST_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/AssetIngest/TextureCompressor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/AssetIngest/GeometryProcessor.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/AssetIngest/PreviewRenderer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/AssetIngest/SourceLoader.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/AssetIngest/AssetIngestPipeline.cpp
)
source_group_by_dir(GA_ASSET_INGEST_SOURCES)
add_library(ga_asset_ingest STATIC ${GA_ASSET_INGEST_SOURCES})
target_include_directories(ga_asset_ingest PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/tools/AssetIngest)
target_compile_options(ga_asset_ingest PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
target_link_libraries(ga_asset_ingest PUBLIC engine ufbx ga_meshoptimizer ga_bc7enc)

add_executable(AssetIngest
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/AssetIngest/main.cpp
)
target_compile_options(AssetIngest PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
target_link_libraries(AssetIngest PRIVATE ga_asset_ingest)

add_executable(AssetIngestTests
    ${CMAKE_CURRENT_SOURCE_DIR}/../tests/AssetIngestTests.cpp
)
target_compile_options(AssetIngestTests PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/W4>)
target_compile_definitions(AssetIngestTests PRIVATE
    "GA_TEST_ASSETS_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/../tests/assets\""
    "GA_DIGITALHUMAN_ASSETS_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/../dev/data/sample/digitalhuman\"")
target_link_libraries(AssetIngestTests PRIVATE ga_asset_ingest)

add_test(NAME AssetIngestTests COMMAND AssetIngestTests)
set_tests_properties(AssetIngestTests PROPERTIES LABELS "cpu")

cmake_minimum_required(VERSION 3.16)
project(mocida_napi LANGUAGES C)
if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Compile the shared desktop host and recipes, without SDL or Rust.
set(NODE_INCLUDE_DIR "" CACHE PATH "Directory containing node_api.h")
if(NOT EXISTS "${NODE_INCLUDE_DIR}/node_api.h")
    message(FATAL_ERROR "Set NODE_INCLUDE_DIR to your Node SDK include/node directory")
endif()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../mocida/src/native" desktop-native)
add_library(mocida_napi MODULE native/appearance.c native/window.c)
target_link_libraries(mocida_napi PRIVATE mocida_native)
target_compile_features(mocida_napi PRIVATE c_std_11)
target_compile_definitions(mocida_napi PRIVATE NAPI_VERSION=8)
target_include_directories(mocida_napi PRIVATE "${NODE_INCLUDE_DIR}"
    "${CMAKE_CURRENT_LIST_DIR}/../mocida/src/headers")
set_target_properties(mocida_napi PROPERTIES
    PREFIX ""
    SUFFIX ".node"
    LIBRARY_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/native>"
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_BINARY_DIR}/native>")
if(WIN32)
    set(NODE_IMPORT_LIBRARY "" CACHE FILEPATH "Matching Node SDK node.lib")
    if(NOT EXISTS "${NODE_IMPORT_LIBRARY}")
        message(FATAL_ERROR "Set NODE_IMPORT_LIBRARY to node.lib for your Node architecture")
    endif()
    target_link_libraries(mocida_napi PRIVATE "${NODE_IMPORT_LIBRARY}")
elseif(APPLE)
    # Node supplies the ABI symbols when it loads this module.
    target_link_options(mocida_napi PRIVATE "-undefined" "dynamic_lookup")
endif()

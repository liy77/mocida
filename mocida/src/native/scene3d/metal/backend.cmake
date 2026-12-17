if(NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    message(FATAL_ERROR "MOCIDA_NATIVE_METAL requires macOS, Xcode and the Metal toolchain")
endif()
if(CMAKE_OSX_DEPLOYMENT_TARGET AND CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS "10.13")
    message(FATAL_ERROR "MOCIDA_NATIVE_METAL requires macOS 10.13 or newer")
endif()
enable_language(OBJCXX)
find_library(MOCIDA_METAL_FRAMEWORK Metal)
find_library(MOCIDA_FOUNDATION_FRAMEWORK Foundation)
find_library(MOCIDA_QUARTZCORE_FRAMEWORK QuartzCore)
find_program(MOCIDA_XCRUN xcrun)
if(NOT MOCIDA_METAL_FRAMEWORK OR NOT MOCIDA_FOUNDATION_FRAMEWORK OR
   NOT MOCIDA_QUARTZCORE_FRAMEWORK OR NOT MOCIDA_XCRUN)
    message(FATAL_ERROR "Select Xcode with the macOS SDK, Metal, QuartzCore and Foundation")
endif()
foreach(tool IN ITEMS metal metallib)
    execute_process(COMMAND "${MOCIDA_XCRUN}" -sdk macosx --find ${tool}
                    RESULT_VARIABLE missing_tool OUTPUT_QUIET ERROR_QUIET TIMEOUT 15)
    if(NOT missing_tool STREQUAL "0")
        message(FATAL_ERROR "Cannot find ${tool}. Select Xcode with the Metal toolchain installed.")
    endif()
endforeach()

# Compile even on CI hosts without a GPU. The static library embeds the
# binary, so applications need neither a bundle nor a runtime shader path.
set(msl_dir "${CMAKE_CURRENT_LIST_DIR}")
set(msl_out "${CMAKE_CURRENT_BINARY_DIR}/mesh_metal")
set(msl_target)
if(CMAKE_OSX_DEPLOYMENT_TARGET)
    set(msl_target "-mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET}")
endif()
add_custom_command(OUTPUT "${msl_out}.inc"
    BYPRODUCTS "${msl_out}.air" "${msl_out}.metallib"
    COMMAND "${MOCIDA_XCRUN}" -sdk macosx metal ${msl_target} -c "${msl_dir}/mesh.metal" -o "${msl_out}.air"
    COMMAND "${MOCIDA_XCRUN}" -sdk macosx metallib "${msl_out}.air" -o "${msl_out}.metallib"
    COMMAND "${CMAKE_COMMAND}" "-DINPUT=${msl_out}.metallib" "-DOUTPUT=${msl_out}.inc"
            -P "${msl_dir}/embed.cmake"
    DEPENDS "${msl_dir}/mesh.metal" "${msl_dir}/embed.cmake" "${msl_dir}/backend.cmake"
    VERBATIM)
target_sources(mocida_native_scene3d PRIVATE metal/renderer.mm "${msl_out}.inc")
set_source_files_properties(metal/renderer.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
set_target_properties(mocida_native_scene3d PROPERTIES OBJCXX_STANDARD 17 OBJCXX_STANDARD_REQUIRED YES)
target_compile_definitions(mocida_native_scene3d PRIVATE MOCIDA_HAS_METAL=1)
target_link_libraries(mocida_native_scene3d PRIVATE "${MOCIDA_METAL_FRAMEWORK}"
    "${MOCIDA_FOUNDATION_FRAMEWORK}" "${MOCIDA_QUARTZCORE_FRAMEWORK}")

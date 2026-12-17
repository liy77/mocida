# Only this probe supplies an AppKit window. The renderer takes the caller's
# QuartzCore layer and doesn't link AppKit itself.
find_library(MOCIDA_SCENE3D_APPKIT_FRAMEWORK AppKit)
if(NOT MOCIDA_SCENE3D_APPKIT_FRAMEWORK)
    message(FATAL_ERROR "Metal presentation tests need AppKit from the macOS SDK")
endif()
add_executable(test_native_scene3d_metal_present metal/presentation_probe.mm)
target_link_libraries(test_native_scene3d_metal_present PRIVATE mocida_native_scene3d
    "${MOCIDA_SCENE3D_APPKIT_FRAMEWORK}")
target_compile_options(test_native_scene3d_metal_present PRIVATE -fobjc-arc)
set_target_properties(test_native_scene3d_metal_present PROPERTIES
    OBJCXX_STANDARD 17 OBJCXX_STANDARD_REQUIRED YES)
add_test(NAME scene3d-metal-present COMMAND test_native_scene3d_metal_present)
set_tests_properties(scene3d-metal-present PROPERTIES SKIP_RETURN_CODE 77)

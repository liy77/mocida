cmake_minimum_required(VERSION 3.16)
if(CMAKE_HOST_APPLE)
    project(mocida_native C OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 17)
else()
    project(mocida_native C)
endif()
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Small desktop-only library: no SDL checkout, renderer or Rust dependency.
include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/native.cmake")
# Only a desktop Windows target needs the C++ WIC and Direct2D adapters.
# Decide after project() has identified the target, not from the build host.
if(WIN32 AND MOCIDA_NATIVE_UI AND NOT CMAKE_SYSTEM_NAME STREQUAL "WindowsStore")
    enable_language(CXX)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
endif()
# The theme token facade is pure C and required by WindowConfig defaults
# in the SDL-free Rust launcher. Keep it in the same standalone archive.
add_library(mocida_native STATIC ../uikit/theme.c)
mocida_add_native_ui(mocida_native "${CMAKE_CURRENT_SOURCE_DIR}")

# The experimental Canvas proof is deliberately not part of mocida.dll.
if(WIN32 AND MOCIDA_NATIVE_UI AND NOT CMAKE_SYSTEM_NAME STREQUAL "WindowsStore")
    target_sources(mocida_native PRIVATE canvas/win32.cpp)
    set_source_files_properties(canvas/win32.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    target_link_libraries(mocida_native PRIVATE d2d1 dwrite)
endif()

option(MOCIDA_BUILD_TESTS "Build native control tests" OFF)
if(MOCIDA_BUILD_TESTS)
    enable_testing()
    if(WIN32 AND MOCIDA_NATIVE_UI AND NOT CMAKE_SYSTEM_NAME STREQUAL "WindowsStore")
        add_executable(native_win32_appearance ../../tests/native_win32_appearance.c)
        target_link_libraries(native_win32_appearance PRIVATE mocida_native oleacc oleaut32 uuid user32 gdi32)
        add_test(NAME native-win32-appearance COMMAND ${CMAKE_COMMAND} -E env
            --unset=MOCIDA_UI_APPEARANCE $<TARGET_FILE:native_win32_appearance>)
        add_test(NAME native-win32-system-appearance COMMAND ${CMAKE_COMMAND} -E env
            MOCIDA_UI_APPEARANCE=system $<TARGET_FILE:native_win32_appearance>)
        set_tests_properties(native-win32-appearance native-win32-system-appearance PROPERTIES TIMEOUT 20)
        add_executable(native_win32_scroll_tabs ../../tests/native_win32_scroll_tabs.c)
        target_link_libraries(native_win32_scroll_tabs PRIVATE mocida_native comctl32 user32)
        add_test(NAME native-win32-scroll-tabs COMMAND native_win32_scroll_tabs)
        set_tests_properties(native-win32-scroll-tabs PROPERTIES TIMEOUT 20)
        add_executable(native_win32_segmented ../../tests/native_win32_segmented.c)
        target_link_libraries(native_win32_segmented PRIVATE mocida_native oleacc oleaut32 uuid user32)
        add_test(NAME native-win32-segmented COMMAND native_win32_segmented)
        set_tests_properties(native-win32-segmented PROPERTIES TIMEOUT 20)
        add_executable(native_win32_images ../../tests/native_win32_images.c)
        target_link_libraries(native_win32_images PRIVATE mocida_native gdi32 user32)
        add_test(NAME native-win32-images COMMAND native_win32_images
            "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/fixtures/native-rgba.png")
        set_tests_properties(native-win32-images PROPERTIES TIMEOUT 30)
        add_executable(native_win32_canvas ../../tests/native_win32_canvas.c)
        target_link_libraries(native_win32_canvas PRIVATE mocida_native gdi32 user32)
        add_test(NAME native-win32-canvas COMMAND native_win32_canvas)
        set_tests_properties(native-win32-canvas PROPERTIES TIMEOUT 30)
    endif()
    add_executable(test_native_ui ../../tests/test_native_ui.c)
    target_link_libraries(test_native_ui PRIVATE mocida_native)
    add_test(NAME native-ui COMMAND test_native_ui)
    set_tests_properties(native-ui PROPERTIES TIMEOUT 30)
    add_executable(test_native_assets ../../tests/test_native_assets.c)
    target_link_libraries(test_native_assets PRIVATE mocida_native)
    add_test(NAME native-assets COMMAND test_native_assets
        "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/fixtures/native-rgba.png"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/fixtures/native-rgb.jpg"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../tests/fixtures/native-not-image.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../../mui/examples/assets/native-studio/Orbitron-Medium.ttf")
    set_tests_properties(native-assets PROPERTIES TIMEOUT 30)
    # Run the same light/dark contrast and backdrop checks without SDL.
    add_executable(test_appearance ../../tests/test_appearance.c)
    target_link_libraries(test_appearance PRIVATE mocida_native)
    if(NOT WIN32)
        target_link_libraries(test_appearance PRIVATE m)
    endif()
    add_test(NAME appearance COMMAND test_appearance)
    set_tests_properties(appearance PROPERTIES TIMEOUT 10)
    add_executable(test_material ../../tests/test_material.c)
    target_link_libraries(test_material PRIVATE mocida_native)
    add_test(NAME material COMMAND test_material)
endif()

# Keep the archive pristine and isolate changes in the build tree.
set(_sdl_archive "${CMAKE_CURRENT_LIST_DIR}/SDL3-3.4.22.tar.gz")
set(_sdl_source "${CMAKE_CURRENT_BINARY_DIR}/SDL3-3.4.22")
file(SHA256 "${_sdl_archive}" _sdl_sha)
if(NOT _sdl_sha STREQUAL "60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427")
    message(FATAL_ERROR "Invalid SDL3-3.4.22.tar.gz checksum")
endif()
if(NOT EXISTS "${_sdl_source}/.mocida-extracted")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E tar xzf "${_sdl_archive}"
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}" RESULT_VARIABLE _sdl_unpack)
    if(NOT _sdl_unpack EQUAL 0)
        message(FATAL_ERROR "Cannot extract SDL3 sources")
    endif()
    file(WRITE "${_sdl_source}/.mocida-extracted" "${_sdl_sha}")
endif()
# The editor's D3D12 renderer supplies depth and PBR callbacks. Keep its
# pipeline states and compiled shaders together. SDL 3.4 splits the old
# single texture address mode into U/V. Mocida uses identical wrap modes.
set(_renderer src/render/direct3d12)
set(_legacy "${CMAKE_CURRENT_SOURCE_DIR}/SDL")
configure_file("${_legacy}/include/SDL3/SDL_mocida_depth.h"
               "${_sdl_source}/include/SDL3/SDL_mocida_depth.h" COPYONLY)
file(GLOB _shader_files "${_legacy}/${_renderer}/*.h" "${_legacy}/${_renderer}/SDL_shaders_d3d12.c")
foreach(_file IN LISTS _shader_files)
    get_filename_component(_name "${_file}" NAME)
    configure_file("${_file}" "${_sdl_source}/${_renderer}/${_name}" COPYONLY)
endforeach()
set(_renderer_c "${_legacy}/${_renderer}/SDL_render_d3d12.c")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_renderer_c}")
file(READ "${_renderer_c}" _code)
string(REPLACE "cmd->data.draw.texture_address_mode" "cmd->data.draw.texture_address_mode_u" _code "${_code}")
string(REPLACE "command.data.draw.texture_address_mode ="
    "command.data.draw.texture_address_mode_u = command.data.draw.texture_address_mode_v =" _code "${_code}")
file(CONFIGURE OUTPUT "${_sdl_source}/${_renderer}/SDL_render_d3d12.c"
    CONTENT "/* Mocida D3D12 adaptation for SDL 3.4 */\n${_code}" @ONLY NEWLINE_STYLE LF)
# SDL only compiles its Switch 2 HID driver if HAVE_LIBUSB is true.
# Use the import library of the replaceable x64 DLL, not the static archive.
if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8 AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|ARM64|arm64)$")
    set(_usb "${CMAKE_CURRENT_LIST_DIR}/libusb")
    set(LibUSB_LIBRARY "${_usb}/VS2022/MS64/dll/libusb-1.0.lib" CACHE FILEPATH "libusb import lib" FORCE)
    set(LibUSB_INCLUDE_PATH "${_usb}/include" CACHE PATH "libusb headers" FORCE)
    set(SDL_HIDAPI_LIBUSB ON CACHE BOOL "Build Switch 2 USB support" FORCE)
    set(SDL_HIDAPI_LIBUSB_SHARED OFF CACHE BOOL "Link to the libusb DLL import library" FORCE)
    set(_usb_dll "${_usb}/VS2022/MS64/dll/libusb-1.0.dll")
    configure_file("${_usb_dll}" "${CMAKE_CURRENT_BINARY_DIR}/libusb-1.0.dll" COPYONLY)
    configure_file("${_usb}/COPYING" "${CMAKE_CURRENT_BINARY_DIR}/libusb-COPYING.txt" COPYONLY)
    configure_file("${_usb_dll}" "${CMAKE_CURRENT_BINARY_DIR}/SDL/libusb-1.0.dll" COPYONLY)
endif()
add_subdirectory("${_sdl_source}" "${CMAKE_CURRENT_BINARY_DIR}/SDL")

# No dependency on xxd or Python. Write byte literals, not a C string:
# embedded zeroes are data and the length must match the metallib exactly.
file(READ "${INPUT}" binary HEX)
if(binary STREQUAL "")
    message(FATAL_ERROR "Empty Metal shader library: ${INPUT}")
endif()
string(REGEX REPLACE "([0-9a-fA-F][0-9a-fA-F])" "0x\\1," bytes "${binary}")
file(WRITE "${OUTPUT}" "${bytes}\n")

# Check that every symbol exported through the libtiff linker map has a
# signature pin in test_api_signatures.cpp.
#
# Usage: cmake -DMAP=<map-file> -DPINS=<pin-file> -P check_api_pins.cmake
#
# The map lists one symbol per line ("    TIFFOpen;").  A symbol counts as
# pinned when the pin file binds its address ("= &TIFFOpen;", possibly
# wrapped onto a following line) on a line that is not commented out with
# "//".  Fails, listing the symbols, if any are missing.
#
# This is the CMake port of check_api_pins.sh (used by the Autotools test
# suite, which always has a POSIX shell); CTest uses this version so that
# the check does not require a shell, sed or grep on the host.

foreach(arg MAP PINS)
    if(NOT DEFINED ${arg})
        message(FATAL_ERROR
                "usage: cmake -DMAP=<map-file> -DPINS=<pin-file> -P "
                "check_api_pins.cmake")
    endif()
    if(NOT EXISTS "${${arg}}")
        message(FATAL_ERROR "cannot read ${${arg}}")
    endif()
endforeach()

file(READ "${MAP}" map_text)
file(READ "${PINS}" pin_text)
string(REGEX REPLACE "\r\n?" "\n" map_text "${map_text}")
string(REGEX REPLACE "\r\n?" "\n" pin_text "${pin_text}")

# The pin source without whole-line // comments, with a leading newline so
# that a pin at the start of the file still has a non-identifier character
# in front of the "&".
string(REGEX REPLACE "\n[ \t]*//[^\n]*" "\n" pin_code "\n${pin_text}")

# Collect the exported symbols: lines containing only "<symbol>;".  The
# text is split on newlines by hand because the lines contain semicolons,
# which CMake lists cannot carry.
set(symbols "")
set(remaining "${map_text}")
while(NOT remaining STREQUAL "")
    string(FIND "${remaining}" "\n" newline_pos)
    if(newline_pos EQUAL -1)
        set(line "${remaining}")
        set(remaining "")
    else()
        string(SUBSTRING "${remaining}" 0 ${newline_pos} line)
        math(EXPR tail_start "${newline_pos} + 1")
        string(SUBSTRING "${remaining}" ${tail_start} -1 remaining)
    endif()
    if(line MATCHES "^[ \t]*([A-Za-z_][A-Za-z0-9_]*);[ \t]*$")
        list(APPEND symbols "${CMAKE_MATCH_1}")
    endif()
endwhile()

list(LENGTH symbols total)
if(total EQUAL 0)
    message(FATAL_ERROR "no symbols found in ${MAP}")
endif()

set(missing "")
foreach(sym IN LISTS symbols)
    if(NOT pin_code MATCHES "[^A-Za-z0-9_]&${sym};")
        list(APPEND missing "${sym}")
    endif()
endforeach()

if(NOT missing STREQUAL "")
    set(report "Symbols in ${MAP} without a signature pin in ${PINS}:")
    foreach(sym IN LISTS missing)
        string(APPEND report "\n    ${sym}")
    endforeach()
    message(FATAL_ERROR "${report}")
endif()

message(STATUS "All ${total} symbols in ${MAP} have signature pins.")

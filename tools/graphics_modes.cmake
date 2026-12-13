# SPDX-License-Identifier: GPL-3.0-or-later
# Both the runtime and the standalone Steam Deck launcher use these tables.
cmake_minimum_required(VERSION 3.20)
set(modes_file "${CMAKE_CURRENT_LIST_DIR}/graphics_modes.json")
file(READ "${modes_file}" modes)
set(header "#pragma once\n#include <string>\nnamespace graphics_modes {\n")
foreach(mode lighting shadows gi anisotropy)
    foreach(field labels values)
        if(mode STREQUAL "anisotropy" AND field STREQUAL "values")
            continue()
        endif()
        string(JSON items GET "${modes}" "${mode}" "${field}")
        string(REGEX REPLACE "^\\[(.*)\\]$" "{\\1}" items "${items}")
        string(APPEND header "inline constexpr const char *${mode}_${field}[] = ${items};\n")
    endforeach()
endforeach()
string(JSON minimum GET "${modes}" anisotropy minimum)
string(APPEND header "inline constexpr int anisotropy_minimum = ${minimum};\n")
string(APPEND header [=[
template <std::size_t N>
inline unsigned index(const std::string &value, const char *const (&values)[N])
{
    for (unsigned i = 0; i < N; ++i)
        if (values[i] == value) return i;
    return 0;
}
}
]=])
if(CMAKE_SCRIPT_MODE_FILE)
    file(WRITE graphics_modes.h "${header}")
else()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${modes_file}")
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/graphics_modes.h" CONTENT "${header}" @ONLY)
endif()

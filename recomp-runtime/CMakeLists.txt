cmake_minimum_required(VERSION 3.20)
project(doa2u_recomp_runtime C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Downloads to a .part sibling so a failed TLS/network fetch never truncates a
# pre-existing file or leaves a 0-byte archive behind. Retries transient
# download or verification failures with bounded exponential backoff.
function(recomp_download_verified url dest expected_sha256)
    string(TOLOWER "${expected_sha256}" _expected_sha256)
    set(_existing_note "")
    if(IS_DIRECTORY "${dest}")
        message(FATAL_ERROR
            "Expected pinned file at ${dest}, but found a directory.\n"
            "  Remove it and rerun, or place the file from \"${url}\" there (expected SHA-256 ${_expected_sha256}).")
    endif()
    if(EXISTS "${dest}")
        file(SHA256 "${dest}" _actual_sha256)
        string(TOLOWER "${_actual_sha256}" _actual_sha256)
        if(_actual_sha256 STREQUAL "${_expected_sha256}")
            return()
        endif()
        file(SIZE "${dest}" _existing_size)
        set(_existing_note
            "\n  existing file: size=${_existing_size}, sha256=${_actual_sha256}, expected=${_expected_sha256}")
    endif()
    get_filename_component(_dest_dir "${dest}" DIRECTORY)
    file(MAKE_DIRECTORY "${_dest_dir}")
    set(_tmp "${dest}.part")
    set(_max_attempts 4)
    if(DEFINED RECOMP_DOWNLOAD_MAX_ATTEMPTS AND "${RECOMP_DOWNLOAD_MAX_ATTEMPTS}" MATCHES "^[1-9][0-9]*$")
        set(_max_attempts "${RECOMP_DOWNLOAD_MAX_ATTEMPTS}")
    endif()
    set(_delay 2)
    if(DEFINED RECOMP_DOWNLOAD_RETRY_DELAY AND "${RECOMP_DOWNLOAD_RETRY_DELAY}" MATCHES "^[0-9]+$")
        set(_delay "${RECOMP_DOWNLOAD_RETRY_DELAY}")
        if(_delay GREATER 30)
            set(_delay 30)
        endif()
    endif()
    set(_inactivity_timeout 30)
    if(DEFINED RECOMP_DOWNLOAD_INACTIVITY_TIMEOUT AND "${RECOMP_DOWNLOAD_INACTIVITY_TIMEOUT}" MATCHES "^[1-9][0-9]*$")
        set(_inactivity_timeout "${RECOMP_DOWNLOAD_INACTIVITY_TIMEOUT}")
    endif()
    foreach(_attempt RANGE 1 "${_max_attempts}")
        file(REMOVE "${_tmp}")
        file(DOWNLOAD "${url}" "${_tmp}"
            INACTIVITY_TIMEOUT "${_inactivity_timeout}"
            STATUS _status)
        list(GET _status 0 _code)
        list(GET _status 1 _msg)
        string(REGEX REPLACE "^\"(.*)\"$" "\\1" _msg "${_msg}")
        set(_fail_summary "")
        set(_fail_detail "")
        if(NOT _code EQUAL 0)
            file(REMOVE "${_tmp}")
            set(_fail_summary "[${_code};\"${_msg}\"]")
            string(CONCAT _fail_detail
                "Failed to download ${dest}\n"
                "  from url: \"${url}\"\n"
                "  status: [${_code};\"${_msg}\"]\n"
                "  attempts: ${_attempt}/${_max_attempts}${_existing_note}")
        else()
            file(SHA256 "${_tmp}" _downloaded_sha256)
            string(TOLOWER "${_downloaded_sha256}" _downloaded_sha256)
            if(_downloaded_sha256 STREQUAL "${_expected_sha256}")
                file(RENAME "${_tmp}" "${dest}")
                return()
            endif()
            file(REMOVE "${_tmp}")
            set(_fail_summary "SHA-256 mismatch (got ${_downloaded_sha256}, expected ${_expected_sha256})")
            string(CONCAT _fail_detail
                "Downloaded ${dest} failed SHA-256 verification\n"
                "  from url: \"${url}\"\n"
                "  got: ${_downloaded_sha256}\n"
                "  expected: ${_expected_sha256}\n"
                "  attempts: ${_attempt}/${_max_attempts}${_existing_note}")
        endif()
        if(_attempt LESS _max_attempts)
            if(_delay GREATER 0)
                message(STATUS
                    "Download attempt ${_attempt}/${_max_attempts} failed for ${dest} (${_fail_summary}); "
                    "retrying in ${_delay}s...")
                execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep "${_delay}")
                math(EXPR _delay "${_delay} * 2")
                if(_delay GREATER 30)
                    set(_delay 30)
                endif()
            else()
                message(STATUS
                    "Download attempt ${_attempt}/${_max_attempts} failed for ${dest} (${_fail_summary}); "
                    "retrying...")
            endif()
        else()
            message(FATAL_ERROR "${_fail_detail}")
        endif()
    endforeach()
endfunction()

# user_music.cpp plays MP3, WAV and FLAC from the user_music folder. Windows
# decodes with Media Foundation (loaded at runtime); macOS and Linux use miniaudio.
if(NOT WIN32)
    set(_miniaudio_dir "${CMAKE_BINARY_DIR}/_deps/miniaudio")
    recomp_download_verified(
        https://raw.githubusercontent.com/mackron/miniaudio/0.11.22/miniaudio.h
        "${_miniaudio_dir}/miniaudio.h"
        9019743287e443c55e5737a7297f38e5e358561701d6db2d905afb114390c410)
    set_source_files_properties(user_music.cpp PROPERTIES INCLUDE_DIRECTORIES "${_miniaudio_dir}")
endif()
if(WIN32)
    set(RECOMP_MEDIA_FOUNDATION mfuuid ole32)
endif()

if(MINGW)
    # Match the Windows SDK default so Windows 10 media and audio declarations exist.
    add_compile_definitions(_WIN32_WINNT=0x0A00 WINVER=0x0A00)
    # Link libc++ and libunwind in so the runner needs no toolchain DLLs.
    add_link_options(-static)
endif()

# Windows builds SDL3 from its source release, with sdl3_d3d12_patch.cmake's
# fix to the Direct3D 12 backend; SDL3.dll is copied beside each target that
# uses it. macOS and Linux render, play audio and read input through SDL3
# (docs/building.md).
if(WIN32)
    if(POLICY CMP0135)
        cmake_policy(SET CMP0135 NEW)
    endif()
    # Restoring archive file times fails on some player drives; FetchContent skips them too (CMP0135).
    if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.24)
        set(_archive_touch TOUCH)
    endif()
    include(FetchContent)
    # Pre-seed known x86-64 llvm-mingw (Clang + UCRT) compiler/header/libc probes so cold Windows
    # configures skip ~200 sequential try_compile subprocesses in SDL3 and Opus.
    if(MINGW AND CMAKE_C_COMPILER_ID STREQUAL "Clang" AND CMAKE_SIZEOF_VOID_P EQUAL 8
            AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|x86_64|x64)$")
        include("${CMAKE_CURRENT_SOURCE_DIR}/llvm_mingw_probes.cmake")
    endif()
    option(RECOMP_USE_CACHED_SDL3 "Use a pre-patched cached SDL3 package on Windows" OFF)
    set(_sdl3_archive "${CMAKE_CURRENT_BINARY_DIR}/SDL3-3.4.16.tar.gz")
    if(NOT RECOMP_USE_CACHED_SDL3 AND NOT FETCHCONTENT_SOURCE_DIR_SDL3 AND NOT FETCHCONTENT_FULLY_DISCONNECTED)
        recomp_download_verified(
            "https://github.com/libsdl-org/SDL/releases/download/release-3.4.16/SDL3-3.4.16.tar.gz"
            "${_sdl3_archive}"
            "7322236cd12090c3eb40b9728be4d49c76f66ad17d04369584d4ecad5cf77c68")
    endif()
    if(RECOMP_USE_CACHED_SDL3)
        find_package(SDL3 CONFIG REQUIRED)
    else()
        # Always populate from source so the D3D12 patch below lands on the built tree.
        if(DEFINED FETCHCONTENT_TRY_FIND_PACKAGE_MODE)
            set(_sdl3_saved_find_mode "${FETCHCONTENT_TRY_FIND_PACKAGE_MODE}")
        endif()
        set(FETCHCONTENT_TRY_FIND_PACKAGE_MODE NEVER)
        FetchContent_Declare(SDL3
            URL "${_sdl3_archive}"
            URL_HASH SHA256=7322236cd12090c3eb40b9728be4d49c76f66ad17d04369584d4ecad5cf77c68)
        set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
        set(SDL_TESTS OFF CACHE BOOL "" FORCE)
        set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
        set(SDL_SHARED ON CACHE BOOL "" FORCE)
        set(SDL_STATIC OFF CACHE BOOL "" FORCE)
        # Skip SDL3 subsystems unused by the Windows runner (keep SDL_DIALOG for jukebox_import.c).
        set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
        set(SDL_SENSOR OFF CACHE BOOL "" FORCE)
        set(SDL_TRAY OFF CACHE BOOL "" FORCE)
        set(SDL_OPENGL OFF CACHE BOOL "" FORCE)
        set(SDL_OPENGLES OFF CACHE BOOL "" FORCE)
        set(SDL_OPENVR OFF CACHE BOOL "" FORCE)
        set(SDL_RENDER OFF CACHE BOOL "" FORCE)
        set(SDL_DISKAUDIO OFF CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(SDL3)
        if(DEFINED _sdl3_saved_find_mode)
            set(FETCHCONTENT_TRY_FIND_PACKAGE_MODE "${_sdl3_saved_find_mode}")
            unset(_sdl3_saved_find_mode)
        else()
            unset(FETCHCONTENT_TRY_FIND_PACKAGE_MODE)
        endif()
        # Patched from a saved pristine copy each configure; a FETCHCONTENT_SOURCE_DIR_SDL3 tree builds as given.
        if(NOT FETCHCONTENT_SOURCE_DIR_SDL3)
            set(_sdl3_d3d12 "${sdl3_SOURCE_DIR}/src/gpu/d3d12/SDL_gpu_d3d12.c")
            if(NOT sdl3_SOURCE_DIR OR NOT EXISTS "${_sdl3_d3d12}")
                message(FATAL_ERROR "SDL3 source tree was not populated (${_sdl3_d3d12} missing)")
            endif()
            include("${CMAKE_CURRENT_SOURCE_DIR}/sdl3_d3d12_patch.cmake")
            recomp_patch_sdl3_d3d12("${_sdl3_d3d12}")
        endif()
    endif()
    function(recomp_use_sdl3 target)
        target_link_libraries(${target} PRIVATE SDL3::SDL3)
        set(_sdl3_dll_target SDL3::SDL3)
        if(TARGET SDL3::SDL3-shared)
            set(_sdl3_dll_target SDL3::SDL3-shared)
        endif()
        add_custom_command(TARGET ${target} POST_BUILD COMMAND "${CMAKE_COMMAND}" -E
            copy_if_different "$<TARGET_FILE:${_sdl3_dll_target}>" "$<TARGET_FILE_DIR:${target}>")
    endfunction()
    # The Vulkan renderer compiles its HLSL with shaderc at run time. LWJGL's
    # build is one self-contained DLL (BSD-3-Clause and Apache-2.0; see NOTICE).
    set(_shaderc_jar "${CMAKE_CURRENT_BINARY_DIR}/lwjgl-shaderc-3.4.3-natives-windows.jar")
    recomp_download_verified(
        "https://repo1.maven.org/maven2/org/lwjgl/lwjgl-shaderc/3.4.3/lwjgl-shaderc-3.4.3-natives-windows.jar"
        "${_shaderc_jar}"
        "e8e631d007b36edf1440cb4d42654a9b5c03bcb91b9c333c6a81ec6a3911f8bc")
    file(ARCHIVE_EXTRACT INPUT "${_shaderc_jar}" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/shaderc"
        PATTERNS windows/x64/org/lwjgl/shaderc/shaderc.dll ${_archive_touch})
    set(RECOMP_SHADERC_DLL "${CMAKE_CURRENT_BINARY_DIR}/shaderc/windows/x64/org/lwjgl/shaderc/shaderc.dll")
    # SDL_shadercross (zlib; see NOTICE) turns the presenter's SPIR-V into DXIL
    # for SDL_GPU's Direct3D 12 backend, through Microsoft's DXC. Both are
    # fetched at pinned revisions; the prebuilt DXC is the release shadercross
    # pins in build-scripts/download-prebuilt-DirectXShaderCompiler.cmake.
    set(_shadercross_root
        "${CMAKE_CURRENT_BINARY_DIR}/sdl_shadercross/SDL_shadercross-1ff05bec573988a98ef9e0260b4da44f512b8367")
    recomp_download_verified(
        "https://codeload.github.com/libsdl-org/SDL_shadercross/tar.gz/1ff05bec573988a98ef9e0260b4da44f512b8367"
        "${CMAKE_CURRENT_BINARY_DIR}/sdl_shadercross.tar.gz"
        "60aae35ff71bd1d5f85b363e9d077a86bb27dd36333c42685e56c2fd541174d2")
    if(NOT EXISTS "${_shadercross_root}/CMakeLists.txt")
        file(ARCHIVE_EXTRACT INPUT "${CMAKE_CURRENT_BINARY_DIR}/sdl_shadercross.tar.gz"
            DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/sdl_shadercross" ${_archive_touch})
    endif()
    # shadercross's SPIR-V to HLSL step is SPIRV-Cross's C API, at the revision
    # shadercross pins (Apache-2.0; see NOTICE).
    set(_spirv_cross_root
        "${CMAKE_CURRENT_BINARY_DIR}/spirv_cross/SPIRV-Cross-1a6169566c73d3da552748fc372fe2bbb856e46e")
    recomp_download_verified(
        "https://codeload.github.com/KhronosGroup/SPIRV-Cross/tar.gz/1a6169566c73d3da552748fc372fe2bbb856e46e"
        "${CMAKE_CURRENT_BINARY_DIR}/spirv_cross.tar.gz"
        "0f295b214b164e42a1d21537c8da7b44569806c16220dda9798558edfaacd11e")
    if(NOT EXISTS "${_spirv_cross_root}/CMakeLists.txt")
        file(ARCHIVE_EXTRACT INPUT "${CMAKE_CURRENT_BINARY_DIR}/spirv_cross.tar.gz"
            DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/spirv_cross" ${_archive_touch})
    endif()
    # shadercross looks for the prebuilt DXC in external/DirectXShaderCompiler-binaries.
    set(_dxc_dir "${_shadercross_root}/external/DirectXShaderCompiler-binaries/windows")
    recomp_download_verified(
        "https://github.com/microsoft/DirectXShaderCompiler/releases/download/v1.9.2602/dxc_2026_02_20.zip"
        "${CMAKE_CURRENT_BINARY_DIR}/dxc_2026_02_20.zip"
        "a1e89031421cf3c1fca6627766ab3020ca4f962ac7e2caa7fab2b33a8436151e")
    if(NOT EXISTS "${_dxc_dir}/bin/x64/dxcompiler.dll")
        file(ARCHIVE_EXTRACT INPUT "${CMAKE_CURRENT_BINARY_DIR}/dxc_2026_02_20.zip" DESTINATION "${_dxc_dir}"
            ${_archive_touch})
    endif()
    set(RECOMP_DXC_DLLS "${_dxc_dir}/bin/x64/dxcompiler.dll" "${_dxc_dir}/bin/x64/dxil.dll")
    set(SPIRV_CROSS_CLI OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_SKIP_INSTALL ON CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_SHARED OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_STATIC ON CACHE BOOL "" FORCE)
    # Windows only translates SPIR-V -> HLSL for DXC; skip the other backends.
    set(SPIRV_CROSS_ENABLE_MSL OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_CPP OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_REFLECT OFF CACHE BOOL "" FORCE)
    set(SPIRV_CROSS_ENABLE_UTIL OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(spirv_cross SOURCE_DIR "${_spirv_cross_root}")
    FetchContent_MakeAvailable(spirv_cross)
    # shadercross looks for the installed package's target name; the fetched
    # target is spirv-cross-c, so name it what that check expects.
    if(NOT TARGET spirv_cross_c)
        add_library(spirv_cross_c INTERFACE)
        target_link_libraries(spirv_cross_c INTERFACE spirv-cross-c)
    endif()
    # shadercross exports its static library unconditionally, which needs its
    # SPIRV-Cross dependencies in an export set too.
    get_property(_recomp_spirv_cross_targets DIRECTORY "${_spirv_cross_root}"
        PROPERTY BUILDSYSTEM_TARGETS)
    export(TARGETS ${_recomp_spirv_cross_targets}
        FILE "${CMAKE_CURRENT_BINARY_DIR}/spirv_cross-targets.cmake")
    set(SDLSHADERCROSS_DXC ON CACHE BOOL "" FORCE)
    set(SDLSHADERCROSS_SPIRVCROSS_SHARED OFF CACHE BOOL "" FORCE)
    set(SDLSHADERCROSS_SHARED OFF CACHE BOOL "" FORCE)
    set(SDLSHADERCROSS_STATIC ON CACHE BOOL "" FORCE)
    set(SDLSHADERCROSS_CLI OFF CACHE BOOL "" FORCE)
    set(SDLSHADERCROSS_TESTS OFF CACHE BOOL "" FORCE)
    set(SDLSHADERCROSS_INSTALL OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(sdl_shadercross SOURCE_DIR "${_shadercross_root}")
    FetchContent_MakeAvailable(sdl_shadercross)
    function(recomp_use_shader_compiler target)
        add_custom_command(TARGET ${target} POST_BUILD COMMAND "${CMAKE_COMMAND}" -E
            copy_if_different "${RECOMP_SHADERC_DLL}" "$<TARGET_FILE_DIR:${target}>")
        # DXC's DLLs load from beside the runner and nowhere else.
        add_custom_command(TARGET ${target} POST_BUILD COMMAND "${CMAKE_COMMAND}" -E
            copy_if_different ${RECOMP_DXC_DLLS} "$<TARGET_FILE_DIR:${target}>")
    endfunction()
else()
    # macOS builds need SDL3 (brew install sdl3). Linux uses the system SDL3,
    # or builds it when RECOMP_FETCH_SDL3 is on, as build_game.py asks (Ubuntu
    # 24.04 has no package). Hosts with neither only configure.
    option(RECOMP_FETCH_SDL3 "Build SDL3 when the system has none" OFF)
    option(RECOMP_COPY_SDL3 "Copy found SDL3 shared library beside built executables" OFF)
    find_package(SDL3 QUIET)
    if(APPLE AND NOT SDL3_FOUND)
        message(FATAL_ERROR "SDL3 is required: brew install sdl3")
    endif()
    if(NOT SDL3_FOUND AND RECOMP_FETCH_SDL3)
        if(POLICY CMP0135)
            cmake_policy(SET CMP0135 NEW)
        endif()
        include(FetchContent)
        # The release DOA3's Steam Deck build was tested with, pinned like the Windows zip.
        set(_sdl3_linux_archive "${CMAKE_CURRENT_BINARY_DIR}/SDL3-3.4.12.tar.gz")
        if(NOT FETCHCONTENT_SOURCE_DIR_SDL3 AND NOT FETCHCONTENT_FULLY_DISCONNECTED)
            recomp_download_verified(
                "https://github.com/libsdl-org/SDL/releases/download/release-3.4.12/SDL3-3.4.12.tar.gz"
                "${_sdl3_linux_archive}"
                "f07b958a9ac5020fb7a44cadb957f658b2149c3c8abb4f63145fac9303249db7")
        endif()
        FetchContent_Declare(SDL3
            URL "${_sdl3_linux_archive}"
            URL_HASH SHA256=f07b958a9ac5020fb7a44cadb957f658b2149c3c8abb4f63145fac9303249db7)
        set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
        set(SDL_TESTS OFF CACHE BOOL "" FORCE)
        set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
        set(SDL_SHARED ON CACHE BOOL "" FORCE)
        set(SDL_STATIC OFF CACHE BOOL "" FORCE)
        # Skip SDL3 subsystems the runner and launcher never use.
        set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
        set(SDL_SENSOR OFF CACHE BOOL "" FORCE)
        set(SDL_TRAY OFF CACHE BOOL "" FORCE)
        set(SDL_JACK OFF CACHE BOOL "" FORCE)
        set(SDL_SNDIO OFF CACHE BOOL "" FORCE)
        set(SDL_OSS OFF CACHE BOOL "" FORCE)
        set(SDL_DISKAUDIO OFF CACHE BOOL "" FORCE)
        set(SDL_KMSDRM OFF CACHE BOOL "" FORCE)
        set(SDL_OPENVR OFF CACHE BOOL "" FORCE)
        set(SDL_VIVANTE OFF CACHE BOOL "" FORCE)
        set(SDL_ROCKCHIP OFF CACHE BOOL "" FORCE)
        set(SDL_RPI OFF CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(SDL3)
        set(SDL3_FOUND TRUE)
    endif()
    function(recomp_use_sdl3 target)
        if(SDL3_FOUND)
            target_link_libraries(${target} PRIVATE SDL3::SDL3)
            if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND RECOMP_COPY_SDL3)
                get_target_property(_target_type ${target} TYPE)
                if(_target_type STREQUAL "EXECUTABLE")
                    set(_sdl3_shared_target "")
                    if(TARGET SDL3::SDL3-shared)
                        set(_sdl3_shared_target SDL3::SDL3-shared)
                    else()
                        get_target_property(_sdl3_type SDL3::SDL3 TYPE)
                        if(_sdl3_type STREQUAL "SHARED_LIBRARY")
                            set(_sdl3_shared_target SDL3::SDL3)
                        endif()
                    endif()
                    if(_sdl3_shared_target)
                        set_target_properties(${target} PROPERTIES BUILD_RPATH "$ORIGIN")
                        add_custom_command(TARGET ${target} POST_BUILD COMMAND "${CMAKE_COMMAND}" -E
                            copy_if_different "$<TARGET_FILE:${_sdl3_shared_target}>"
                            "$<TARGET_FILE_DIR:${target}>/$<TARGET_SONAME_FILE_NAME:${_sdl3_shared_target}>")
                    endif()
                endif()
            endif()
        endif()
    endfunction()
    # The SDL_GPU presenter compiles its HLSL with shaderc. Linux loads
    # libshaderc at run time; macOS links Homebrew's shaderc and turns the
    # SPIR-V into MSL with SPIRV-Cross (brew install shaderc spirv-cross).
    if(APPLE)
        find_path(RECOMP_SHADERC_INCLUDE shaderc/shaderc.h REQUIRED)
        find_library(RECOMP_SHADERC_LIBRARY shaderc_shared REQUIRED)
        find_path(RECOMP_SPIRV_CROSS_INCLUDE spirv_cross/spirv_cross_c.h REQUIRED)
        set(RECOMP_SPIRV_CROSS_LIBRARIES)
        foreach(_component c msl glsl hlsl cpp reflect core)
            find_library(_spirv_cross_${_component} spirv-cross-${_component} REQUIRED)
            list(APPEND RECOMP_SPIRV_CROSS_LIBRARIES "${_spirv_cross_${_component}}")
        endforeach()
    endif()
    function(recomp_use_shader_compiler target)
        if(APPLE)
            target_compile_definitions(${target} PRIVATE RECOMP_SHADERC_LINKED)
            target_include_directories(${target} PRIVATE
                "${RECOMP_SHADERC_INCLUDE}" "${RECOMP_SPIRV_CROSS_INCLUDE}")
            target_link_libraries(${target} PRIVATE "${RECOMP_SHADERC_LIBRARY}" ${RECOMP_SPIRV_CROSS_LIBRARIES})
        else()
            target_link_libraries(${target} PRIVATE ${CMAKE_DL_LIBS})
        endif()
    endfunction()
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(Threads REQUIRED)
    add_compile_definitions(_GNU_SOURCE)
    # glibc keeps libm separate; macOS links it with libSystem.
    link_libraries(Threads::Threads ${CMAKE_DL_LIBS} m)
endif()

# Clang contracts a*b+c into FMA by default on AArch64. Keep IEEE operation
# order so guest float results match the x86 hosts and the Windows build.
# Generated code reads the same guest bytes as float and integer and relies on
# 32-bit wraparound, so GCC and Clang must not optimize on strict aliasing or
# signed overflow; MSVC does neither.
if(NOT MSVC)
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-ffp-contract=off>
        $<$<COMPILE_LANGUAGE:C,CXX>:-fno-strict-aliasing>
        $<$<COMPILE_LANGUAGE:C,CXX>:-fwrapv>)
endif()

# Generated code normally addresses guest RAM directly (runtime.h).
option(RECOMP_CHECKED_MEMORY "Check every guest access in generated code; RECOMP_WATCH needs it" OFF)
if(RECOMP_CHECKED_MEMORY)
    add_compile_definitions(RECOMP_CHECKED_MEMORY)
endif()

# Same upstream SMAA revision as DOA3; keep its license with the source. Both
# presenters compile SMAA.hlsl: D3DCompile on Windows, shaderc elsewhere.
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
include(FetchContent)
set(_smaa_archive "${CMAKE_CURRENT_BINARY_DIR}/smaa.tar.gz")
if(NOT FETCHCONTENT_SOURCE_DIR_SMAA AND NOT FETCHCONTENT_FULLY_DISCONNECTED)
    recomp_download_verified(
        "https://codeload.github.com/iryoku/smaa/tar.gz/71c806a838bdd7d517df19192a20f0c61b3ca29d"
        "${_smaa_archive}"
        "046a435f5713f8bfe8148fe6305c2abf1409fc2122bee6070061c675e1e55f57")
endif()
FetchContent_Declare(smaa
    URL "${_smaa_archive}"
    URL_HASH SHA256=046a435f5713f8bfe8148fe6305c2abf1409fc2122bee6070061c675e1e55f57)
FetchContent_MakeAvailable(smaa)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${smaa_SOURCE_DIR}/SMAA.hlsl")
file(READ "${smaa_SOURCE_DIR}/SMAA.hlsl" _smaa_hex HEX)
string(REGEX REPLACE "(..)" "0x\\1," _smaa_hex "${_smaa_hex}")
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/smaa_hlsl.inc" CONTENT "${_smaa_hex}")
set_source_files_properties(d3d_presenter_d3d11.cpp d3d_presenter_sdl_gpu.cpp
    PROPERTIES COMPILE_DEFINITIONS RECOMP_SMAA
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR};${smaa_SOURCE_DIR}/Textures")

# Dear ImGui draws the runtime's overlay text (the free camera's panel) over
# the game through the presenter (Direct3D 11 on Windows, SDL_GPU elsewhere);
# see overlay_*.cpp. Set FETCHCONTENT_SOURCE_DIR_IMGUI to configure offline.
if(WIN32 OR SDL3_FOUND)
    set(_imgui_archive "${CMAKE_CURRENT_BINARY_DIR}/imgui-1.91.9.tar.gz")
    if(NOT FETCHCONTENT_SOURCE_DIR_IMGUI AND NOT FETCHCONTENT_FULLY_DISCONNECTED)
        recomp_download_verified(
            "https://github.com/ocornut/imgui/archive/refs/tags/v1.91.9.tar.gz"
            "${_imgui_archive}"
            "3872a5f90df78fced023c1945f4466b654fd74573370b77b17742149763a7a7c")
    endif()
    FetchContent_Declare(imgui
        URL "${_imgui_archive}"
        URL_HASH SHA256=3872a5f90df78fced023c1945f4466b654fd74573370b77b17742149763a7a7c)
    FetchContent_MakeAvailable(imgui)
    add_library(recomp_imgui STATIC
        "${imgui_SOURCE_DIR}/imgui.cpp"
        "${imgui_SOURCE_DIR}/imgui_draw.cpp"
        "${imgui_SOURCE_DIR}/imgui_tables.cpp"
        "${imgui_SOURCE_DIR}/imgui_widgets.cpp")
    target_include_directories(recomp_imgui PUBLIC "${imgui_SOURCE_DIR}")
    if(WIN32)
        # The Vulkan renderer draws the overlay through SDL_GPU.
        target_sources(recomp_imgui PRIVATE "${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp"
            "${imgui_SOURCE_DIR}/backends/imgui_impl_sdlgpu3.cpp")
        target_link_libraries(recomp_imgui PUBLIC d3d11 d3dcompiler SDL3::SDL3)
    else()
        target_sources(recomp_imgui PRIVATE "${imgui_SOURCE_DIR}/backends/imgui_impl_sdlgpu3.cpp")
        recomp_use_sdl3(recomp_imgui)
    endif()
    # Embed Dear ImGui's bundled Roboto-Medium.ttf (Apache-2.0) into a generated
    # header for crisp native-resolution HUD typography across all platforms.
    set(_roboto_ttf "${imgui_SOURCE_DIR}/misc/fonts/Roboto-Medium.ttf")
    set(_roboto_hdr "${CMAKE_CURRENT_BINARY_DIR}/overlay_roboto_font.h")
    set(_recomp_has_roboto_font FALSE)
    if(EXISTS "${_roboto_ttf}")
        set(_recomp_has_roboto_font TRUE)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_roboto_ttf}")
        set(_roboto_regen FALSE)
        if(NOT EXISTS "${_roboto_hdr}" OR "${_roboto_ttf}" IS_NEWER_THAN "${_roboto_hdr}")
            set(_roboto_regen TRUE)
        else()
            file(READ "${_roboto_hdr}" _roboto_existing LIMIT 256)
            if(NOT _roboto_existing MATCHES "RECOMP_HAS_ROBOTO_FONT")
                set(_roboto_regen TRUE)
            endif()
        endif()
        if(_roboto_regen)
            file(READ "${_roboto_ttf}" _roboto_hex HEX)
            string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _roboto_bytes "${_roboto_hex}")
            file(WRITE "${_roboto_hdr}"
                "/* Generated from Dear ImGui's bundled Roboto-Medium.ttf (Apache-2.0). */\n"
                "#ifndef DOA2U_RECOMP_OVERLAY_ROBOTO_FONT_H\n"
                "#define DOA2U_RECOMP_OVERLAY_ROBOTO_FONT_H\n"
                "#define RECOMP_HAS_ROBOTO_FONT 1\n"
                "static const unsigned char recomp_overlay_roboto_ttf[] = {\n"
                "${_roboto_bytes}\n"
                "};\n"
                "#endif\n")
            unset(_roboto_hex)
            unset(_roboto_bytes)
        endif()
    elseif(NOT EXISTS "${_roboto_hdr}")
        file(WRITE "${_roboto_hdr}"
            "#ifndef DOA2U_RECOMP_OVERLAY_ROBOTO_FONT_H\n"
            "#define DOA2U_RECOMP_OVERLAY_ROBOTO_FONT_H\n"
            "#endif\n")
    endif()
endif()

# Live voice chat encodes 48 kHz Opus (live_voice.c) with libopus 1.6.1
# (BSD-3-Clause; recomp-runtime/licenses/Opus.txt), a static library built
# from the release tarball. Set FETCHCONTENT_SOURCE_DIR_OPUS to configure offline.
set(_opus_archive "${CMAKE_CURRENT_BINARY_DIR}/opus-1.6.1.tar.gz")
if(NOT FETCHCONTENT_SOURCE_DIR_OPUS AND NOT FETCHCONTENT_FULLY_DISCONNECTED)
    recomp_download_verified(
        "https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz"
        "${_opus_archive}"
        "6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1")
endif()
FetchContent_Declare(opus
    URL "${_opus_archive}"
    URL_HASH SHA256=6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1)
foreach(_opus_off OPUS_BUILD_SHARED_LIBRARY OPUS_BUILD_TESTING OPUS_BUILD_PROGRAMS
        OPUS_INSTALL_PKG_CONFIG_MODULE OPUS_INSTALL_CMAKE_CONFIG_MODULE
        # The DLL CRT, matching this project's default (/MD, /MDd in Debug).
        OPUS_STATIC_RUNTIME)
    set(${_opus_off} OFF CACHE BOOL "" FORCE)
endforeach()
if(MINGW)
    # Both would link libssp into the otherwise self-contained runner.
    set(OPUS_STACK_PROTECTOR OFF CACHE BOOL "" FORCE)
    set(OPUS_FORTIFY_SOURCE OFF CACHE BOOL "" FORCE)
endif()
# Its own test suites follow CTest's BUILD_TESTING, not OPUS_BUILD_TESTING.
set(BUILD_TESTING OFF)
FetchContent_MakeAvailable(opus)
unset(BUILD_TESTING)

# POSIX fibers switch stacks in assembly (native_fiber.c).
if(NOT WIN32)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
        set(RECOMP_FIBER_ASM fiber_switch_arm64.S)
    elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|amd64")
        set(RECOMP_FIBER_ASM fiber_switch_x86_64.S)
    endif()
    if(CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
        set(RECOMP_FIBER_ASM fiber_switch_arm64.S)
    elseif(CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64")
        set(RECOMP_FIBER_ASM fiber_switch_x86_64.S)
    endif()
    enable_language(ASM)
endif()

option(RECOMP_BUILD_TESTS "Build runtime unit test executables" ON)
if(RECOMP_BUILD_TESTS)
    include(CTest)
endif()
option(RECOMP_NATIVE_AUDIO_TEST "Test PCM consumption on an installed audio endpoint" OFF)

set(RECOMP_GAME_DECOMP_SOURCES
    game_decomp.c
    game_library_hot.c
    game_math.c
    game_render_xform.c
    game_render_mesh.c
    game_fighter_pose.c
    game_pose_shapes.c
    game_stage_height.c
    game_fighter_mesh.c
    game_cloth_collide.c
    game_fighter_cloth.c
    game_fighter_cloth_passes.c
    game_fighter_cloth_grid.c
    game_fighter_rope.c
    game_fighter_accessory.c)

# The ADX encoder used by tools/import_soundtrack.py and mod_loader.
add_executable(recomp_adx_encode adx_encode_tool.c adx_encoder.c adx_decoder.c)
if(NOT MSVC)
    target_link_libraries(recomp_adx_encode PRIVATE m)
endif()

if(RECOMP_BUILD_TESTS)
# These targets use synthetic fixtures, with no guest address bindings.
add_executable(recomp_model_test
    model_test.c
    apu_model.c apu_model_test.c
    ohci_model.c ohci_model_test.c
    fiber_model.c fiber_model_test.c
    directory_model.c directory_model_test.c
    symbolic_link_model.c symbolic_link_model_test.c
    cri_service_model.c cri_service_model_test.c
    d3d_frame_model.c d3d_frame_model_test.c
    d3d_device_model.c d3d_device_model_test.c
    d3d_tile_model.c d3d_tile_model_test.c)
add_test(NAME recomp-runtime-models COMMAND recomp_model_test)

add_executable(recomp_manual_test program_manual.c program_manual_test.c)
add_test(NAME recomp-runtime-unbound-lookups COMMAND recomp_manual_test)
add_executable(recomp_doa1u_manual_test doa1u_manual.c doa1u_sdk_config.c xdk5849_config.c
    live_xapi.c live_xapi_stats.c live_backend.c netplay_names.c doa1u_manual_test.c)
if(WIN32)
    target_link_libraries(recomp_doa1u_manual_test PRIVATE bcrypt)
endif()
add_test(NAME recomp-runtime-doa1u-manual COMMAND recomp_doa1u_manual_test)
add_library(recomp_game_decomp_test_objects OBJECT ${RECOMP_GAME_DECOMP_SOURCES})
foreach(recomp_suite IN ITEMS
    decomp math_xform pose_stage
    cloth_helpers cloth_collide cloth_strand cloth_grid_rope accessory)
    string(REPLACE "_" "-" recomp_test_suffix "${recomp_suite}")
    add_executable(recomp_game_${recomp_suite}_test
        game_${recomp_suite}_test.c
        $<TARGET_OBJECTS:recomp_game_decomp_test_objects>)
    if(NOT MSVC)
        target_link_libraries(recomp_game_${recomp_suite}_test PRIVATE m)
    endif()
    add_test(NAME recomp-runtime-game-${recomp_test_suffix}
        COMMAND recomp_game_${recomp_suite}_test)
endforeach()
# The group filter reads RECOMP_DECOMP once, so its check needs its own process.
add_test(NAME recomp-runtime-game-decomp-disabled COMMAND recomp_game_math_xform_test disabled-group)
set_tests_properties(recomp-runtime-game-decomp-disabled PROPERTIES
    ENVIRONMENT "RECOMP_DECOMP=fighter_cloth")
add_executable(recomp_game_render_decomp_test game_decomp.c game_render_decomp_test.c
    game_render_xform.c game_render_mesh.c game_render_state.c game_render_draw.c)
if(NOT MSVC)
    target_link_libraries(recomp_game_render_decomp_test PRIVATE m)
endif()
add_test(NAME recomp-runtime-game-render-decomp COMMAND recomp_game_render_decomp_test)
add_executable(recomp_decomp_diff_harness_test decomp_diff_harness.c decomp_diff_harness_test.c
    game_rollback_config.c $<TARGET_OBJECTS:recomp_game_decomp_test_objects>)
if(NOT MSVC)
    target_link_libraries(recomp_decomp_diff_harness_test PRIVATE m)
endif()
add_test(NAME recomp-runtime-decomp-diff-harness COMMAND recomp_decomp_diff_harness_test)

# WP1 Guest Xbox Live API: the guest's XOnline/XNet thunks over
# RecompLiveBackend (live_backend.h), plus the in-memory backend for tests.
add_executable(recomp_live_xapi_test live_xapi.c live_xapi_stats.c live_backend.c live_backend_local.c
    netplay_names.c xdk5849_config.c live_xapi_test.c)
add_test(NAME recomp-runtime-live-xapi COMMAND recomp_live_xapi_test)
if(WIN32)
    # XNetRandom asks BCryptGenRandom for OS entropy, as live_identity.c does.
    target_link_libraries(recomp_live_xapi_test PRIVATE bcrypt)
    target_link_libraries(recomp_manual_test PRIVATE bcrypt)
endif()
# program_manual.c binds the Live guest API first, so the unbound-lookup test
# links the same sources; its stubs for the kernel host's pool allocator and the
# transport, rollback and TV seams live in program_manual_test.c.
target_sources(recomp_manual_test PRIVATE live_xapi.c live_xapi_stats.c live_backend.c netplay_names.c xdk5849_config.c)

add_executable(recomp_d3d8_adapter_test d3d8_adapter.c d3d8_adapter_test.c xapi_clock.cpp xdk5849_config.c
    d3d_device_model.c d3d_frame_model.c d3d_tile_model.c d3d_vertex_shader_model.c d3d_card_model.c)
add_test(NAME recomp-runtime-d3d8-adapter COMMAND recomp_d3d8_adapter_test)
add_executable(recomp_stage_select_test stage_select.c stage_select_voronoi.c overlay_stage_select.c stage_select_test.c)
if(NOT MSVC)
    target_link_libraries(recomp_stage_select_test PRIVATE m)
endif()
add_test(NAME recomp-runtime-stage-select COMMAND recomp_stage_select_test)
add_executable(recomp_stage_select_voronoi_test stage_select_voronoi.c stage_select_voronoi_test.c)
if(NOT MSVC)
    target_link_libraries(recomp_stage_select_voronoi_test PRIVATE m)
endif()
add_test(NAME recomp-runtime-stage-select-voronoi COMMAND recomp_stage_select_voronoi_test)
add_executable(recomp_stage_select_atlas_test stage_select_atlas.cpp stage_select_atlas_test.cpp)
add_test(NAME recomp-runtime-stage-select-atlas COMMAND recomp_stage_select_atlas_test)
add_executable(recomp_tag_stage_test tag_stage.c tag_stage_test.c)
add_test(NAME recomp-runtime-tag-stage COMMAND recomp_tag_stage_test)
add_executable(recomp_stage_variant_hud_test stage_variant_hud.c overlay_hud.c stage_variant_hud_test.c)
add_test(NAME recomp-runtime-stage-variant-hud COMMAND recomp_stage_variant_hud_test)
add_executable(recomp_select_memory_test select_memory.cpp costume_select.cpp overlay_text.c
    settings_file.cpp select_memory_test.cpp)
target_link_libraries(recomp_select_memory_test PRIVATE recomp_keyboard)
add_test(NAME recomp-runtime-select-memory COMMAND recomp_select_memory_test)
add_executable(recomp_language_settings_test language_settings.cpp settings_file.cpp language_settings_test.cpp)
add_test(NAME recomp-runtime-language-settings COMMAND recomp_language_settings_test)
add_executable(recomp_unlock_profile_test unlock_profile.c unlock_profile_test.c)
add_test(NAME recomp-runtime-unlock-profile COMMAND recomp_unlock_profile_test)
add_executable(recomp_story_roster_test story_roster.c story_roster_test.c)
add_test(NAME recomp-runtime-story-roster COMMAND recomp_story_roster_test)
add_executable(recomp_vs_cpu_test vs_cpu.c vs_cpu_test.c)
add_test(NAME recomp-runtime-vs-cpu COMMAND recomp_vs_cpu_test)
add_executable(recomp_christie_test
    christie.c christie_cameras.c christie_ui.c christie_combat.c christie_records.c christie_online.c
    christie_test.c christie_test_combat.c christie_test_records.c)
add_test(NAME recomp-runtime-christie COMMAND recomp_christie_test)
add_executable(recomp_sparring_dummy_test sparring_dummy.c sparring_dummy_test.c)
add_test(NAME recomp-runtime-sparring-dummy COMMAND recomp_sparring_dummy_test)
add_executable(recomp_sparring_record_test sparring_record.c sparring_dummy.c overlay_hud.c sparring_record_test.c)
add_test(NAME recomp-runtime-sparring-record COMMAND recomp_sparring_record_test)
add_executable(recomp_pc_settings_test pc_settings.c pc_settings_text.c button_config.c rebind_art.c controller_names.c runner_assets.c d3d_texture_model.c
    pc_settings_test.c)
add_test(NAME recomp-runtime-pc-settings COMMAND recomp_pc_settings_test)
add_executable(recomp_controller_names_test controller_names.c controller_names_test.c)
add_test(NAME recomp-runtime-controller-names COMMAND recomp_controller_names_test)
add_executable(recomp_menu_quit_test menu_quit.c menu_categories.c quit_icon.c runner_assets.c d3d_texture_model.c
    menu_quit_test.c)
add_test(NAME recomp-runtime-menu-quit COMMAND recomp_menu_quit_test)
add_executable(recomp_menu_categories_test menu_categories.c menu_quit.c quit_icon.c runner_assets.c d3d_texture_model.c
    menu_categories_test.c)
add_test(NAME recomp-runtime-menu-categories COMMAND recomp_menu_categories_test)
add_executable(recomp_fight_menu_test fight_menu.c runner_assets.c d3d_texture_model.c fight_menu_test.c)
add_test(NAME recomp-runtime-fight-menu COMMAND recomp_fight_menu_test)
add_executable(recomp_hit_voice_test hit_voice.c dsound_hrtf.c hit_voice_test.c)
add_test(NAME recomp-runtime-hit-voice COMMAND recomp_hit_voice_test)
if(NOT MSVC)
    target_link_libraries(recomp_hit_voice_test PRIVATE m)
endif()
add_executable(recomp_cpu_costume_test cpu_costume.c cpu_costume_test.c)
add_test(NAME recomp-runtime-cpu-costume COMMAND recomp_cpu_costume_test)
add_executable(recomp_big_xpr_test big_xpr.c big_xpr_test.c)
add_test(NAME recomp-runtime-big-xpr COMMAND recomp_big_xpr_test)
add_executable(recomp_extra_costumes_test extra_costumes.c costume_manifest.c extra_costumes_test.c)
add_test(NAME recomp-runtime-extra-costumes COMMAND recomp_extra_costumes_test)
add_executable(recomp_multi_cloth_test multi_cloth.c multi_cloth_load.c multi_cloth_test.c)
if(UNIX)
    target_link_libraries(recomp_multi_cloth_test PRIVATE m)
endif()
add_test(NAME recomp-runtime-multi-cloth COMMAND recomp_multi_cloth_test)
add_executable(recomp_fighter_props_test fighter_props.c fighter_props_test.c)
if(UNIX)
    target_link_libraries(recomp_fighter_props_test PRIVATE m)
endif()
add_test(NAME recomp-runtime-fighter-props COMMAND recomp_fighter_props_test)
add_executable(recomp_suit_recipe_test suit_recipe.c suit_joints.c body_joints.c suit_hands.c suit_legs.c suit_skirt.c suit_chain.c suit_recipe_test.c)
add_test(NAME recomp-runtime-suit-recipe COMMAND recomp_suit_recipe_test)
add_executable(recomp_suit_refit_test suit_refit.c costume_asset.c costume_pose.c suit_recipe.c suit_joints.c body_joints.c suit_hands.c suit_legs.c suit_skirt.c suit_chain.c d3d_draw_model.c suit_refit_test.c)
add_test(NAME recomp-runtime-suit-refit COMMAND recomp_suit_refit_test)
add_executable(recomp_suit_joints_test suit_joints.c body_joints.c suit_joints_test.c)
add_test(NAME recomp-runtime-suit-joints COMMAND recomp_suit_joints_test)
add_executable(recomp_suit_skirt_test suit_skirt.c suit_skirt_test.c)
add_test(NAME recomp-runtime-suit-skirt COMMAND recomp_suit_skirt_test)
add_executable(recomp_suit_chain_test suit_chain.c suit_chain_test.c)
add_test(NAME recomp-runtime-suit-chain COMMAND recomp_suit_chain_test)
add_executable(recomp_costume_teams_test costume_teams.c costume_teams_test.c)
add_test(NAME recomp-runtime-costume-teams COMMAND recomp_costume_teams_test)
add_executable(recomp_costume_pose_test costume_pose.c d3d_draw_model.c suit_joints.c body_joints.c suit_legs.c suit_skirt.c suit_chain.c costume_pose_test.c)
add_test(NAME recomp-runtime-costume-pose COMMAND recomp_costume_pose_test)
add_executable(recomp_costume_inject_test costume_inject.c d3d_draw_model.c costume_inject_test.c)
add_test(NAME recomp-runtime-costume-inject COMMAND recomp_costume_inject_test)
if(NOT MSVC)
    foreach(_suit_test recomp_suit_recipe_test recomp_suit_refit_test recomp_suit_joints_test recomp_suit_skirt_test recomp_suit_chain_test recomp_costume_pose_test recomp_costume_inject_test)
        target_link_libraries(${_suit_test} PRIVATE m)
    endforeach()
endif()
add_executable(recomp_combo_hud_test combo_hud.c frame_data.c frame_data_view.c frame_meter.c overlay_hud.c combo_hud_test.c)
add_test(NAME recomp-runtime-combo-hud COMMAND recomp_combo_hud_test)
add_executable(recomp_game_hud_text_test game_hud_text.c game_hud_text_test.c)
add_test(NAME recomp-runtime-game-hud-text COMMAND recomp_game_hud_text_test)
if(NOT MSVC)
    target_link_libraries(recomp_combo_hud_test PRIVATE m)
endif()
add_executable(recomp_frame_meter_test frame_meter.c frame_meter_test.c)
add_test(NAME recomp-runtime-frame-meter COMMAND recomp_frame_meter_test)
add_executable(recomp_hold_feedback_test hold_feedback.c overlay_hud.c hold_feedback_test.c)
add_test(NAME recomp-runtime-hold-feedback COMMAND recomp_hold_feedback_test)
add_executable(recomp_ko_replay_test ko_replay.c ko_replay_test.c)
add_test(NAME recomp-runtime-ko-replay COMMAND recomp_ko_replay_test)
add_executable(recomp_spectator_stage_test spectator_stage.c spectator_stage_test.c)
add_test(NAME recomp-runtime-spectator-stage COMMAND recomp_spectator_stage_test)
add_executable(recomp_pc_settings_store_test pc_settings_store.cpp settings_file.cpp pc_settings_store_test.cpp)
add_test(NAME recomp-runtime-pc-settings-store COMMAND recomp_pc_settings_store_test)

add_executable(recomp_d3d8_state_test d3d8_state_adapter.c d3d8_state_adapter_test.c xdk5849_config.c
    d3d_light_model.c d3d_vertex_shader_model.c d3d_render_state_model.c)
add_test(NAME recomp-runtime-d3d8-state COMMAND recomp_d3d8_state_test)
add_executable(recomp_d3d8_resource_test d3d8_resource_adapter.c d3d_texture_model.c xdk5849_config.c
    d3d8_resource_adapter_test.c)
add_test(NAME recomp-runtime-d3d8-resource COMMAND recomp_d3d8_resource_test)
add_executable(recomp_d3d8_draw_test d3d8_draw_adapter.c d3d8_draw_adapter_test.c xdk5849_config.c
    d3d_draw_model.c d3d_texture_model.c d3d_render_state_model.c d3d_vertex_shader_model.c)
add_test(NAME recomp-runtime-d3d8-draw COMMAND recomp_d3d8_draw_test)
add_executable(recomp_d3d_light_test d3d_light_model.c d3d_light_model_test.c)
add_test(NAME recomp-runtime-d3d-light COMMAND recomp_d3d_light_test)
add_executable(recomp_d3d_vertex_declaration_test
    d3d_vertex_shader_model.c d3d_vertex_shader_model_test.c)
add_test(NAME recomp-runtime-d3d-vertex-declaration COMMAND recomp_d3d_vertex_declaration_test)
# The draw shader's constants are shared by both presenters, so this test
# builds the shader source without a graphics device and runs on every platform.
add_executable(recomp_d3d_draw_shader_test d3d_draw_shader.cpp d3d_vertex_program.cpp
    d3d_draw_model.c d3d_draw_shader_test.cpp)
add_test(NAME recomp-runtime-d3d-draw-shader COMMAND recomp_d3d_draw_shader_test)
add_executable(recomp_d3d_smooth_normals_test d3d_smooth_normals.cpp d3d_smooth_normals_test.cpp)
add_test(NAME recomp-runtime-d3d-smooth-normals COMMAND recomp_d3d_smooth_normals_test)
add_executable(recomp_d3d_shadow_test d3d_shadow_test.cpp d3d_draw_model.c d3d_presenter_capture.cpp)
add_test(NAME recomp-runtime-d3d-shadow COMMAND recomp_d3d_shadow_test)
add_executable(recomp_d3d_ssgi_test d3d_ssgi_test.cpp)
add_test(NAME recomp-runtime-d3d-ssgi COMMAND recomp_d3d_ssgi_test)
if(NOT MSVC)
    target_link_libraries(recomp_manual_test PRIVATE m)
    target_link_libraries(recomp_pc_settings_test PRIVATE m)
    target_link_libraries(recomp_ko_replay_test PRIVATE m)
    target_link_libraries(recomp_tag_stage_test PRIVATE m)
    target_link_libraries(recomp_menu_quit_test PRIVATE m)
    target_link_libraries(recomp_menu_categories_test PRIVATE m)
    target_link_libraries(recomp_fight_menu_test PRIVATE m)
    target_link_libraries(recomp_model_test PRIVATE m)
    target_link_libraries(recomp_d3d8_adapter_test PRIVATE m)
    target_link_libraries(recomp_d3d8_state_test PRIVATE m)
    target_link_libraries(recomp_d3d8_draw_test PRIVATE m)
    target_link_libraries(recomp_d3d_light_test PRIVATE m)
    target_link_libraries(recomp_d3d_draw_shader_test PRIVATE m)
    target_link_libraries(recomp_game_hud_text_test PRIVATE m)
endif()

add_executable(recomp_xbox_adpcm_test xbox_adpcm.c xbox_adpcm_test.c)
add_test(NAME recomp-runtime-xbox-adpcm COMMAND recomp_xbox_adpcm_test)

add_executable(recomp_movie_color_test movie_color_model.c movie_color_model_test.c)
add_test(NAME recomp-runtime-movie-color COMMAND recomp_movie_color_test)

add_executable(recomp_adx_decoder_test adx_decoder.c adx_decoder_test.c)
add_test(NAME recomp-runtime-adx-decoder COMMAND recomp_adx_decoder_test)
add_executable(recomp_adx_encoder_test adx_encoder.c adx_decoder.c adx_encoder_test.c)
add_test(NAME recomp-runtime-adx-encoder COMMAND recomp_adx_encoder_test)
if(NOT MSVC)
    target_link_libraries(recomp_adx_encoder_test PRIVATE m)
endif()

# Mods (mod_loader.c) and the ADX encoder that turns their WAVs, and DOA4's
# music for tools/import_soundtrack.py, into the game's ADX.
add_executable(recomp_mod_loader_test mod_loader.c costume_manifest.c adx_encoder.c adx_decoder.c mod_loader_test.c)
add_test(NAME recomp-runtime-mod-loader COMMAND recomp_mod_loader_test)
add_executable(recomp_jukebox_test jukebox_test.c user_music.cpp mod_loader.c costume_manifest.c adx_encoder.c adx_decoder.c)
if(WIN32)
    target_link_libraries(recomp_jukebox_test PRIVATE ${RECOMP_MEDIA_FOUNDATION})
endif()
add_test(NAME recomp-runtime-jukebox COMMAND recomp_jukebox_test)
add_executable(recomp_jukebox_toast_test jukebox_toast_test.c overlay_text.c)
add_test(NAME recomp-runtime-jukebox-toast COMMAND recomp_jukebox_toast_test)
if(NOT MSVC)
    target_link_libraries(recomp_mod_loader_test PRIVATE m)
    target_link_libraries(recomp_jukebox_test PRIVATE m)
endif()

add_executable(recomp_sfd_format_test sfd_format.c sfd_format_test.c)
add_test(NAME recomp-runtime-sfd-format COMMAND recomp_sfd_format_test)

add_executable(recomp_dsound_hrtf_test dsound_hrtf.c dsound_hrtf_test.c)
if(NOT MSVC)
    target_link_libraries(recomp_dsound_hrtf_test PRIVATE m)
endif()
add_test(NAME recomp-runtime-dsound-hrtf COMMAND recomp_dsound_hrtf_test)

add_executable(recomp_dsound_buffer_test dsound_buffer_model.c dsound_buffer_model_test.c)
add_test(NAME recomp-runtime-dsound-buffer COMMAND recomp_dsound_buffer_test)
add_executable(recomp_dsound_device_test dsound_device_model.c dsound_device_model_test.c)
add_test(NAME recomp-runtime-dsound-device COMMAND recomp_dsound_device_test)
add_executable(recomp_dsound_api_test dsound_api_adapter.c dsound_device_model.c dsound_api_adapter_test.c xdk5849_config.c)
add_test(NAME recomp-runtime-dsound-api COMMAND recomp_dsound_api_test)
add_executable(recomp_dsound_buffer_api_test dsound_buffer_adapter.c dsound_buffer_adapter_test.c xdk5849_config.c
    dsound_buffer_model.c dsound_hrtf.c xbox_adpcm.c)
target_compile_definitions(recomp_dsound_buffer_api_test PRIVATE RECOMP_DSOUND_TEST_CLOCK)
add_test(NAME recomp-runtime-dsound-buffer-api COMMAND recomp_dsound_buffer_api_test)
add_executable(recomp_effects_image_test dsound_effects_image.c dsound_effects_image_test.c)
add_test(NAME recomp-runtime-effects-image COMMAND recomp_effects_image_test)
add_executable(recomp_effects_api_test dsound_effects_adapter.c dsound_effects_image.c dsound_effects_adapter_test.c xdk5849_config.c)
add_test(NAME recomp-runtime-effects-api COMMAND recomp_effects_api_test)
add_executable(recomp_dsound_mix_test dsound_mix_model.c dsound_mix_model_test.c)
add_test(NAME recomp-runtime-dsound-mix COMMAND recomp_dsound_mix_test)
target_sources(recomp_dsound_buffer_api_test PRIVATE dsound_mix_model.c)
if(NOT MSVC)
    target_link_libraries(recomp_dsound_mix_test PRIVATE m)
    target_link_libraries(recomp_dsound_buffer_api_test PRIVATE m)
endif()

add_executable(recomp_save_transaction_test save_transaction.cpp save_transaction_test.cpp)
add_test(NAME recomp-runtime-save-transaction COMMAND recomp_save_transaction_test)

add_executable(recomp_controller_settings_test controller_settings.cpp settings_file.cpp controller_settings_test.cpp)
add_test(NAME recomp-runtime-controller-settings COMMAND recomp_controller_settings_test)

add_executable(recomp_input_adapter_test input_adapter.c input_model.c input_adapter_test.c xdk5849_config.c
    runtime.c stop_report.c kernel_ordinals.c apu_model.c ohci_model.c)
add_test(NAME recomp-runtime-input-adapter COMMAND recomp_input_adapter_test)

add_executable(recomp_voice_adapter_test input_adapter.c input_model.c xdk5849_config.c
    doa1u_sdk_config.c xmo_queue.c xvoice_adapter.c xvoice_menu_doa2u.c dsound_stream_adapter.c
    voice_adapter_test.c)
add_test(NAME recomp-runtime-voice-adapter COMMAND recomp_voice_adapter_test)

# The Voice Mask vocoder, and the Opus voice engine against a scripted guest,
# transport and microphone. The second run is RECOMP_VOICE_CODEC=xhv.
add_executable(recomp_voice_mask_test voice_mask_dsp.c voice_mask_test.c)
add_test(NAME recomp-runtime-voice-mask COMMAND recomp_voice_mask_test)
add_executable(recomp_live_voice_test live_voice.c voice_mask_dsp.c xdk5849_config.c
    doa1u_sdk_config.c live_voice_test.c)
target_link_libraries(recomp_live_voice_test PRIVATE opus)
add_test(NAME recomp-runtime-live-voice COMMAND recomp_live_voice_test)
set_tests_properties(recomp-runtime-live-voice PROPERTIES ENVIRONMENT "RECOMP_VOICE_VOLUME=50")
add_test(NAME recomp-runtime-live-voice-volume COMMAND recomp_live_voice_test volume)
add_test(NAME recomp-runtime-live-voice-xhv COMMAND recomp_live_voice_test xhv)
set_tests_properties(recomp-runtime-live-voice-xhv PROPERTIES ENVIRONMENT "RECOMP_VOICE_CODEC=xhv")
if(NOT MSVC)
    target_link_libraries(recomp_voice_mask_test PRIVATE m)
    target_link_libraries(recomp_live_voice_test PRIVATE m)
endif()
# Voice Chat's microphone state on SDL's dummy audio driver; the other two
# runs are RECOMP_VOICE=0 and RECOMP_VOICE=1.
if(WIN32 OR SDL3_FOUND)
    add_executable(recomp_voice_capture_test voice_capture_sdl.cpp voice_capture_test.cpp)
    recomp_use_sdl3(recomp_voice_capture_test)
    add_test(NAME recomp-runtime-voice-capture COMMAND recomp_voice_capture_test)
    add_test(NAME recomp-runtime-voice-capture-off COMMAND recomp_voice_capture_test off)
    set_tests_properties(recomp-runtime-voice-capture-off PROPERTIES ENVIRONMENT "RECOMP_VOICE=0")
    add_test(NAME recomp-runtime-voice-capture-on COMMAND recomp_voice_capture_test on)
    set_tests_properties(recomp-runtime-voice-capture-on PROPERTIES ENVIRONMENT "RECOMP_VOICE=1")
endif()

add_executable(recomp_input_pulse_source_test input_pulse_source.c input_pulse_source_test.c)
target_compile_definitions(recomp_input_pulse_source_test PRIVATE RECOMP_INPUT_PULSE_SOURCE_STANDALONE)
add_test(NAME recomp-runtime-input-pulses COMMAND recomp_input_pulse_source_test)
endif() # RECOMP_BUILD_TESTS

add_library(recomp_keyboard STATIC input_keyboard_win32.c)
if(RECOMP_BUILD_TESTS)
add_executable(recomp_input_host_test input_host_win32.c input_bindings.c rebind.cpp settings_file.cpp input_host_win32_test.c)
target_compile_definitions(recomp_input_host_test PRIVATE RECOMP_INPUT_TEST_FOCUSED RECOMP_INPUT_TEST_PAD_TYPE)
target_link_libraries(recomp_input_host_test PRIVATE recomp_keyboard)
recomp_use_sdl3(recomp_input_host_test)
if(WIN32)
    target_link_libraries(recomp_input_host_test PRIVATE user32)
    add_test(NAME recomp-runtime-input-host-sdl COMMAND recomp_input_host_test)
elseif(SDL3_FOUND)
    add_test(NAME recomp-runtime-input-host-sdl COMMAND recomp_input_host_test)
endif()
if(TEST recomp-runtime-input-host-sdl)
    add_test(NAME recomp-runtime-input-host-keymap COMMAND recomp_input_host_test keymap)
    set_tests_properties(recomp-runtime-input-host-keymap PROPERTIES
        ENVIRONMENT "RECOMP_TEST_FOCUSED=1")
    add_test(NAME recomp-runtime-input-host-pad-sets COMMAND recomp_input_host_test sets)
    add_test(NAME recomp-runtime-input-host-ports COMMAND recomp_input_host_test ports)
    add_test(NAME recomp-runtime-input-host-menu-keys COMMAND recomp_input_host_test menus)
    set_tests_properties(recomp-runtime-input-host-menu-keys PROPERTIES
        ENVIRONMENT "RECOMP_TEST_FOCUSED=1")
    add_executable(recomp_costume_menu_test costume_menu.c costume_accessory.c costume_teams.c input_host_win32.c input_bindings.c overlay_text.c costume_menu_test.c)
    target_compile_definitions(recomp_costume_menu_test PRIVATE RECOMP_INPUT_TEST_FOCUSED)
    target_link_libraries(recomp_costume_menu_test PRIVATE recomp_keyboard)
    recomp_use_sdl3(recomp_costume_menu_test)
    if(WIN32)
        target_link_libraries(recomp_costume_menu_test PRIVATE user32)
    endif()
    add_test(NAME recomp-runtime-costume-menu COMMAND recomp_costume_menu_test)
    set_tests_properties(recomp-runtime-costume-menu PROPERTIES
        ENVIRONMENT "RECOMP_TEST_FOCUSED=1")
endif()
endif() # RECOMP_BUILD_TESTS
if(WIN32)
    add_library(recomp_audio STATIC audio_output_xaudio2.cpp audio_xtalk_xapo.cpp
        audio_capture_xapo.cpp dsound_hrtf.c voice_capture_sdl.cpp)
    target_include_directories(recomp_audio PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
    recomp_use_sdl3(recomp_audio)
    # mingw-w64 names the Windows 10 XAudio2 import library xaudio2_9.
    set(RECOMP_XAUDIO2 $<IF:$<BOOL:${MINGW}>,xaudio2_9,xaudio2>)
    target_link_libraries(recomp_audio PUBLIC ${RECOMP_XAUDIO2} ole32)
    if(MSVC)
        target_link_libraries(recomp_audio PUBLIC xapobase)
    endif()
    if(RECOMP_BUILD_TESTS)
        add_executable(recomp_audio_output_test audio_output_xaudio2_test.cpp
            audio_xtalk_xapo.cpp dsound_hrtf.c)
        target_link_libraries(recomp_audio_output_test PRIVATE ole32)
        add_test(NAME recomp-runtime-audio-output COMMAND recomp_audio_output_test)
        # CXAPOBase (the audio recorder) and the SDK reverb reference exist only with MSVC.
        if(MSVC)
            add_executable(recomp_audio_capture_test audio_capture_xapo_test.cpp)
            target_link_libraries(recomp_audio_capture_test PRIVATE xapobase)
            add_test(NAME recomp-runtime-audio-capture COMMAND recomp_audio_capture_test)
            add_executable(recomp_audio_host_test audio_output_xaudio2_host_test.cpp)
            target_sources(recomp_audio_host_test PRIVATE audio_xtalk_xapo.cpp dsound_hrtf.c)
            target_link_libraries(recomp_audio_host_test PRIVATE xaudio2 xapobase ole32)
            if(RECOMP_NATIVE_AUDIO_TEST)
                add_test(NAME recomp-runtime-audio-host COMMAND recomp_audio_host_test)
                set_tests_properties(recomp-runtime-audio-host PROPERTIES TIMEOUT 10)
            endif()
            add_executable(recomp_xaudio2_reverb_test xaudio2_reverb_test.cpp)
            add_test(NAME recomp-runtime-xaudio2-reverb COMMAND recomp_xaudio2_reverb_test)
        endif()
    endif()
else()
    add_library(recomp_audio STATIC audio_output_sdl.cpp audio_reverb.cpp dsound_hrtf.c voice_capture_sdl.cpp)
    target_include_directories(recomp_audio PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
    recomp_use_sdl3(recomp_audio)
    if(RECOMP_BUILD_TESTS)
        add_executable(recomp_audio_output_test audio_output_sdl_test.cpp)
        target_link_libraries(recomp_audio_output_test PRIVATE recomp_audio)
        recomp_use_sdl3(recomp_audio_output_test)
        if(SDL3_FOUND)
            add_test(NAME recomp-runtime-audio-output COMMAND recomp_audio_output_test)
        endif()
    endif()
endif()
if(RECOMP_BUILD_TESTS)
add_executable(recomp_d3d_vblank_test d3d_vblank.cpp xapi_clock.cpp d3d_vblank_test.cpp)
add_test(NAME recomp-runtime-d3d-vblank COMMAND recomp_d3d_vblank_test)
set_tests_properties(recomp-runtime-d3d-vblank PROPERTIES SKIP_RETURN_CODE 77)
add_executable(recomp_d3d_motion_test d3d_motion_test.cpp)
add_test(NAME recomp-runtime-d3d-motion COMMAND recomp_d3d_motion_test)
add_executable(recomp_xapi_clock_test xapi_clock.cpp xapi_clock_test.cpp)
add_test(NAME recomp-runtime-xapi-clock COMMAND recomp_xapi_clock_test)
add_executable(recomp_synctest_test synctest.c synctest_modules.c synctest_modules_doa2u.c
    game_rollback_config.c guest_snapshot.c synctest_test.c)
add_test(NAME recomp-runtime-synctest COMMAND recomp_synctest_test)
add_executable(recomp_rollback_test rollback.c rollback_test.c)
add_test(NAME recomp-runtime-rollback COMMAND recomp_rollback_test)
add_executable(recomp_netplay_test netplay.c netplay_names.c rollback.c netplay_test.c)
if(WIN32)
    target_link_libraries(recomp_netplay_test PRIVATE ws2_32 bcrypt)
endif()
add_test(NAME recomp-runtime-netplay COMMAND recomp_netplay_test)
add_executable(recomp_netplay_profile_test netplay_profile.cpp netplay_profile_test.cpp)
target_link_libraries(recomp_netplay_profile_test PRIVATE recomp_xbe)
add_test(NAME recomp-runtime-netplay-profile COMMAND recomp_netplay_profile_test)

# Native Xbox Live's transport: the game's socket, the matchmaker and every
# peer share one socket, and a bound rollback session rides the same route.
add_executable(recomp_live_transport_test netplay.c netplay_names.c rollback.c live_transport.c live_portmap.c
    live_portmap_net.c live_portmap_upnp.c live_game_datagram.c xdk5849_config.c doa1u_sdk_config.c
    live_transport_test.c)
if(WIN32)
    target_link_libraries(recomp_live_transport_test PRIVATE ws2_32 bcrypt iphlpapi)
endif()
add_test(NAME recomp-runtime-live-transport COMMAND recomp_live_transport_test)

# Automatic UDP port mapping (PCP -> NAT-PMP -> UPnP IGD) over loopback stubs.
add_executable(recomp_live_portmap_test live_portmap.c live_portmap_net.c live_portmap_upnp.c live_portmap_test.c)
if(WIN32)
    target_link_libraries(recomp_live_portmap_test PRIVATE ws2_32 bcrypt iphlpapi)
endif()
add_test(NAME recomp-runtime-live-portmap COMMAND recomp_live_portmap_test)

# Ed25519 and SHA-512 against RFC 8032's vectors, which the Live identity signs with.
add_executable(recomp_ed25519_test ed25519.c ed25519_test.c)
add_test(NAME recomp-runtime-ed25519 COMMAND recomp_ed25519_test)

# The Live identity: the secret file, the proof and XUID it gives, and a name
# left in the storage folder by an interrupted run.
add_executable(recomp_live_identity_test live_identity.c ed25519.c live_identity_test.c ../xbe/sha.cpp)
target_include_directories(recomp_live_identity_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../xbe")
if(WIN32)
    target_link_libraries(recomp_live_identity_test PRIVATE bcrypt)
endif()
add_test(NAME recomp-runtime-live-identity COMMAND recomp_live_identity_test)

# WP3: the Live matchmaker client (tools/matchmaker.py's kinds 12..33) and the
# identity it logs on with. The transport is WP2's; this test stands in for it
# and checks every kind against tools/live_vectors.json, which the Python
# tests hold to the same bytes. The in-memory backend (live_backend.h's vtable)
# is compiled here too, so its leader pages and session bookkeeping stay built
# and checked before live_xapi.c links them.
add_executable(recomp_live_client_test live_client.c live_tv_wire.c live_identity.c ed25519.c
    live_backend.c live_backend_local.c live_client_test.c)
target_include_directories(recomp_live_client_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../xbe")
target_link_libraries(recomp_live_client_test PRIVATE recomp_xbe)
add_test(NAME recomp-runtime-live-client COMMAND recomp_live_client_test
    "${CMAKE_CURRENT_SOURCE_DIR}/../tools/live_vectors.json")

# WP4, rollback for Live fights: the stop bit, the fight-only hash ranges, the
# player index and the fight hooks, over fake guest pages. netplay_session.cpp
# and the game's own bodies are stubbed inside the test.
add_executable(recomp_live_fight_test live_fight_rules.c live_fight.c fighter_shadow.c live_match_setup.c game_state.c
    game_rollback_config.c guest_snapshot.c live_fight_test.c)
if(NOT MSVC)
    target_link_libraries(recomp_live_fight_test PRIVATE m)
endif()
add_test(NAME recomp-runtime-live-fight COMMAND recomp_live_fight_test)

add_executable(recomp_doa1u_live_fight_test live_fight_rules.c doa1u_live_fight.c game_state.c
    game_rollback_config.c doa1u_rollback_config.c guest_snapshot.c doa1u_live_fight_test.c)
add_test(NAME recomp-runtime-doa1u-live-fight COMMAND recomp_doa1u_live_fight_test)

add_executable(recomp_netplay_desync_dump_test netplay_desync_dump.cpp guest_snapshot.c live_fight_rules.c
    game_rollback_config.c netplay_desync_dump_test.cpp)
add_test(NAME recomp-runtime-netplay-desync-dump COMMAND recomp_netplay_desync_dump_test)

# Which costumes and which Christie two Live players share, over a faked other runner.
add_executable(recomp_live_costumes_test live_costumes.c live_costumes_test.c)
add_test(NAME recomp-runtime-live-costumes COMMAND recomp_live_costumes_test)

# DOA TV: slotless public lobby spectating, shadow-host datagrams, waitlist and publisher gating.
add_executable(recomp_live_tv_test live_tv.c live_tv_input.c live_tv_shadow.c live_game_datagram.c live_backend.c
    netplay_names.c xdk5849_config.c game_state.c game_rollback_config.c overlay_text.c live_tv_test.c)
add_test(NAME recomp-runtime-live-tv COMMAND recomp_live_tv_test)

# WP4, rollback for Live fights: the session itself (netplay_session.cpp) over a
# fake guest RAM, driven through the frame-boundary hook. The runner, presenter
# and transport are stubbed; the rollback route is an in-memory queue.
add_executable(recomp_netplay_session_test netplay_session.cpp netplay_desync_dump.cpp rollback.c netplay.c
    live_fight_rules.c game_rollback_config.c synctest.c guest_snapshot.c fighter_shadow.c netplay_session_test.cpp)
if(WIN32)
    target_link_libraries(recomp_netplay_session_test PRIVATE ws2_32 bcrypt)
endif()
add_test(NAME recomp-runtime-netplay-session COMMAND recomp_netplay_session_test)

# The Live log's screen read (game_state.c) over a synthetic guest RAM.
add_executable(recomp_game_state_test game_state.c game_rollback_config.c game_state_test.c)
add_test(NAME recomp-runtime-game-state COMMAND recomp_game_state_test)
add_executable(recomp_milestones_test milestones.c game_state.c game_rollback_config.c
    synctest.c guest_snapshot.c milestones_test.c)
add_test(NAME recomp-runtime-milestones COMMAND recomp_milestones_test)

# Discord's IPC frames against a synthetic client on a private pipe.
add_executable(recomp_discord_presence_test discord_presence_test.cpp)
add_test(NAME recomp-runtime-discord-presence COMMAND recomp_discord_presence_test)
endif() # RECOMP_BUILD_TESTS

# One x87 transcendental implementation for every host (portable_math.h).
add_library(recomp_portable_math STATIC
    musl_math/sin.c musl_math/cos.c musl_math/tan.c musl_math/__sin.c musl_math/__cos.c musl_math/__tan.c
    musl_math/__rem_pio2.c musl_math/__rem_pio2_large.c musl_math/atan.c musl_math/atan2.c
    musl_math/log2.c musl_math/log1p.c musl_math/expm1.c)
target_include_directories(recomp_portable_math PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
if(NOT WIN32)
    target_link_libraries(recomp_portable_math PUBLIC m)
endif()
if(RECOMP_BUILD_TESTS)
add_executable(recomp_portable_math_test portable_math_test.c)
target_link_libraries(recomp_portable_math_test PRIVATE recomp_portable_math)
add_test(NAME recomp-runtime-portable-math COMMAND recomp_portable_math_test)
add_test(NAME recomp-runtime-unpaced COMMAND "${CMAKE_COMMAND}" -E env
    RECOMP_UNPACED=1 "$<TARGET_FILE:recomp_d3d_vblank_test>")
add_executable(recomp_d3d_capture_test d3d_presenter_capture_test.cpp d3d_presenter_capture.cpp)
add_test(NAME recomp-runtime-d3d-capture COMMAND recomp_d3d_capture_test)
add_executable(recomp_d3d_window_events_test d3d_window_events_test.cpp)
if(WIN32)
    target_link_libraries(recomp_d3d_window_events_test PRIVATE user32)
endif()
add_test(NAME recomp-runtime-d3d-window-events COMMAND recomp_d3d_window_events_test)
add_executable(recomp_d3d_capture_line_batch_test d3d_capture_line_batch_test.cpp d3d_presenter_capture.cpp)
add_test(NAME recomp-runtime-d3d-capture-line-batch COMMAND recomp_d3d_capture_line_batch_test)
add_executable(recomp_d3d_interp_test d3d_interp_test.cpp d3d_interp.cpp d3d_interp_math.cpp
    d3d_interp_pacing.cpp d3d_interp_runner.cpp d3d_presenter_capture.cpp d3d_draw_model.c)
add_test(NAME recomp-runtime-d3d-interp COMMAND recomp_d3d_interp_test)
add_executable(recomp_d3d_interp_pacing_test d3d_interp_pacing_test.cpp d3d_interp.cpp d3d_interp_math.cpp
    d3d_interp_pacing.cpp d3d_interp_runner.cpp d3d_presenter_capture.cpp d3d_draw_model.c)
add_test(NAME recomp-runtime-d3d-interp-pacing COMMAND recomp_d3d_interp_pacing_test)
endif() # RECOMP_BUILD_TESTS
# The draw shader and constants are shared; the rest of the presenter is
# Direct3D 11 on Windows and SDL_GPU elsewhere. Windows also builds the SDL_GPU
# presenter as its Vulkan renderer.
set(RECOMP_PRESENTER_SHARED d3d_draw_shader.cpp d3d_vertex_program.cpp d3d_draw_model.c
    d3d_smooth_normals.cpp
    d3d_texture_model.c d3d_vblank.cpp d3d_shader_cache.cpp d3d_interp.cpp d3d_interp_math.cpp
    d3d_interp_pacing.cpp d3d_interp_runner.cpp)
# Both presenters draw the runtime's overlays, chat and save screenshots.
add_library(recomp_live_chat STATIC live_chat.c live_mute.cpp settings_file.cpp host_notice.c netplay_names.c)
target_include_directories(recomp_live_chat PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(recomp_live_chat PUBLIC recomp_keyboard)
if(RECOMP_BUILD_TESTS)
add_executable(recomp_live_chat_test live_chat_test.c)
target_link_libraries(recomp_live_chat_test PRIVATE recomp_live_chat)
add_test(NAME recomp-runtime-live-chat COMMAND recomp_live_chat_test)
add_executable(recomp_host_notice_test host_notice_test.c)
target_link_libraries(recomp_host_notice_test PRIVATE recomp_live_chat)
add_test(NAME recomp-runtime-host-notice COMMAND recomp_host_notice_test)
endif() # RECOMP_BUILD_TESTS
set(RECOMP_PRESENTER_SHARED ${RECOMP_PRESENTER_SHARED} overlay_imgui_panel.cpp
    overlay_hud_draw.cpp overlay_hud_frame_data.cpp overlay_hud_netplay.cpp
    overlay_stage_select.c overlay_stage_select_draw.cpp
    stage_select_voronoi.c stage_select_atlas.cpp
    overlay_text.c overlay_hud.c screenshot.c)
if(WIN32)
    # Compile the presenter files shared by Direct3D 11 and SDL_GPU once.
    # d3d_presenter_thread.cpp stays per presenter because SDL_GPU compiles it
    # with RECOMP_PRESENTER_SDL_GPU, which selects its backend hooks.
    add_library(recomp_d3d_presenter_common OBJECT
        d3d_presenter_capture.cpp ${RECOMP_PRESENTER_SHARED})
    target_include_directories(recomp_d3d_presenter_common PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}" "${imgui_SOURCE_DIR}")
    option(RECOMP_ENABLE_RTGI "Build optional DXR 1.1 RTGI backend for the Direct3D 11 presenter" ON)
    if(RECOMP_ENABLE_RTGI)
        # Prebuilt DXC under SDL_shadercross sits ~150 chars below the binary dir,
        # pushing dxc.exe's sibling dxcompiler.dll past Windows MAX_PATH (260).
        # Stage dxc.exe and its DLLs in a short build-dir folder first.
        set(_rtgi_dxc_dir "${CMAKE_CURRENT_BINARY_DIR}/dxc")
        if(EXISTS "${_dxc_dir}/bin/x64/dxc.exe")
            file(MAKE_DIRECTORY "${_rtgi_dxc_dir}")
            foreach(_dxc_file IN ITEMS dxc.exe dxcompiler.dll dxil.dll)
                set(_dxc_src "${_dxc_dir}/bin/x64/${_dxc_file}")
                set(_dxc_dst "${_rtgi_dxc_dir}/${_dxc_file}")
                if(EXISTS "${_dxc_src}" AND
                        (NOT EXISTS "${_dxc_dst}" OR "${_dxc_src}" IS_NEWER_THAN "${_dxc_dst}"))
                    file(REMOVE "${_dxc_dst}")
                    file(CREATE_LINK "${_dxc_src}" "${_dxc_dst}" COPY_ON_ERROR)
                endif()
            endforeach()
        endif()
        find_program(RECOMP_DXC_EXECUTABLE NAMES dxc
            HINTS "${_rtgi_dxc_dir}" "${_dxc_dir}/bin/x64")
        if(NOT RECOMP_DXC_EXECUTABLE)
            message(STATUS "RTGI disabled: DXC executable not found")
        endif()
    endif()
    add_library(recomp_d3d_presenter STATIC
        d3d_presenter_d3d11.cpp d3d_dlaa.cpp d3d_presenter_thread.cpp overlay_d3d11.cpp
        $<TARGET_OBJECTS:recomp_d3d_presenter_common>)
    target_include_directories(recomp_d3d_presenter PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
    if(RECOMP_ENABLE_RTGI AND RECOMP_DXC_EXECUTABLE)
        set(_rtgi_dxc "${RECOMP_DXC_EXECUTABLE}")
        if(_rtgi_dxc STREQUAL "${_dxc_dir}/bin/x64/dxc.exe" AND EXISTS "${_rtgi_dxc_dir}/dxc.exe")
            set(_rtgi_dxc "${_rtgi_dxc_dir}/dxc.exe")
        endif()
        set(_rtgi_headers)
        foreach(_stage IN ITEMS Trace Temporal Spatial Reflect)
            string(TOLOWER "${_stage}" _name)
            set(_header "${CMAKE_CURRENT_BINARY_DIR}/rtgi_${_name}_shader.h")
            add_custom_command(OUTPUT "${_header}"
                COMMAND "${_rtgi_dxc}" -T cs_6_5 -E ${_name}Main -WX -O3
                    -Fh "${_header}" -Vn kRtgi${_stage}Shader
                    "${CMAKE_CURRENT_SOURCE_DIR}/d3d_rtgi.hlsl"
                DEPENDS d3d_rtgi.hlsl "${_rtgi_dxc}"
                VERBATIM)
            list(APPEND _rtgi_headers "${_header}")
        endforeach()
        add_custom_target(recomp_rtgi_shaders DEPENDS ${_rtgi_headers})
        target_sources(recomp_d3d_presenter PRIVATE d3d_rtgi.cpp d3d_rtgi_capture.cpp)
        add_dependencies(recomp_d3d_presenter recomp_rtgi_shaders)
        target_include_directories(recomp_d3d_presenter PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
        target_compile_definitions(recomp_d3d_presenter PRIVATE RECOMP_RTGI)
        target_link_libraries(recomp_d3d_presenter PUBLIC d3d12)
        add_executable(recomp_d3d_rtgi_test d3d_rtgi_test.cpp d3d_rtgi.cpp d3d_rtgi_capture.cpp d3d_draw_model.c
            d3d_texture_model.c)
        add_dependencies(recomp_d3d_rtgi_test recomp_rtgi_shaders)
        target_include_directories(recomp_d3d_rtgi_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
        target_link_libraries(recomp_d3d_rtgi_test PRIVATE recomp_texture_pack d3d11 d3d12 d3dcompiler dxgi)
        recomp_use_sdl3(recomp_d3d_rtgi_test)
        add_test(NAME recomp-runtime-d3d-rtgi COMMAND recomp_d3d_rtgi_test)
        set_tests_properties(recomp-runtime-d3d-rtgi PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
    endif()
    # screenshot.c asks the shell for the Pictures folder.
    target_link_libraries(recomp_d3d_presenter PUBLIC d3d11 d3dcompiler dxgi user32 shell32 ole32 uuid
        recomp_keyboard recomp_live_chat recomp_imgui)
    set(_sdl_gpu_presenter recomp_d3d_presenter_vulkan)
    # Vulkan runs on the Direct3D 11 presenter's worker thread; macOS keeps its window on the main thread.
    set(_sdl_gpu_shared d3d_presenter_thread.cpp $<TARGET_OBJECTS:recomp_d3d_presenter_common>)
else()
    set(_sdl_gpu_presenter recomp_d3d_presenter)
    set(_sdl_gpu_shared d3d_presenter_inline.cpp d3d_presenter_capture.cpp ${RECOMP_PRESENTER_SHARED})
endif()
add_library(${_sdl_gpu_presenter} STATIC
    d3d_presenter_sdl_gpu.cpp d3d_shader_compiler.cpp overlay_sdl_gpu.cpp
    ${_sdl_gpu_shared})
target_include_directories(${_sdl_gpu_presenter} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(${_sdl_gpu_presenter} PUBLIC recomp_keyboard recomp_live_chat)
# Tests tell the SDL_GPU presenter from the Direct3D 11 one.
target_compile_definitions(${_sdl_gpu_presenter} PUBLIC RECOMP_PRESENTER_SDL_GPU)
if(TARGET recomp_imgui)
    target_link_libraries(${_sdl_gpu_presenter} PUBLIC recomp_imgui)
endif()
# xBRZ by Zenju (GPL-3.0; see NOTICE) redraws the game's 2D art larger once
# per texture (texture_upscale.cpp). PPSSPP keeps a copy in ext/xbrz; the
# build fetches it at one revision and patches out PPSSPP's own config header.
set(_xbrz_url https://raw.githubusercontent.com/hrydgard/ppsspp/9f286ee4ca1093ba7ad3541d9c66b68fbeda0f23/ext/xbrz)
set(_xbrz_dir "${CMAKE_CURRENT_BINARY_DIR}/xbrz")
recomp_download_verified("${_xbrz_url}/xbrz.cpp" "${CMAKE_CURRENT_BINARY_DIR}/xbrz_upstream.cpp"
    "35283301d48ff518c8394c674195d086325697a51bf4d72213e636f1df213c7e")
recomp_download_verified("${_xbrz_url}/config.h" "${_xbrz_dir}/config.h"
    "bbb7d3ab1c25851673a71c126188cc1f02dc483819f04af8a8241dac71e9fe1a")
recomp_download_verified("${_xbrz_url}/xbrz.h" "${CMAKE_CURRENT_BINARY_DIR}/xbrz_upstream.h"
    "f0c59293edf8268abe7e749f017fe84c9ae38303aef2afc3244b2fdba9aeb69c")
include("${CMAKE_CURRENT_SOURCE_DIR}/xbrz_patch.cmake")
recomp_patch_xbrz("${CMAKE_CURRENT_BINARY_DIR}/xbrz_upstream.h" "${_xbrz_dir}/xbrz.h")
recomp_patch_xbrz_cpp("${CMAKE_CURRENT_BINARY_DIR}/xbrz_upstream.cpp" "${_xbrz_dir}/xbrz.cpp")
# One copy serves both renderers (Windows links the Direct3D 11 and Vulkan ones together).
add_library(recomp_texture_upscale STATIC texture_upscale.cpp "${_xbrz_dir}/xbrz.cpp")
target_include_directories(recomp_texture_upscale PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(${_sdl_gpu_presenter} PUBLIC recomp_texture_upscale)
if(WIN32)
    target_link_libraries(recomp_d3d_presenter PUBLIC recomp_texture_upscale)
endif()
set_source_files_properties(texture_upscale.cpp "${_xbrz_dir}/xbrz.cpp" PROPERTIES INCLUDE_DIRECTORIES "${_xbrz_dir}")
if(RECOMP_BUILD_TESTS)
add_executable(recomp_texture_upscale_test texture_upscale.cpp "${_xbrz_dir}/xbrz.cpp" texture_upscale_test.cpp)
target_include_directories(recomp_texture_upscale_test PRIVATE "${_xbrz_dir}")
add_test(NAME recomp-runtime-texture-upscale COMMAND recomp_texture_upscale_test)
endif() # RECOMP_BUILD_TESTS
# Texture packs (texture_pack.cpp): edited images replace a guest texture and
# RECOMP_TEXTURE_DUMP writes dumps, in the same names DOA2U-XBERecomp uses.
add_library(recomp_texture_pack STATIC texture_pack.cpp texture_pack_codec.cpp playstation_buttons.cpp)
target_include_directories(recomp_texture_pack PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(${_sdl_gpu_presenter} PUBLIC recomp_texture_pack)
if(WIN32)
    target_link_libraries(recomp_d3d_presenter PUBLIC recomp_texture_pack)
    target_link_libraries(recomp_texture_pack PUBLIC SDL3::SDL3)
else()
    recomp_use_sdl3(recomp_texture_pack)
endif()
if(RECOMP_BUILD_TESTS AND (WIN32 OR SDL3_FOUND))
    add_executable(recomp_texture_pack_test texture_pack_test.cpp d3d_texture_model.c)
    target_link_libraries(recomp_texture_pack_test PRIVATE recomp_texture_pack)
    recomp_use_sdl3(recomp_texture_pack_test)
    add_test(NAME recomp-runtime-texture-pack COMMAND recomp_texture_pack_test)
    # The PlayStation button art and its private key mapping. The PNG reader
    # needs the swizzle helper d3d_texture_model.c also holds.
    add_executable(recomp_playstation_buttons_test playstation_buttons_test.cpp d3d_texture_model.c)
    target_link_libraries(recomp_playstation_buttons_test PRIVATE recomp_texture_pack)
    recomp_use_sdl3(recomp_playstation_buttons_test)
    add_test(NAME recomp-runtime-playstation-buttons COMMAND recomp_playstation_buttons_test)
    add_executable(recomp_costume_picture_test costume_picture.cpp costume_accessory.c costume_teams.c costume_asset.c suit_refit.c costume_pose.c suit_recipe.c
        suit_joints.c body_joints.c suit_hands.c suit_legs.c suit_skirt.c suit_chain.c
        d3d_draw_model.c d3d_texture_model.c costume_picture_test.cpp)
    target_link_libraries(recomp_costume_picture_test PRIVATE recomp_texture_pack)
    recomp_use_sdl3(recomp_costume_picture_test)
    add_test(NAME recomp-runtime-costume-picture COMMAND recomp_costume_picture_test)
endif()
if(WIN32)
    target_link_libraries(${_sdl_gpu_presenter} PUBLIC SDL3::SDL3 user32)
    # d3d_shader_compiler.cpp turns SPIR-V into DXIL for the Direct3D 12 backend.
    target_link_libraries(${_sdl_gpu_presenter} PRIVATE SDL3_shadercross::SDL3_shadercross-static)
else()
    recomp_use_sdl3(${_sdl_gpu_presenter})
    recomp_use_shader_compiler(${_sdl_gpu_presenter})
endif()
if(RECOMP_BUILD_TESTS)
add_executable(recomp_d3d_presenter_test d3d_presenter_thread_test.cpp xapi_clock.cpp d3d_card_model.c)
target_link_libraries(recomp_d3d_presenter_test PRIVATE recomp_d3d_presenter)
if(NOT WIN32)
    target_sources(recomp_d3d_presenter_test PRIVATE win32_compat.c)
    recomp_use_sdl3(recomp_d3d_presenter_test)
endif()
if(WIN32 OR SDL3_FOUND)
    add_test(NAME recomp-runtime-d3d-presenter COMMAND recomp_d3d_presenter_test)
    # Compiling every boot shader (testPrecompileBootShaders) is most of the run.
    set_tests_properties(recomp-runtime-d3d-presenter PROPERTIES TIMEOUT 300)
endif()
if(WIN32)
    add_executable(recomp_d3d_presenter_vulkan_test d3d_presenter_thread_test.cpp xapi_clock.cpp d3d_card_model.c)
    target_link_libraries(recomp_d3d_presenter_vulkan_test PRIVATE recomp_d3d_presenter_vulkan)
    recomp_use_sdl3(recomp_d3d_presenter_vulkan_test)
    recomp_use_shader_compiler(recomp_d3d_presenter_vulkan_test)
    add_test(NAME recomp-runtime-d3d-presenter-vulkan COMMAND recomp_d3d_presenter_vulkan_test)
    # The two presenter tests share the GPU; side by side they pass their timeouts,
    # which boot shader precompile and 240 fps replay-cache checks make most of.
    set_tests_properties(recomp-runtime-d3d-presenter-vulkan PROPERTIES TIMEOUT 600 SKIP_RETURN_CODE 77
        RESOURCE_LOCK gpu)
    set_tests_properties(recomp-runtime-d3d-presenter PROPERTIES RESOURCE_LOCK gpu)
    # Both presenters' real windows: the title-bar menu's message loop and screenshots.
    add_executable(recomp_d3d_window_test d3d_presenter_window_test.cpp xapi_clock.cpp)
    target_link_libraries(recomp_d3d_window_test PRIVATE recomp_d3d_presenter)
    recomp_use_sdl3(recomp_d3d_window_test)
    add_test(NAME recomp-runtime-d3d-window COMMAND recomp_d3d_window_test)
    add_executable(recomp_d3d_window_vulkan_test d3d_presenter_window_test.cpp xapi_clock.cpp)
    target_link_libraries(recomp_d3d_window_vulkan_test PRIVATE recomp_d3d_presenter_vulkan)
    recomp_use_sdl3(recomp_d3d_window_vulkan_test)
    recomp_use_shader_compiler(recomp_d3d_window_vulkan_test)
    add_test(NAME recomp-runtime-d3d-window-vulkan COMMAND recomp_d3d_window_vulkan_test)
    set_tests_properties(recomp-runtime-d3d-window recomp-runtime-d3d-window-vulkan
        PROPERTIES TIMEOUT 300 SKIP_RETURN_CODE 77 RESOURCE_LOCK gpu)
    # DLAA against a stand-in for NVIDIA's sl.interposer.dll (d3d_dlaa.h).
    add_library(recomp_dlaa_fake SHARED d3d_dlaa_fake.cpp)
    set_target_properties(recomp_dlaa_fake PROPERTIES PREFIX "")
    target_link_libraries(recomp_dlaa_fake PRIVATE d3d11)
    add_executable(recomp_d3d_dlaa_test d3d_dlaa_test.cpp xapi_clock.cpp)
    target_link_libraries(recomp_d3d_dlaa_test PRIVATE recomp_d3d_presenter)
    recomp_use_sdl3(recomp_d3d_dlaa_test)
    add_dependencies(recomp_d3d_dlaa_test recomp_dlaa_fake)
    add_test(NAME recomp-runtime-d3d-dlaa COMMAND recomp_d3d_dlaa_test)
    set_tests_properties(recomp-runtime-d3d-dlaa PROPERTIES TIMEOUT 120 RESOURCE_LOCK gpu)
    # Objects that move on their own; --measure prints what they cost the CPU.
    add_executable(recomp_d3d_motion_objects_test d3d_motion_objects_test.cpp xapi_clock.cpp)
    target_link_libraries(recomp_d3d_motion_objects_test PRIVATE recomp_d3d_presenter)
    recomp_use_sdl3(recomp_d3d_motion_objects_test)
    add_test(NAME recomp-runtime-d3d-motion-objects COMMAND recomp_d3d_motion_objects_test)
    set_tests_properties(recomp-runtime-d3d-motion-objects PROPERTIES TIMEOUT 120 RESOURCE_LOCK gpu)
    add_executable(recomp_d3d_presenter_queue_test d3d_presenter_queue_test.cpp
        d3d_presenter_thread.cpp d3d_presenter_capture.cpp d3d_draw_model.c d3d_interp.cpp d3d_interp_math.cpp
        d3d_interp_pacing.cpp d3d_interp_runner.cpp d3d_vblank.cpp xapi_clock.cpp screenshot.c overlay_hud.c)
    target_include_directories(recomp_d3d_presenter_queue_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(recomp_d3d_presenter_queue_test PRIVATE user32 shell32 ole32 uuid)
    add_test(NAME recomp-runtime-d3d-presenter-queue COMMAND recomp_d3d_presenter_queue_test)
endif()

if(WIN32 OR SDL3_FOUND)
    add_executable(recomp_perf_overlay_test perf_overlay.c perf_overlay_test.c)
    recomp_use_sdl3(recomp_perf_overlay_test)
    add_test(NAME recomp-runtime-perf-overlay COMMAND recomp_perf_overlay_test)
endif()
add_executable(recomp_netplay_stats_test netplay_stats.c overlay_hud.c netplay_stats_test.c)
add_test(NAME recomp-runtime-netplay-stats COMMAND recomp_netplay_stats_test)
if(WIN32 OR SDL3_FOUND)
    add_executable(recomp_free_camera_test free_camera.c free_camera_input.c free_camera_object.c
        free_camera_adapter.c overlay_text.c free_camera_test.c)
    recomp_use_sdl3(recomp_free_camera_test)
    add_test(NAME recomp-runtime-free-camera COMMAND recomp_free_camera_test)
endif()
add_executable(recomp_quit_prompt_test quit_prompt.c quit_prompt_test.c)
add_test(NAME recomp-runtime-quit-prompt COMMAND recomp_quit_prompt_test)
add_executable(recomp_overlay_text_test overlay_text.c overlay_text_test.c)
add_test(NAME recomp-runtime-overlay-text COMMAND recomp_overlay_text_test)
add_executable(recomp_overlay_hud_test overlay_hud.c overlay_hud_test.c)
add_test(NAME recomp-runtime-overlay-hud COMMAND recomp_overlay_hud_test)
if(TARGET recomp_imgui)
    add_executable(recomp_overlay_imgui_panel_test overlay_imgui_panel.cpp
        overlay_hud_draw.cpp overlay_hud_frame_data.cpp overlay_hud_netplay.cpp
        overlay_stage_select.c overlay_stage_select_draw.cpp
        stage_select_voronoi.c stage_select_atlas.cpp
        overlay_text.c overlay_hud.c overlay_imgui_panel_test.cpp)
    target_include_directories(recomp_overlay_imgui_panel_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}")
    if(_recomp_has_roboto_font)
        target_compile_definitions(recomp_overlay_imgui_panel_test PRIVATE RECOMP_HAS_ROBOTO_FONT=1)
    endif()
    target_link_libraries(recomp_overlay_imgui_panel_test PRIVATE recomp_imgui recomp_live_chat)
    add_test(NAME recomp-runtime-overlay-imgui-panel COMMAND recomp_overlay_imgui_panel_test)
endif()
add_executable(recomp_scene_freeze_test scene_freeze.c scene_freeze_test.c)
add_test(NAME recomp-runtime-scene-freeze COMMAND recomp_scene_freeze_test)
add_executable(recomp_screenshot_test screenshot.c overlay_hud.c screenshot_test.c)
add_test(NAME recomp-runtime-screenshot COMMAND recomp_screenshot_test)
if(WIN32)
    # screenshot.c asks the shell for the Pictures folder.
    target_link_libraries(recomp_screenshot_test PRIVATE shell32 ole32 uuid)
endif()

add_executable(recomp_program_abi_call_test program_abi_call_test.c)
add_test(NAME recomp-runtime-program-abi-call COMMAND recomp_program_abi_call_test)

add_executable(recomp_guest_heap_test guest_heap.c guest_heap_test.c)
add_test(NAME recomp-runtime-guest-heap COMMAND recomp_guest_heap_test)
add_executable(recomp_guest_snapshot_test guest_snapshot.c guest_snapshot_test.c)
add_test(NAME recomp-runtime-guest-snapshot COMMAND recomp_guest_snapshot_test)
endif() # RECOMP_BUILD_TESTS

add_library(recomp_xbe STATIC ../xbe/sha.cpp ../xbe/xbe_parser.cpp runner_load.cpp)
target_include_directories(recomp_xbe PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../xbe" "${CMAKE_CURRENT_SOURCE_DIR}")
if(WIN32)
    target_link_libraries(recomp_xbe PUBLIC bcrypt)
endif()
if(RECOMP_BUILD_TESTS)
add_executable(recomp_runner_load_test runner_load_test.cpp)
target_link_libraries(recomp_runner_load_test PRIVATE recomp_xbe)
add_test(NAME recomp-runtime-runner-load COMMAND recomp_runner_load_test)
add_executable(recomp_sha_test sha_test.cpp ../xbe/sha.cpp)
target_include_directories(recomp_sha_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../xbe")
add_test(NAME recomp-runtime-sha COMMAND recomp_sha_test)
if(WIN32)
    target_link_libraries(recomp_sha_test PRIVATE bcrypt)
else()
    add_executable(recomp_win32_compat_test win32_compat.c win32_compat_test.c)
    add_test(NAME recomp-runtime-win32-compat COMMAND recomp_win32_compat_test)
endif()
endif() # RECOMP_BUILD_TESTS

    add_library(recomp_kernel STATIC
        runtime.c stop_report.c guest_heap.c guest_snapshot.c xapi_clock.cpp native_fiber.c
        fiber_model.c fiber_adapter.c xdk5849_config.c
        kernel_config.c kernel_crypto.c kernel_debug.c kernel_device.c
        kernel_dispatch.c kernel_file.c kernel_interrupt.c kernel_memory.c mod_loader.c costume_manifest.c adx_encoder.c adx_decoder.c
        kernel_ordinals.c kernel_rtl.c kernel_startup.c kernel_thread.c kernel_video.c
        device_model.c apu_model.c ohci_model.c directory_model.c symbolic_link_model.c
        save_transaction.cpp)
    target_include_directories(recomp_kernel PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
    if(WIN32)
        target_link_libraries(recomp_kernel PUBLIC bcrypt)
    else()
        target_sources(recomp_kernel PRIVATE win32_compat.c ${RECOMP_FIBER_ASM})
        target_link_libraries(recomp_kernel PUBLIC m)
    endif()
    if(RECOMP_BUILD_TESTS)
    add_executable(recomp_synctest_modules_test synctest.c synctest_modules.c synctest_modules_doa2u.c
        game_rollback_config.c synctest_modules_test.c)
    target_link_libraries(recomp_synctest_modules_test PRIVATE recomp_kernel)
    add_test(NAME recomp-runtime-synctest-modules COMMAND recomp_synctest_modules_test)
    add_executable(recomp_kernel_test kernel_test.c kernel_device_test.c kernel_crypto_test.c
        kernel_file_test.c kernel_memory_test.c kernel_rtl_test.c kernel_thread_test.c kernel_video_test.c
        flag_macro_test.c sse_semantics_test.c)
    target_link_libraries(recomp_kernel_test PRIVATE recomp_kernel)
    add_test(NAME recomp-runtime-kernel COMMAND recomp_kernel_test)
    if(NOT RECOMP_CHECKED_MEMORY)
        add_executable(recomp_fixed_ram_test fixed_ram_test.c host_diagnostics.cpp)
        target_compile_definitions(recomp_fixed_ram_test PRIVATE RECOMP_FIXED_RAM)
        target_link_libraries(recomp_fixed_ram_test PRIVATE recomp_kernel)
        if(WIN32)
            target_link_libraries(recomp_fixed_ram_test PRIVATE dbghelp) # host_diagnostics.cpp
        endif()
        add_test(NAME recomp-runtime-fixed-ram COMMAND recomp_fixed_ram_test)
    endif()
    add_executable(recomp_kernel_scheduler_test kernel_scheduler_test.c d3d_vblank.cpp)
    add_executable(recomp_fiber_adapter_test fiber_adapter_test.c)
    target_link_libraries(recomp_fiber_adapter_test PRIVATE recomp_kernel)
    add_test(NAME recomp-runtime-fiber-adapter COMMAND recomp_fiber_adapter_test)
    target_link_libraries(recomp_kernel_scheduler_test PRIVATE recomp_kernel)
    add_test(NAME recomp-runtime-kernel-scheduler COMMAND recomp_kernel_scheduler_test)
    set_tests_properties(recomp-runtime-kernel-scheduler PROPERTIES TIMEOUT 10)
    endif() # RECOMP_BUILD_TESTS

set(RECOMP_PROGRAM_DIR "" CACHE PATH "Authenticated complete generated-source snapshot")
set(RECOMP_PROGRAM_MANIFEST_SHA256 "" CACHE STRING "SHA-256 of the generated-source manifest")
set(RECOMP_XBE_SHA256 "" CACHE STRING "SHA-256 of the executable used to generate this program")
set(RECOMP_PROGRAM_EBP_EXPECTED 0 CACHE STRING "Expected uninitialized generated EBP prologue count")
if((RECOMP_PROGRAM_DIR AND NOT RECOMP_PROGRAM_MANIFEST_SHA256) OR
   (RECOMP_PROGRAM_MANIFEST_SHA256 AND NOT RECOMP_PROGRAM_DIR))
    message(FATAL_ERROR "RECOMP_PROGRAM_DIR and RECOMP_PROGRAM_MANIFEST_SHA256 must be supplied together")
endif()

set(RECOMP_DOA1U_PROGRAM_DIR "" CACHE PATH "Authenticated DOA1U generated-source snapshot")
set(RECOMP_DOA1U_PROGRAM_MANIFEST_SHA256 "" CACHE STRING "SHA-256 of the DOA1U generated-source manifest")
set(RECOMP_DOA1U_XBE_SHA256 "" CACHE STRING "SHA-256 of the DOA1U executable used to generate this program")
set(RECOMP_DOA1U_PROGRAM_EBP_EXPECTED 0 CACHE STRING "Expected uninitialized generated DOA1U EBP prologue count")
if((RECOMP_DOA1U_PROGRAM_DIR AND NOT RECOMP_DOA1U_PROGRAM_MANIFEST_SHA256) OR
   (RECOMP_DOA1U_PROGRAM_MANIFEST_SHA256 AND NOT RECOMP_DOA1U_PROGRAM_DIR))
    message(FATAL_ERROR "RECOMP_DOA1U_PROGRAM_DIR and RECOMP_DOA1U_PROGRAM_MANIFEST_SHA256 must be supplied together")
endif()

# Public CI has no game to lift, so it builds both runners over a stand-in program: runner_stub_check.c
# and a fail-loud stub for each game function the runtime names. It checks that they compile and link.
option(RECOMP_BUILD_RUNNER_STUB_CHECK "Build the runners over a stub program, without game files" OFF)
if(RECOMP_BUILD_RUNNER_STUB_CHECK)
    if(RECOMP_PROGRAM_DIR OR RECOMP_DOA1U_PROGRAM_DIR)
        message(FATAL_ERROR "RECOMP_BUILD_RUNNER_STUB_CHECK replaces the generated program; do not supply one")
    endif()
    file(GLOB _stub_runtime_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.c" "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
    set(_stub_references)
    foreach(_path IN LISTS _stub_runtime_sources)
        if(NOT _path MATCHES "_test\\.(c|cpp)$")
            # live_fight.c's RECOMP_HIDDEN_DRAW_SKIP(address, ...) names its game function by pasting.
            file(STRINGS "${_path}" _lines REGEX "void[ \t]+sub_[0-9A-Fa-f]+\\(void\\);|^RECOMP_HIDDEN_DRAW_SKIP\\([0-9A-Fa-f]")
            string(REPLACE "RECOMP_HIDDEN_DRAW_SKIP(" "sub_" _lines "${_lines}")
            string(REGEX MATCHALL "sub_[0-9A-Fa-f]+" _matches "${_lines}")
            list(APPEND _stub_references ${_matches})
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _stub_references)
    list(SORT _stub_references)
    list(JOIN _stub_references "(void);\nvoid " _stub_declarations)
    set(_stub_dir "${CMAKE_CURRENT_SOURCE_DIR}/../private/runner-stub-check")
    foreach(_game IN ITEMS "" DOA1U_)
        set(_dir "${_stub_dir}/${_game}program/generated")
        file(CONFIGURE OUTPUT "${_dir}/recomp_0000.c"
            CONTENT "#include \"recomp_funcs.h\"\nvoid ${_stub_declarations}(void);\n" @ONLY)
        file(CONFIGURE OUTPUT "${_dir}/recomp_funcs.h" CONTENT "#pragma once\n#include \"recomp_types.h\"\n" @ONLY)
        configure_file(runner_stub_check.c "${_dir}/recomp_dispatch.c" COPYONLY)
        set(_manifest "")
        foreach(_name IN ITEMS recomp_0000.c recomp_dispatch.c recomp_funcs.h)
            file(SIZE "${_dir}/${_name}" _size)
            file(SHA256 "${_dir}/${_name}" _sha256)
            string(APPEND _manifest "${_name}\t${_size}\t${_sha256}\n")
        endforeach()
        string(SHA256 RECOMP_${_game}PROGRAM_MANIFEST_SHA256 "${_manifest}")
        set(RECOMP_${_game}PROGRAM_DIR "${_dir}")
        string(SHA256 RECOMP_${_game}XBE_SHA256 "stub")
    endforeach()
endif()

function(recomp_setup_program_objects _arg_program_dir _arg_manifest_sha256 _arg_xbe_sha256 _arg_ebp_expected _arg_target _out_derived_dir _out_manifest _out_xbe)
    get_filename_component(_program_dir "${_arg_program_dir}" ABSOLUTE
        BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/..")
    get_filename_component(_program_dir "${_program_dir}" REALPATH)
    get_filename_component(_private_dir "${CMAKE_CURRENT_SOURCE_DIR}/../private" REALPATH)
    file(RELATIVE_PATH _private_relative "${_private_dir}" "${_program_dir}")
    if(_private_relative MATCHES [=[^\.\.]=] OR IS_ABSOLUTE "${_private_relative}")
        message(FATAL_ERROR "Generated program source must stay under private/")
    endif()
    file(GLOB _program_names CONFIGURE_DEPENDS LIST_DIRECTORIES false RELATIVE "${_program_dir}"
        "${_program_dir}/recomp_[0-9][0-9][0-9][0-9].c")
    list(SORT _program_names)
    if(NOT _program_names)
        message(FATAL_ERROR "Authenticated program has no source chunks")
    endif()
    set(_chunk_index 0)
    foreach(_name IN LISTS _program_names)
        string(REGEX REPLACE [=[^recomp_0*([0-9]+)\.c$]=] "\\1" _number "${_name}")
        if(NOT _number EQUAL _chunk_index)
            message(FATAL_ERROR "Authenticated program chunk sequence has a gap: ${_name}")
        endif()
        math(EXPR _chunk_index "${_chunk_index} + 1")
    endforeach()
    list(APPEND _program_names recomp_dispatch.c recomp_funcs.h)
    set(_program_manifest "")
    foreach(_name IN LISTS _program_names)
        set(_path "${_program_dir}/${_name}")
        if(NOT EXISTS "${_path}")
            message(FATAL_ERROR "Authenticated program member is missing: ${_name}")
        endif()
        file(SIZE "${_path}" _size)
        file(SHA256 "${_path}" _sha256)
        set(_sha256_${_name} "${_sha256}")
        string(APPEND _program_manifest "${_name}\t${_size}\t${_sha256}\n")
    endforeach()
    string(SHA256 _manifest_sha256 "${_program_manifest}")
    string(TOLOWER "${_arg_manifest_sha256}" _expected_manifest_sha256)
    if(NOT _manifest_sha256 STREQUAL _expected_manifest_sha256)
        message(FATAL_ERROR "${_arg_target}: program directory does not match its authenticated manifest")
    endif()
    if(NOT _arg_ebp_expected STREQUAL "0")
        message(FATAL_ERROR "Uninitialized generated EBP must be fixed in the lifter, then regenerated")
    endif()
    string(LENGTH "${_arg_xbe_sha256}" _xbe_sha256_length)
    if(NOT _xbe_sha256_length EQUAL 64 OR NOT _arg_xbe_sha256 MATCHES "^[0-9A-Fa-f]+$")
        message(FATAL_ERROR "${_arg_target}: XBE SHA-256 must authenticate the generated program's executable")
    endif()
    string(TOLOWER "${_arg_xbe_sha256}" _xbe_sha256)
    # Isolate the lifter's recomp_types.h while keeping all game-derived files private.
    get_filename_component(_program_parent "${_program_dir}" DIRECTORY)
    set(_derived_dir "${_program_parent}/runtime-sources")
    file(MAKE_DIRECTORY "${_derived_dir}")
    set(_missing_source "${_derived_dir}/recomp_program_missing.c")
    # Scanning the generated C takes most of a configure; reuse its stubs while
    # the authenticated program and these rules are unchanged.
    file(SHA256 "${CMAKE_CURRENT_LIST_FILE}" _rules_sha256)
    set(_scan_key "${_manifest_sha256} ${_rules_sha256}")
    set(_scan TRUE)
    if(EXISTS "${_missing_source}.stamp" AND EXISTS "${_missing_source}")
        file(READ "${_missing_source}.stamp" _old_scan_key)
        file(SHA256 "${_missing_source}" _missing_sha256)
        if(_old_scan_key STREQUAL "${_scan_key} ${_missing_sha256}")
            set(_scan FALSE)
        endif()
    endif()
    set(_program_sources)
    set(_references)
    set(_first_device_chunk "")
    foreach(_name IN LISTS _program_names)
        set(_path "${_program_dir}/${_name}")
        # A hard link keeps a second copy of the program out of the install and carries its
        # time, so nothing recompiles; where links fail, copy as before. The same contents and
        # time mean it is already the link: renaming a link onto itself leaves the temporary.
        set(_derived "${_derived_dir}/${_name}")
        file(REMOVE "${_derived}.link")
        set(_linked "")
        if(EXISTS "${_derived}")
            file(TIMESTAMP "${_path}" _source_time "%s" UTC)
            file(TIMESTAMP "${_derived}" _derived_time "%s" UTC)
            if(_derived_time STREQUAL _source_time)
                file(SHA256 "${_derived}" _derived_sha256)
                if(_derived_sha256 STREQUAL "${_sha256_${_name}}")
                    set(_linked "0")
                endif()
            endif()
        endif()
        if(NOT _linked STREQUAL "0")
            file(CREATE_LINK "${_path}" "${_derived}.link" RESULT _linked)
            if(_linked STREQUAL "0")
                file(RENAME "${_derived}.link" "${_derived}")
            endif()
        endif()
        if(_linked STREQUAL "0")
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_path}")
        else()
            configure_file("${_path}" "${_derived}" COPYONLY)
        endif()
        if(_name MATCHES [=[\.c$]=])
            list(APPEND _program_sources "${_derived_dir}/${_name}")
        endif()
        if(_scan AND _name MATCHES [=[\.c$]=])
            # Keep these 4 scan regexes in sync with tools/build_game.py:prepare_program_stubs.
            file(READ "${_path}" _source_text)
            if(_source_text MATCHES "\n[ \t]+uint32_t ebp;[ \r]*\n")
                message(FATAL_ERROR "Authenticated program has an uninitialized EBP prologue")
            endif()
            # NV2A, APU, AC97, OHCI and NVNET registers as addresses, not AND masks or flag tags.
            if(NOT _first_device_chunk AND
                    _source_text MATCHES "(\\(|[^k] = )0xF(D[0-8]|E8[0-7]|EC0|ED0|EF0)[0-9A-F]+u")
                set(_first_device_chunk "${_name}")
            endif()
            string(REGEX MATCHALL "void[ \t\r\n]+sub_[0-9A-Fa-f]+[ \t\r\n]*\\([ \t\r\n]*void[ \t\r\n]*\\)[ \t\r\n]*\\{" _matches "${_source_text}")
            foreach(_match IN LISTS _matches)
                string(REGEX MATCH "sub_[0-9A-Fa-f]+" _symbol "${_match}")
                set(_def_${_symbol} 1)
            endforeach()
            string(REGEX MATCHALL "sub_[0-9A-Fa-f]+" _matches "${_source_text}")
            list(REMOVE_DUPLICATES _matches)
            list(APPEND _references ${_matches})
        endif()
    endforeach()
    if(_scan)
        list(REMOVE_DUPLICATES _references)
        file(WRITE "${_missing_source}"
            "/* checked from ${_first_device_chunk} */\n#include <stdint.h>\nvoid recomp_program_missing(uint32_t);\n")
        set(_missing_count 0)
        foreach(_symbol IN LISTS _references)
            if(NOT DEFINED _def_${_symbol})
                string(SUBSTRING "${_symbol}" 4 -1 _address)
                file(APPEND "${_missing_source}" "void ${_symbol}(void) { recomp_program_missing(0x${_address}u); }\n")
                math(EXPR _missing_count "${_missing_count} + 1")
            endif()
        endforeach()
        file(SHA256 "${_missing_source}" _missing_sha256)
        file(WRITE "${_missing_source}.stamp" "${_scan_key} ${_missing_sha256}")
        message(STATUS "Generated ${_missing_count} fail-loud stubs for ${_arg_target}")
    else()
        message(STATUS "Reused the fail-loud stubs for ${_arg_target}")
    endif()
    # Chunks follow guest addresses and the SDK sections follow the game's .text, so every
    # chunk from the first with a device register on is SDK code that may reach the device models.
    file(STRINGS "${_missing_source}" _first_device_chunk REGEX "^/\\* checked from " LIMIT_COUNT 1)
    string(REGEX REPLACE "^/\\* checked from (.*) \\*/$" "\\1" _first_device_chunk "${_first_device_chunk}")
    # The precompiled header holds the direct accessors, so checked chunks go without it.
    foreach(_src IN LISTS _program_sources)
        get_filename_component(_name "${_src}" NAME)
        if(_first_device_chunk AND NOT _name STRLESS _first_device_chunk)
            set_source_files_properties("${_src}" PROPERTIES
                SKIP_PRECOMPILE_HEADERS ON COMPILE_DEFINITIONS RECOMP_CHECKED_MEMORY)
        endif()
    endforeach()
    # Schedule the largest generated chunks first so Ninja doesn't leave a single heavy
    # chunk as a tail straggler on 8-core (Steam Deck) or 16-core builds.
    set(_sized_program_sources)
    foreach(_src IN LISTS _program_sources)
        file(SIZE "${_src}" _sz)
        string(LENGTH "${_sz}" _sz_len)
        set(_pad "0000000000")
        math(EXPR _pad_len "10 - ${_sz_len}")
        if(_pad_len GREATER 0)
            string(SUBSTRING "${_pad}" 0 ${_pad_len} _prefix)
            set(_sz "${_prefix}${_sz}")
        endif()
        list(APPEND _sized_program_sources "${_sz}|${_src}")
    endforeach()
    list(SORT _sized_program_sources COMPARE STRING ORDER DESCENDING)
    set(_program_sources_lpt)
    foreach(_entry IN LISTS _sized_program_sources)
        string(SUBSTRING "${_entry}" 11 -1 _src)
        list(APPEND _program_sources_lpt "${_src}")
    endforeach()
    # The generated chunks are most of the build. As an object library with no
    # target dependencies they compile while the runtime libraries do; inside the
    # runner, the Makefile generator would start them only after every library.
    add_library(${_arg_target} OBJECT "${_missing_source}" ${_program_sources_lpt})
    target_include_directories(${_arg_target} PRIVATE "${_derived_dir}" "${CMAKE_CURRENT_SOURCE_DIR}")
    # Every generated chunk includes recomp_funcs.h (15k+ declarations) with RECOMP_GENERATED_CODE.
    set(_program_pch "${_derived_dir}/recomp_pch.h")
    set(_program_pch_text "#define RECOMP_GENERATED_CODE\n#include \"recomp_funcs.h\"\n#include <math.h>\n")
    set(_old_pch_text "")
    if(EXISTS "${_program_pch}")
        file(READ "${_program_pch}" _old_pch_text)
    endif()
    if(NOT _old_pch_text STREQUAL "${_program_pch_text}")
        file(WRITE "${_program_pch}" "${_program_pch_text}")
    endif()
    target_precompile_headers(${_arg_target} PRIVATE "${_program_pch}")
    set_source_files_properties("${_missing_source}" "${_derived_dir}/recomp_dispatch.c"
        PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    target_compile_definitions(${_arg_target} PRIVATE RECOMP_XBE_SHA256="${_xbe_sha256}" RECOMP_PORTABLE_MATH
        RECOMP_FIXED_RAM)
    if(MSVC)
        # /MP compiles the large generated chunks side by side inside one project.
        target_compile_options(${_arg_target} PRIVATE /we4013 /MP)
    else()
        # The lifter writes conditions as if ((a == b)); clang would warn on every one.
        # Generated chunks use global/TLS registers and huge CFGs: -O2 -fno-inline-functions
        # compiles much faster than Release's -O3 with smaller objects and lower peak RAM,
        # while the runtime and hand-decompiled hot paths stay at -O3.
        target_compile_options(${_arg_target} PRIVATE
            -Werror=implicit-function-declaration
            -Wno-parentheses-equality
            $<$<CONFIG:Release>:-O2>
            $<$<CONFIG:Release>:-fno-inline-functions>)
    endif()
    set(${_out_derived_dir} "${_derived_dir}" PARENT_SCOPE)
    set(${_out_manifest} "${_manifest_sha256}" PARENT_SCOPE)
    set(${_out_xbe} "${_xbe_sha256}" PARENT_SCOPE)
endfunction()

if(RECOMP_PROGRAM_DIR OR RECOMP_DOA1U_PROGRAM_DIR)
    # Sofdec movies decode their MPEG-1 video with pl_mpeg (MIT; see NOTICE),
    # patched for TMPGEnc's 11-bit intra DC.
    recomp_download_verified(
        "https://raw.githubusercontent.com/phoboslab/pl_mpeg/c871f2be022ece7ef4f64230b4fb8e1fb9eb6023/pl_mpeg.h"
        "${CMAKE_CURRENT_BINARY_DIR}/pl_mpeg_upstream.h"
        "3a8cb30c83c2a1147719c30fe0c8b93da2987aa43140077c575b39aaa75fc2c9")
    include("${CMAKE_CURRENT_SOURCE_DIR}/pl_mpeg_patch.cmake")
    recomp_patch_pl_mpeg("${CMAKE_CURRENT_BINARY_DIR}/pl_mpeg_upstream.h" "${CMAKE_CURRENT_BINARY_DIR}/pl_mpeg/pl_mpeg.h")
    set_source_files_properties(sfd_movie.c PROPERTIES INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}/pl_mpeg")

    # Netplay pairs runners whose runtime, executable reader and lifter trees match and that
    # run one program, whatever the host; a runner's own bytes differ by platform and compiler.
    # A release's NETPLAY holds those Git tree IDs (tools/package_test.py NETPLAY_TREES), so a
    # hotfix to tools or launchers alone still pairs with the release before it.
    # Computed at build time (netplay_build.cmake) so uncommitted and untracked edits under
    # those folders change the digest without reconfiguring, while unchanged trees skip rebuilds.
    set(RECOMP_NETPLAY_VERSION "" CACHE STRING "Tree IDs netplay pairs on; empty reads NETPLAY or Git")
    include("${CMAKE_CURRENT_SOURCE_DIR}/netplay_build.cmake")

    set(_runner_libraries recomp_kernel recomp_xbe recomp_audio recomp_portable_math opus)
    if(WIN32)
        list(APPEND _runner_libraries dbghelp user32 winmm ws2_32 iphlpapi ${RECOMP_MEDIA_FOUNDATION})
    endif()

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        find_program(_recomp_lld ld.lld)
        # Settings launcher for launcher.sh. SteamOS has no compiler, so it is built
        # beside the runner rather than on first use like the macOS launcher.
        add_executable(recomp_launcher ../tools/launcher_sdl.cpp)
        recomp_use_sdl3(recomp_launcher)
    endif()

    # Compile the 65 host runtime/adapter sources shared identically by DOA2U and DOA1U once.
    add_library(recomp_runner_shared OBJECT
        program_adapters.c game_rollback_config.c game_state.c live_fight_rules.c
        synctest.c synctest_modules.c
        d3d8_adapter.c d3d8_state_adapter.c d3d8_resource_adapter.c d3d8_draw_adapter.c
        d3d_device_model.c d3d_light_model.c d3d_render_state_model.c d3d_card_model.c
        d3d_frame_model.c d3d_tile_model.c d3d_vertex_shader_model.c perf_overlay.c netplay_stats.c
        overlay.c
        dsound_api_adapter.c dsound_device_model.c dsound_buffer_adapter.c
        dsound_buffer_model.c dsound_effects_adapter.c dsound_effects_image.c dsound_mix_model.c
        xmo_queue.c dsound_stream_adapter.c xvoice_adapter.c live_voice.c voice_mask_dsp.c xbox_adpcm.c
        mwply_adapter.c sfd_movie.c sfd_format.c movie_color_model.c
        input_model.c input_adapter.c input_host_win32.c input_bindings.c input_pulse_source.c
        rebind.cpp pc_settings_store.cpp settings_file.cpp quit_prompt.c host_diagnostics.cpp
        live_xapi.c live_xapi_stats.c live_backend.c live_transport.c live_portmap.c
        live_portmap_net.c live_portmap_upnp.c live_game_datagram.c
        live_client.c live_tv_wire.c live_identity.c ed25519.c live_bridge.cpp
        netplay_profile.cpp netplay_session.cpp netplay_desync_dump.cpp netplay.c rollback.c)
    target_compile_definitions(recomp_runner_shared PRIVATE RECOMP_PORTABLE_MATH)
    if(MSVC)
        target_compile_options(recomp_runner_shared PRIVATE /we4013 /MP)
    else()
        target_compile_options(recomp_runner_shared PRIVATE -Werror=implicit-function-declaration -fno-math-errno)
    endif()
    target_link_libraries(recomp_runner_shared PRIVATE ${_runner_libraries} recomp_d3d_presenter)
    if(TARGET SDL3::SDL3)
        target_link_libraries(recomp_runner_shared PRIVATE SDL3::SDL3)
    endif()
endif()

if(RECOMP_PROGRAM_DIR)
    recomp_setup_program_objects(
        "${RECOMP_PROGRAM_DIR}" "${RECOMP_PROGRAM_MANIFEST_SHA256}"
        "${RECOMP_XBE_SHA256}" "${RECOMP_PROGRAM_EBP_EXPECTED}"
        recomp_program_objects _derived_dir _manifest_sha256 _xbe_sha256)
    # Both Windows renderers link these once-compiled DOA2U-specific runner objects.
    add_library(recomp_runner_objects OBJECT runner.cpp program_manual.c
        ${RECOMP_GAME_DECOMP_SOURCES} game_render_state.c game_render_draw.c
        xvoice_menu_doa2u.c stage_select.c stage_variant_hud.c tag_stage.c
        synctest_modules_doa2u.c cpu_costume.c big_xpr.c combo_hud.c frame_data.c frame_data_view.c
        costume_inject.c costume_accessory.c costume_asset.c suit_refit.c costume_picture.cpp costume_menu.c costume_select.cpp costume_pose.c costume_teams.c suit_recipe.c suit_joints.c body_joints.c suit_hands.c suit_legs.c suit_skirt.c suit_chain.c
        game_hud_text.c extra_costumes.c fighter_props.c multi_cloth.c multi_cloth_load.c
        hit_voice.c ko_replay.c hold_feedback.c frame_meter.c spectator_stage.c
        unlock_profile.c pc_settings.c pc_settings_text.c button_config.c rebind_art.c controller_names.c select_memory.cpp
        runner_assets.c menu_quit.c menu_categories.c quit_icon.c jukebox.c user_music.cpp jukebox_import.c jukebox_toast.c
        language_settings.cpp
        fight_menu.c
        story_roster.c vs_cpu.c sparring_dummy.c sparring_record.c christie.c christie_cameras.c christie_ui.c christie_combat.c christie_records.c christie_online.c
        milestones.c discord_presence.cpp
        free_camera.c free_camera_adapter.c free_camera_input.c free_camera_object.c
        scene_freeze.c scene_freeze_adapter.c
        live_fight.c fighter_shadow.c live_match_setup.c
        live_costumes.c live_tv.c live_tv_input.c live_tv_shadow.c live_tv_ui.c)
    set(_netplay_build_source "${CMAKE_CURRENT_BINARY_DIR}/recomp_netplay_build.c")
    recomp_add_netplay_build(
        TARGET recomp_netplay_build_gen
        OUTPUT_FILE "${_netplay_build_source}"
        REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.."
        VERSION "${RECOMP_NETPLAY_VERSION}"
        MANIFEST_SHA256 "${_manifest_sha256}"
        XBE_SHA256 "${_xbe_sha256}"
    )
    target_sources(recomp_runner_objects PRIVATE "${_netplay_build_source}")
    add_dependencies(recomp_runner_objects recomp_netplay_build_gen)
    # RECOMP_PORTABLE_MATH gives every host the same transcendentals.
    target_compile_definitions(recomp_runner_objects PRIVATE RECOMP_XBE_SHA256="${_xbe_sha256}" RECOMP_PORTABLE_MATH)
    if(MSVC)
        target_compile_options(recomp_runner_objects PRIVATE /we4013 /MP)
    else()
        target_compile_options(recomp_runner_objects PRIVATE -Werror=implicit-function-declaration)
    endif()
    if(NOT MSVC)
        target_compile_options(recomp_runner_objects PRIVATE -fno-math-errno)
    endif()
    # The presenter only lends its headers here; each runner links its own.
    target_link_libraries(recomp_runner_objects PRIVATE ${_runner_libraries} recomp_d3d_presenter)
    if(TARGET SDL3::SDL3)
        target_link_libraries(recomp_runner_objects PRIVATE SDL3::SDL3)
    endif()
    target_include_directories(recomp_runner_objects PRIVATE "${_derived_dir}")
    add_executable(recomp_program_runner
        $<TARGET_OBJECTS:recomp_runner_shared> $<TARGET_OBJECTS:recomp_runner_objects> $<TARGET_OBJECTS:recomp_program_objects>)
    target_link_libraries(recomp_program_runner PRIVATE ${_runner_libraries} recomp_d3d_presenter)
    recomp_use_sdl3(recomp_program_runner)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND _recomp_lld)
        target_link_options(recomp_program_runner PRIVATE -fuse-ld=lld)
    endif()
    if(WIN32)
        # The Vulkan renderer: the same runner with the SDL_GPU presenter.
        add_executable(recomp_program_runner_vulkan
            $<TARGET_OBJECTS:recomp_runner_shared> $<TARGET_OBJECTS:recomp_runner_objects> $<TARGET_OBJECTS:recomp_program_objects>)
        target_link_libraries(recomp_program_runner_vulkan PRIVATE ${_runner_libraries} recomp_d3d_presenter_vulkan)
        recomp_use_sdl3(recomp_program_runner_vulkan)
        recomp_use_shader_compiler(recomp_program_runner_vulkan)
    endif()
endif()

if(RECOMP_DOA1U_PROGRAM_DIR)
    recomp_setup_program_objects(
        "${RECOMP_DOA1U_PROGRAM_DIR}" "${RECOMP_DOA1U_PROGRAM_MANIFEST_SHA256}"
        "${RECOMP_DOA1U_XBE_SHA256}" "${RECOMP_DOA1U_PROGRAM_EBP_EXPECTED}"
        recomp_doa1u_program_objects _doa1u_derived_dir _doa1u_manifest_sha256 _doa1u_xbe_sha256)
    add_library(recomp_doa1u_runner_objects OBJECT
        doa1u_runner.cpp doa1u_manual.c doa1u_sdk_config.c
        doa1u_rollback_config.c doa1u_live_fight.c
        overlay_hud.c overlay_text.c)
    target_compile_definitions(recomp_doa1u_runner_objects PRIVATE
        RECOMP_XBE_SHA256="${_doa1u_xbe_sha256}" RECOMP_PORTABLE_MATH)
    set(_doa1u_netplay_build_source "${CMAKE_CURRENT_BINARY_DIR}/recomp_doa1u_netplay_build.c")
    recomp_add_netplay_build(
        TARGET recomp_doa1u_netplay_build_gen
        OUTPUT_FILE "${_doa1u_netplay_build_source}"
        REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.."
        VERSION "${RECOMP_NETPLAY_VERSION}"
        MANIFEST_SHA256 "${_doa1u_manifest_sha256}"
        XBE_SHA256 "${_doa1u_xbe_sha256}"
    )
    target_sources(recomp_doa1u_runner_objects PRIVATE "${_doa1u_netplay_build_source}")
    add_dependencies(recomp_doa1u_runner_objects recomp_doa1u_netplay_build_gen)
    if(MSVC)
        target_compile_options(recomp_doa1u_runner_objects PRIVATE /we4013 /MP)
    else()
        target_compile_options(recomp_doa1u_runner_objects PRIVATE -Werror=implicit-function-declaration -fno-math-errno)
    endif()
    target_link_libraries(recomp_doa1u_runner_objects PRIVATE ${_runner_libraries} recomp_d3d_presenter)
    if(TARGET SDL3::SDL3)
        target_link_libraries(recomp_doa1u_runner_objects PRIVATE SDL3::SDL3)
    endif()
    target_include_directories(recomp_doa1u_runner_objects PRIVATE "${_doa1u_derived_dir}")
    add_executable(recomp_doa1u_runner
        $<TARGET_OBJECTS:recomp_runner_shared> $<TARGET_OBJECTS:recomp_doa1u_runner_objects> $<TARGET_OBJECTS:recomp_doa1u_program_objects>)
    target_link_libraries(recomp_doa1u_runner PRIVATE ${_runner_libraries} recomp_d3d_presenter)
    recomp_use_sdl3(recomp_doa1u_runner)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND _recomp_lld)
        target_link_options(recomp_doa1u_runner PRIVATE -fuse-ld=lld)
    endif()
    if(WIN32)
        add_executable(recomp_doa1u_runner_vulkan
            $<TARGET_OBJECTS:recomp_runner_shared> $<TARGET_OBJECTS:recomp_doa1u_runner_objects> $<TARGET_OBJECTS:recomp_doa1u_program_objects>)
        target_link_libraries(recomp_doa1u_runner_vulkan PRIVATE ${_runner_libraries} recomp_d3d_presenter_vulkan)
        recomp_use_sdl3(recomp_doa1u_runner_vulkan)
        recomp_use_shader_compiler(recomp_doa1u_runner_vulkan)
    endif()
endif()

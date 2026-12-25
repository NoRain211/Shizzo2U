# SPDX-License-Identifier: GPL-3.0-or-later
# Netplay pairs runners whose runtime, executable reader and lifter trees match
# and that run one program, whatever the host; a runner's own bytes differ by
# platform and compiler. A release's NETPLAY holds those Git tree IDs
# (tools/package_test.py NETPLAY_TREES), so a hotfix to tools or launchers
# alone still pairs with the release before it.

# The Git tree IDs of the given folders as they are on disk: committed, edited and new files
# alike, and the same for the same content whatever the Git settings. A copied index and an
# object folder of its own leave the checkout's alone.
function(_recomp_disk_trees _root _scratch _out_var)
    execute_process(COMMAND git rev-parse --git-path index --git-path objects WORKING_DIRECTORY "${_root}"
        OUTPUT_VARIABLE _paths OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    string(REGEX REPLACE "[\r\n]+" ";" _paths "${_paths}")
    list(GET _paths 0 _index)
    list(GET _paths 1 _objects)
    get_filename_component(_index "${_index}" ABSOLUTE BASE_DIR "${_root}")
    get_filename_component(_objects "${_objects}" ABSOLUTE BASE_DIR "${_root}")
    file(MAKE_DIRECTORY "${_scratch}/objects")
    # COPY skips a file whose time matches, even another checkout's, and a stopped build leaves its lock.
    file(REMOVE "${_scratch}/index" "${_scratch}/index.lock")
    file(COPY "${_index}" DESTINATION "${_scratch}") # keeps its time, which Git compares with the files'
    set(ENV{GIT_INDEX_FILE} "${_scratch}/index")
    set(ENV{GIT_OBJECT_DIRECTORY} "${_scratch}/objects")
    set(ENV{GIT_ALTERNATE_OBJECT_DIRECTORIES} "${_objects}")
    execute_process(COMMAND git add -A -- ${ARGN} WORKING_DIRECTORY "${_root}"
        ERROR_QUIET COMMAND_ERROR_IS_FATAL ANY)
    # Git writes no tree while a merge conflict is open, even in a folder that is not built.
    list(TRANSFORM ARGN PREPEND ":!" OUTPUT_VARIABLE _kept)
    execute_process(COMMAND git rm -r -q -f --cached --ignore-unmatch -- . ${_kept} WORKING_DIRECTORY "${_root}"
        COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND git write-tree WORKING_DIRECTORY "${_root}"
        OUTPUT_VARIABLE _tree OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    list(TRANSFORM ARGN PREPEND "${_tree}:" OUTPUT_VARIABLE _folders)
    execute_process(COMMAND git rev-parse ${_folders} WORKING_DIRECTORY "${_root}"
        OUTPUT_VARIABLE _ids OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    unset(ENV{GIT_INDEX_FILE})
    unset(ENV{GIT_OBJECT_DIRECTORY})
    unset(ENV{GIT_ALTERNATE_OBJECT_DIRECTORIES})
    string(REGEX REPLACE "[\r\n]+" ";" _ids "${_ids}")
    set(${_out_var} "${_ids}" PARENT_SCOPE)
endfunction()

function(recomp_compute_netplay_build _repo_root _version_override _manifest_sha256 _xbe_sha256 _output_file)
    set(_netplay_version "${_version_override}")
    set(_use_git FALSE)
    set(_dirty FALSE)
    if(NOT _netplay_version AND EXISTS "${_repo_root}/NETPLAY")
        file(STRINGS "${_repo_root}/NETPLAY" _netplay_version LIMIT_COUNT 1)
    elseif(NOT _netplay_version)
        set(_use_git TRUE)
        execute_process(COMMAND git rev-parse HEAD:recomp-runtime HEAD:xbe HEAD:tools/xboxrecomp --show-prefix
            WORKING_DIRECTORY "${_repo_root}" RESULT_VARIABLE _git_result
            OUTPUT_VARIABLE _netplay_version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        string(REGEX REPLACE "[\r\n]+" ";" _netplay_version "${_netplay_version}")
        list(LENGTH _netplay_version _lines)
        # A fourth line is a path: a copy of the source inside another checkout is not that checkout.
        if(_git_result OR NOT _lines EQUAL 3)
            set(_netplay_version "")
        endif()
    endif()
    if(NOT _netplay_version)
        message(FATAL_ERROR "Netplay needs a NETPLAY file, a Git checkout or RECOMP_NETPLAY_VERSION")
    endif()

    if(_use_git)
        # What this build compiles, committed or not.
        _recomp_disk_trees("${_repo_root}" "${_output_file}.git" _built recomp-runtime xbe)
        list(GET _netplay_version 2 _lifter)
        if(EXISTS "${_repo_root}/tools/xboxrecomp/.git")
            execute_process(COMMAND git rev-parse HEAD "HEAD^{tree}"
                WORKING_DIRECTORY "${_repo_root}/tools/xboxrecomp"
                OUTPUT_VARIABLE _lifter_head OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
            string(REGEX REPLACE "[\r\n]+" ";" _lifter_head "${_lifter_head}")
            list(GET _lifter_head 0 _lifter)
            list(GET _lifter_head 1 _lifter_tree)
            _recomp_disk_trees("${_repo_root}/tools/xboxrecomp" "${_output_file}.git" _lifter_built ./)
            if(NOT _lifter_built STREQUAL _lifter_tree)
                set(_lifter "${_lifter_built}")
            endif()
        endif()
        list(APPEND _built "${_lifter}")
        if(NOT _built STREQUAL _netplay_version)
            set(_dirty TRUE)
        endif()
        list(JOIN _built " " _netplay_version)
    endif()
    string(SHA256 _netplay_build "${_netplay_version}\n${_manifest_sha256}\n${_xbe_sha256}\n")
    if(_dirty)
        message(WARNING "Netplay build ${_netplay_build}: uncommitted or untracked changes under recomp-runtime/, xbe/ or tools/xboxrecomp/; will not pair with clean builds")
    endif()

    set(_content "/* Generated by netplay_build.cmake; do not edit. */\nconst char recomp_netplay_build[] = \"${_netplay_build}\";\n")
    set(_old_content "")
    if(EXISTS "${_output_file}")
        file(READ "${_output_file}" _old_content)
    endif()
    if(NOT _old_content STREQUAL _content)
        file(WRITE "${_output_file}" "${_content}")
        message(STATUS "Netplay build ${_netplay_build} (${_netplay_version})")
    endif()
endfunction()

if(CMAKE_SCRIPT_MODE_FILE)
    recomp_compute_netplay_build(
        "${REPO_ROOT}" "${NETPLAY_VERSION}" "${MANIFEST_SHA256}" "${XBE_SHA256}" "${OUTPUT_FILE}")
else()
    set(_RECOMP_NETPLAY_BUILD_SCRIPT "${CMAKE_CURRENT_LIST_FILE}")

    function(recomp_add_netplay_build)
        cmake_parse_arguments(_ARG "" "TARGET;OUTPUT_FILE;REPO_ROOT;VERSION;MANIFEST_SHA256;XBE_SHA256" "" ${ARGN})
        recomp_compute_netplay_build(
            "${_ARG_REPO_ROOT}" "${_ARG_VERSION}" "${_ARG_MANIFEST_SHA256}" "${_ARG_XBE_SHA256}" "${_ARG_OUTPUT_FILE}")
        # Run at every build so uncommitted/untracked edits and HEAD moves update
        # the digest without reconfiguring; unchanged output skips recompiling.
        add_custom_target(${_ARG_TARGET}
            COMMAND "${CMAKE_COMMAND}"
                "-DREPO_ROOT=${_ARG_REPO_ROOT}"
                "-DNETPLAY_VERSION=${_ARG_VERSION}"
                "-DMANIFEST_SHA256=${_ARG_MANIFEST_SHA256}"
                "-DXBE_SHA256=${_ARG_XBE_SHA256}"
                "-DOUTPUT_FILE=${_ARG_OUTPUT_FILE}"
                -P "${_RECOMP_NETPLAY_BUILD_SCRIPT}"
            BYPRODUCTS "${_ARG_OUTPUT_FILE}"
            VERBATIM
        )
    endfunction()
endif()

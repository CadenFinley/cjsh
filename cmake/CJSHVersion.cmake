# CJSHVersion.cmake
#
# This file is part of cjsh, CJ's Shell
#
# MIT License
#
# Copyright (c) 2026 Caden Finley
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all
# copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.

function(cjsh_resolve_version)
    set(_source_dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/..")
    set(_release_tag "$ENV{CJSH_RELEASE_TAG}")
    set(_number "(0|[1-9][0-9]*)")
    set(_stable_version "${_number}\\.${_number}\\.${_number}")
    set(_version "")
    set(_pre_release ON)

    if(EXISTS "${_source_dir}/.git")
        find_package(Git QUIET)
        if(Git_FOUND)
            execute_process(
                COMMAND "${GIT_EXECUTABLE}" -C "${_source_dir}" tag --points-at HEAD
                        --sort=-version:refname --list "v[0-9]*"
                OUTPUT_VARIABLE _exact_tags
                RESULT_VARIABLE _tag_status
                ERROR_QUIET
            )
        endif()
    endif()

    if(NOT _release_tag STREQUAL "")
        string(FIND "\n${_exact_tags}" "\n${_release_tag}\n" _tag_position)
        if(NOT _release_tag MATCHES "^v${_stable_version}$" OR _tag_position EQUAL -1)
            message(FATAL_ERROR "The release tag must use vX.Y.Z and point to HEAD.")
        endif()
        string(SUBSTRING "${_release_tag}" 1 -1 _version)
        set(_pre_release OFF)
    elseif("\n${_exact_tags}" MATCHES "\nv(${_stable_version})\n")
        set(_version "${CMAKE_MATCH_1}")
        set(_pre_release OFF)
    elseif(_tag_status STREQUAL "0")
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" -C "${_source_dir}" tag --merged HEAD
                    --sort=-version:refname --list "v[0-9]*"
            OUTPUT_VARIABLE _merged_tags
            ERROR_QUIET
        )
        if("\n${_merged_tags}" MATCHES "\nv(${_stable_version})\n")
            math(EXPR _patch "${CMAKE_MATCH_4} + 1")
            set(_version "${CMAKE_MATCH_2}.${CMAKE_MATCH_3}.${_patch}")
        endif()
    elseif(NOT EXISTS "${_source_dir}/.git" AND EXISTS "${_source_dir}/VERSION")
        file(READ "${_source_dir}/VERSION" _archive_version)
        string(REGEX MATCH "^${_stable_version}" _version "${_archive_version}")
        # CMake regular expressions stop at a null byte. Check the complete file.
        file(READ "${_source_dir}/VERSION" _bytes HEX)
        string(HEX "${_version}" _version_hex)
        if(_version STREQUAL "" OR NOT _bytes MATCHES "^${_version_hex}(0a|0d0a)?$")
            message(FATAL_ERROR "VERSION must contain a single stable version in X.Y.Z format.")
        endif()
        set(_pre_release OFF)
    endif()

    set(CJSH_VERSION "${_version}" PARENT_SCOPE)
    set(CJSH_PRE_RELEASE "${_pre_release}" PARENT_SCOPE)
endfunction()

if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
    cmake_minimum_required(VERSION 3.25)
    cjsh_resolve_version()
    if(CJSH_VERSION STREQUAL "")
        set(CJSH_VERSION "dev")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E echo "${CJSH_VERSION}")
endif()

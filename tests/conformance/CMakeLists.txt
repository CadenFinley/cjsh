# CMakeLists.txt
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

# Conformance, corpus, and crash-matrix tests. They run only the cjsh under test.
# The Oils and yash checkouts stay outside this repository. See PINS and ../README.md.

set(CJSH_OILS_SPEC_DIR "$ENV{CJSH_OILS_SPEC_DIR}" CACHE PATH
    "Oils checkout (the directory that contains spec/) at the commit in tests/conformance/PINS")
set(CJSH_YASH_SRC_DIR "$ENV{CJSH_YASH_SRC_DIR}" CACHE PATH
    "yash checkout (the directory that contains tests/) at the commit in tests/conformance/PINS")
set(CJSH_YASH_HARNESS "" CACHE FILEPATH
    "yash binary that runs the yash tests (default: yash in the checkout, then in PATH)")
set(CJSH_CONFORMANCE_LOCALE "en_US.UTF-8" CACHE STRING
    "LC_ALL for the Oils spec runs. Use C.UTF-8 where en_US.UTF-8 is not installed.")

set(_conf_dir "${CMAKE_CURRENT_SOURCE_DIR}")
set(_conf_work "${CMAKE_CURRENT_BINARY_DIR}/work")

if(NOT CJSH_OILS_SPEC_DIR)
    message(STATUS "The Oils conformance and corpus tests need CJSH_OILS_SPEC_DIR.")
endif()
if(NOT CJSH_YASH_SRC_DIR)
    message(STATUS "The yash conformance tests need CJSH_YASH_SRC_DIR.")
endif()

function(cjsh_add_external_test name checkout_var)
    if(CJSH_REQUIRE_CONFORMANCE AND NOT ${checkout_var})
        cjsh_add_test(NAME "${name}" COMMAND "${Python3_EXECUTABLE}" -I -c
            "raise SystemExit('Configure the build with -D${checkout_var}=/path/to/checkout. Use the commit in tests/conformance/PINS.')")
    else()
        cjsh_add_test(NAME "${name}" COMMAND "${Python3_EXECUTABLE}" -I ${ARGN})
        if(NOT ${checkout_var})
            set_tests_properties("${name}" PROPERTIES DISABLED TRUE)
        endif()
    endif()
endfunction()

foreach(_suite oils yash)
    foreach(_dialect native posix bash)
        if(_suite STREQUAL "yash" AND _dialect STREQUAL "bash")
            continue()
        endif()
        set(_name "conformance.${_suite}.${_dialect}")
        if(_suite STREQUAL "oils")
            set(_checkout CJSH_OILS_SPEC_DIR)
            set(_label "conformance")
            set(_timeout 1800)
            set(_cost 30)
        else()
            set(_checkout CJSH_YASH_SRC_DIR)
            set(_label "conformance-slow")
            set(_timeout 3600)
            # The lock runs the conformance tests one at a time. Without CTestCostData.txt,
            # CTest starts them last, and the chain of about 500 CI seconds runs alone at the end.
            # This cost starts the chain first.
            set(_cost 500)
        endif()
        cjsh_add_external_test("${_name}" ${_checkout}
            "${_conf_dir}/run_conformance.py" ${_suite}
            --cjsh $<TARGET_FILE:cjsh> --dialect ${_dialect}
            --suite-dir "${${_checkout}}" --work "${_conf_work}/${_suite}-${_dialect}"
            --locale "${CJSH_CONFORMANCE_LOCALE}" "--harness=${CJSH_YASH_HARNESS}"
        )
        set_tests_properties("${_name}" PROPERTIES
            LABELS "${_label}"
            TIMEOUT ${_timeout}
            RESOURCE_LOCK "cjsh_conformance"
            COST ${_cost}
        )
    endforeach()
endforeach()

cjsh_add_external_test(conformance.corpus CJSH_OILS_SPEC_DIR
    "${_conf_dir}/corpus_check.py" $<TARGET_FILE:cjsh> "${CJSH_OILS_SPEC_DIR}" "${_conf_work}/corpus"
)
set_tests_properties(conformance.corpus PROPERTIES LABELS "corpus" TIMEOUT 300)

cjsh_add_external_test(conformance.real_corpus CJSH_YASH_SRC_DIR
    "${_conf_dir}/real_corpus_check.py" $<TARGET_FILE:cjsh> "${CJSH_YASH_SRC_DIR}"
)
set_tests_properties(conformance.real_corpus PROPERTIES LABELS "corpus" TIMEOUT 60)

cjsh_add_test(
    NAME conformance.crash_matrix
    COMMAND "${Python3_EXECUTABLE}" -I "${_conf_dir}/crash_matrix.py"
            $<TARGET_FILE:cjsh> "${_conf_dir}/baseline/known-crashes.txt" "${_conf_work}/crash-matrix"
)
set_tests_properties(conformance.crash_matrix PROPERTIES LABELS "corpus;crash-matrix" TIMEOUT 600)

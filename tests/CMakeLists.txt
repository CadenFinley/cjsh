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

if(NOT BUILD_TESTING)
    return()
endif()

# Keep test executables and helper libraries together in the build's tests directory.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
if(CMAKE_CONFIGURATION_TYPES)
    foreach(_cfg ${CMAKE_CONFIGURATION_TYPES})
        string(TOUPPER "${_cfg}" _cfg_upper)
        set("CMAKE_RUNTIME_OUTPUT_DIRECTORY_${_cfg_upper}" "${CMAKE_BINARY_DIR}/tests")
        set("CMAKE_LIBRARY_OUTPUT_DIRECTORY_${_cfg_upper}" "${CMAKE_BINARY_DIR}/tests")
    endforeach()
endif()

option(CJSH_REQUIRE_CONFORMANCE "Require the external conformance suites for testing" OFF)
find_package(Python3 COMPONENTS Interpreter QUIET)

# Print the individual counts after CTest's suite-level summary, including when
# invoked directly or through a test preset.
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/runner/CTestCustom.cmake.in"
    "${CMAKE_BINARY_DIR}/CTestCustom.cmake"
    @ONLY
)

# Isolate both stdin and /dev/tty: job-control tests can reopen the controlling
# terminal even when stdin is redirected. Interactive tests create their own PTYs.
add_executable(cjsh_test_runner "${CMAKE_CURRENT_SOURCE_DIR}/runner/run_test.c")

function(cjsh_add_test)
    cmake_parse_arguments(PARSE_ARGV 0 test "" "NAME" "COMMAND")
    list(POP_FRONT test_COMMAND executable)
    if(TARGET "${executable}")
        set(executable "$<TARGET_FILE:${executable}>")
    endif()
    add_test(
        NAME "${test_NAME}"
        COMMAND cjsh_test_runner "${executable}" ${test_COMMAND}
    )
endfunction()

if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    cjsh_add_test(
        NAME macos_code_signature
        COMMAND /usr/bin/codesign --verify --strict --all-architectures "$<TARGET_FILE:cjsh>"
    )
endif()

# Compile the driver in normal builds too so formatting/static-analysis coverage
# includes it. Only explicit fuzz builds link the libFuzzer runtime and main.
foreach(fuzzer IN ITEMS parser validation exec pattern)
    add_library(${fuzzer}_fuzz_driver OBJECT "${CMAKE_CURRENT_SOURCE_DIR}/fuzz/${fuzzer}_fuzzer.cpp")
    target_link_libraries(${fuzzer}_fuzz_driver PRIVATE cjsh_core)
    if(CJSH_BUILD_FUZZERS)
        target_compile_options(${fuzzer}_fuzz_driver PRIVATE -fsanitize=fuzzer-no-link)
        add_executable(${fuzzer}_fuzzer $<TARGET_OBJECTS:${fuzzer}_fuzz_driver>)
        target_link_libraries(${fuzzer}_fuzzer PRIVATE cjsh_core)
        target_link_options(${fuzzer}_fuzzer PRIVATE -fsanitize=fuzzer)
    endif()
endforeach()

# Register shell files individually so CTest can schedule them with --parallel.
file(GLOB CJSH_SHELL_TEST_SCRIPTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shell/test_*.sh")
foreach(test_script IN LISTS CJSH_SHELL_TEST_SCRIPTS)
    get_filename_component(test_name "${test_script}" NAME_WE)
    set(test_work_dir "${CMAKE_CURRENT_BINARY_DIR}/shell/${test_name}")
    set(test_tmp_dir "${test_work_dir}/tmp")
    file(MAKE_DIRECTORY "${test_tmp_dir}")
    cjsh_add_test(
        NAME "shell.${test_name}"
        COMMAND sh "${test_script}" $<TARGET_FILE:cjsh>
    )
    set_tests_properties(
        "shell.${test_name}"
        PROPERTIES
            LABELS "shell"
            WORKING_DIRECTORY "${test_work_dir}"
            ENVIRONMENT "CJSH=$<TARGET_FILE:cjsh>;CJSH_PATH=$<TARGET_FILE:cjsh>;SHELL_TO_TEST=$<TARGET_FILE:cjsh>;TMPDIR=${test_tmp_dir}"
    )

    # Timing checks need an idle runner.
    if(test_name MATCHES "performance")
        set_tests_properties("shell.${test_name}" PROPERTIES RUN_SERIAL TRUE)
        set_property(TEST "shell.${test_name}" APPEND PROPERTY LABELS "timing")
    endif()
endforeach()

# Regressions exercise loop termination as well as status propagation.
set_tests_properties(shell.test_control_flow_status PROPERTIES TIMEOUT 120)
# This suite runs its cases in parallel, one per online CPU.
set_tests_properties(shell.test_script_control_flow PROPERTIES PROCESSORS 4)
# Normally about 35 seconds; each cjsh in it also has a 120-second watchdog.
set_tests_properties(shell.test_tree_execution PROPERTIES TIMEOUT 600)

# Sanitizer runtimes add memory overhead unrelated to the release RSS budget.
set_property(
    TEST shell.test_performance_advanced APPEND PROPERTY ENVIRONMENT
    "CJSH_TEST_SANITIZERS=$<OR:$<CONFIG:Debug>,$<BOOL:${CJSH_ENABLE_UBSAN}>>"
)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set_property(
        TEST shell.test_process_management APPEND PROPERTY ENVIRONMENT
        "CJSH_TEST_SANITIZERS=$<OR:$<CONFIG:Debug>,$<BOOL:${CJSH_ENABLE_UBSAN}>>"
    )
endif()

add_executable(isocline_behavior_tests "${CMAKE_CURRENT_SOURCE_DIR}/isocline/test_isocline_behavior.c")
target_link_libraries(isocline_behavior_tests PRIVATE cjsh_isocline)

add_executable(isocline_optimization_tests "${CMAKE_CURRENT_SOURCE_DIR}/isocline/test_isocline_optimizations.c")
target_link_libraries(isocline_optimization_tests PRIVATE cjsh_isocline)

add_executable(isocline_allocation_tests "${CMAKE_CURRENT_SOURCE_DIR}/isocline/test_allocation_failures.c")
target_link_libraries(isocline_allocation_tests PRIVATE cjsh_isocline Threads::Threads)

add_executable(isocline_pty_driver "${CMAKE_CURRENT_SOURCE_DIR}/isocline/isocline_pty_driver.c")
target_link_libraries(isocline_pty_driver PRIVATE cjsh_isocline Threads::Threads)

if(UNIX)
    add_executable(history_concurrency_driver "${CMAKE_CURRENT_SOURCE_DIR}/isocline/history_concurrency_driver.c")
    target_link_libraries(history_concurrency_driver PRIVATE cjsh_isocline)
    add_library(startup_policy_injector SHARED "${CMAKE_CURRENT_SOURCE_DIR}/core/startup_policy_injector.c")
    target_link_libraries(startup_policy_injector PRIVATE ${CMAKE_DL_LIBS})
    set_target_properties(startup_policy_injector PROPERTIES PREFIX "")
    add_executable(lifecycle_probe "${CMAKE_CURRENT_SOURCE_DIR}/core/lifecycle_probe.c")
    add_executable(terminal_contract_driver "${CMAKE_CURRENT_SOURCE_DIR}/isocline/terminal_contract_driver.c")
    target_link_libraries(terminal_contract_driver PRIVATE cjsh_isocline)
    add_library(
        fg_terminal_race_injector
        SHARED
        "${CMAKE_CURRENT_SOURCE_DIR}/core/fg_terminal_race_injector.c"
    )
    set_target_properties(fg_terminal_race_injector PROPERTIES PREFIX "")
    # Only the macOS test uses this injector. The libraries of Linux use other names for some of the
    # functions that it replaces. Linux builds it for the linter.
    add_library(syscall_fault_injector SHARED "${CMAKE_CURRENT_SOURCE_DIR}/core/syscall_fault_injector.c")
    set_target_properties(syscall_fault_injector PROPERTIES PREFIX "")
endif()

add_executable(
    completion_tests
    "${CMAKE_CURRENT_SOURCE_DIR}/completions/test_completions.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/completions/test_completion_globals.cpp"
)
target_link_libraries(completion_tests PRIVATE cjsh_core cjsh_isocline)

add_executable(
    syntax_highlighting_tests
    "${CMAKE_CURRENT_SOURCE_DIR}/highlighter/test_syntax_highlighting.cpp"
)
target_link_libraries(syntax_highlighting_tests PRIVATE cjsh_core cjsh_isocline)

add_executable(
    history_expansion_tests
    "${CMAKE_CURRENT_SOURCE_DIR}/test_history_expansion.cpp"
)
target_link_libraries(history_expansion_tests PRIVATE cjsh_core cjsh_isocline)

add_executable(agent_mode_tests "${CMAKE_CURRENT_SOURCE_DIR}/core/test_agent_mode.cpp")
target_link_libraries(agent_mode_tests PRIVATE cjsh_core cjsh_isocline)

add_executable(function_syntax_tests "${CMAKE_CURRENT_SOURCE_DIR}/core/test_function_syntax.cpp")
target_link_libraries(function_syntax_tests PRIVATE cjsh_core cjsh_isocline)

add_executable(loop_syntax_tests "${CMAKE_CURRENT_SOURCE_DIR}/core/test_loop_syntax.cpp")
target_link_libraries(loop_syntax_tests PRIVATE cjsh_core cjsh_isocline)

add_executable(system_paths_tests "${CMAKE_CURRENT_SOURCE_DIR}/core/test_system_paths.cpp")
target_link_libraries(system_paths_tests PRIVATE cjsh_core cjsh_isocline)

add_executable(file_snapshot_tests "${CMAKE_CURRENT_SOURCE_DIR}/core/test_file_snapshot.cpp")
target_link_libraries(file_snapshot_tests PRIVATE cjsh_core cjsh_isocline)

add_executable(command_lookup_tests "${CMAKE_CURRENT_SOURCE_DIR}/core/test_command_lookup.cpp")
target_link_libraries(command_lookup_tests PRIVATE cjsh_core cjsh_isocline)

add_executable(variable_lookup_tests "${CMAKE_CURRENT_SOURCE_DIR}/core/test_variable_lookup.cpp")
target_link_libraries(variable_lookup_tests PRIVATE cjsh_core cjsh_isocline)

add_executable(validation_token_tests "${CMAKE_CURRENT_SOURCE_DIR}/core/test_validation_tokens.cpp")
target_link_libraries(validation_token_tests PRIVATE cjsh_core cjsh_isocline)

add_executable(pattern_endpoint_tests "${CMAKE_CURRENT_SOURCE_DIR}/core/test_pattern_endpoints.cpp")
target_link_libraries(pattern_endpoint_tests PRIVATE cjsh_core cjsh_isocline)

add_executable(syntax_parser_tests "${CMAKE_CURRENT_SOURCE_DIR}/core/test_syntax_parser.cpp")
target_link_libraries(syntax_parser_tests PRIVATE cjsh_core)

add_executable(arithmetic_expansion_tests core/test_arithmetic_expansion.cpp)
target_link_libraries(arithmetic_expansion_tests PRIVATE cjsh_core)

add_executable(builtin_option_tests core/test_builtin_options.cpp)
target_link_libraries(builtin_option_tests PRIVATE cjsh_core)

add_executable(executor_tests core/test_executor.cpp)
target_link_libraries(executor_tests PRIVATE cjsh_core)

add_executable(parameter_expansion_tests core/test_parameter_expansion.cpp)
target_link_libraries(parameter_expansion_tests PRIVATE cjsh_core)

add_executable(utility_function_tests core/test_utility_functions.cpp)
target_link_libraries(utility_function_tests PRIVATE cjsh_core)

add_executable(syntax_validation_probe "${CMAKE_CURRENT_SOURCE_DIR}/core/syntax_validation_probe.cpp")
target_link_libraries(syntax_validation_probe PRIVATE cjsh_core cjsh_isocline)

foreach(suite IN ITEMS
        isocline_behavior_tests
        isocline_optimization_tests
        isocline_allocation_tests
        completion_tests
        syntax_highlighting_tests
        history_expansion_tests
        agent_mode_tests
        function_syntax_tests
        loop_syntax_tests
        system_paths_tests
        file_snapshot_tests
        command_lookup_tests
        variable_lookup_tests
        validation_token_tests
        syntax_parser_tests
        pattern_endpoint_tests
        arithmetic_expansion_tests
        builtin_option_tests
        executor_tests
        parameter_expansion_tests
        utility_function_tests)
    cjsh_add_test(NAME "${suite}" COMMAND "${suite}")
    set_tests_properties("${suite}" PROPERTIES LABELS "unit")
endforeach()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set_property(
        TEST executor_tests shell.test_printf_comprehensive APPEND PROPERTY ENVIRONMENT
        "CJSH_TEST_SANITIZERS=$<OR:$<CONFIG:Debug>,$<BOOL:${CJSH_ENABLE_UBSAN}>>"
    )
endif()

# Run timing suites in isolation.
set_tests_properties(
    shell.test_tree_execution syntax_parser_tests validation_token_tests pattern_endpoint_tests
    arithmetic_expansion_tests builtin_option_tests parameter_expansion_tests utility_function_tests
    variable_lookup_tests
    PROPERTIES RUN_SERIAL TRUE
)
foreach(_timing_suite IN ITEMS
        syntax_parser_tests validation_token_tests pattern_endpoint_tests
        arithmetic_expansion_tests builtin_option_tests parameter_expansion_tests
        utility_function_tests variable_lookup_tests)
    set_property(TEST "${_timing_suite}" APPEND PROPERTY LABELS "timing")
endforeach()

cjsh_add_test(
    NAME parser_multiline_acceptance_tests
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/rebuild/test_multiline_command_substitution.sh"
            $<TARGET_FILE:cjsh> --ratchet
)
set_tests_properties(parser_multiline_acceptance_tests PROPERTIES TIMEOUT 30)
cjsh_add_test(
    NAME parser_multiline_parse_tests
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/rebuild/test_multiline_command_substitution.sh"
            $<TARGET_FILE:cjsh> --parse
)
set_tests_properties(parser_multiline_parse_tests PROPERTIES TIMEOUT 30)

if(Python3_Interpreter_FOUND)
    add_executable(parser_shadow_probe "${CMAKE_CURRENT_SOURCE_DIR}/rebuild/parser_shadow_probe.cpp")
    target_link_libraries(parser_shadow_probe PRIVATE cjsh_core)
    target_include_directories(parser_shadow_probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/core")
    cjsh_add_test(
        NAME syntax_tree_input_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/rebuild/test_parser_shadow.py"
                $<TARGET_FILE:parser_shadow_probe>
    )

    cjsh_add_test(
        NAME ci_workflow_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tooling/test_ci.py"
    )
    cjsh_add_test(
        NAME lint_tooling_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tooling/test_lint.py"
    )
    cjsh_add_test(
        NAME release_notice_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tooling/test_release_notices.py"
    )
    cjsh_add_test(
        NAME release_version_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tooling/test_release_version.py"
    )
    cjsh_add_test(
        NAME shell_isolation_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tooling/test_shell_isolation.py"
    )
    cjsh_add_test(
        NAME oils_runner_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tooling/test_oils_runner.py"
    )
    set_tests_properties(ci_workflow_tests lint_tooling_tests release_notice_tests
                         release_version_tests shell_isolation_tests oils_runner_tests
                         PROPERTIES LABELS "tooling")

    cjsh_add_test(NAME bash.differential
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/bash/test_bash_mode.py"
                $<TARGET_FILE:cjsh>)
    set_tests_properties(bash.differential PROPERTIES SKIP_RETURN_CODE 77 LABELS "bash")
    cjsh_add_test(NAME bash.recorded
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/bash/test_recorded_cases.py"
                $<TARGET_FILE:cjsh> "${CMAKE_CURRENT_SOURCE_DIR}/bash/bash_cases.txt" --dialect bash)
    cjsh_add_test(NAME native.recorded
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/bash/test_recorded_cases.py"
                $<TARGET_FILE:cjsh> "${CMAKE_CURRENT_SOURCE_DIR}/bash/cjsh_cases.txt")
    set_tests_properties(bash.recorded PROPERTIES LABELS "bash")
    foreach(plugin hooks starship oh-my-posh zoxide starship+zoxide oh-my-posh+zoxide)
        cjsh_add_test(NAME bash.${plugin}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/bash/test_bash_plugins.py"
                    $<TARGET_FILE:cjsh> "${plugin}")
        set_tests_properties(bash.${plugin} PROPERTIES SKIP_RETURN_CODE 77 LABELS "bash")
    endforeach()
    if(UNIX)
        cjsh_add_test(NAME bash.readline_interactive
            COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/bash/test_bash_readline_interactive.py"
                    $<TARGET_FILE:cjsh>)
        set_tests_properties(bash.readline_interactive PROPERTIES
            LABELS "bash"
            ENVIRONMENT "TERM=xterm-256color")
    endif()

    cjsh_add_test(NAME shell_dialect_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_shell_dialect.py"
                $<TARGET_FILE:cjsh>)
    cjsh_add_test(NAME time_test_dialect_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_time_test_binaries.py"
                $<TARGET_FILE:cjsh>)
    foreach(category core expansion errors restrictions builtins invocation)
        cjsh_add_test(NAME posix.${category}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/posix/test_posix_mode.py"
                    $<TARGET_FILE:cjsh> "${category}")
        set_tests_properties(posix.${category} PROPERTIES LABELS "posix")
    endforeach()
    cjsh_add_test(NAME posix.interactive
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/posix/test_posix_interactive.py"
                "$<TARGET_FILE:cjsh>")
    set_tests_properties(posix.interactive PROPERTIES LABELS "posix")
    cjsh_add_test(NAME syntax_regression_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_syntax_regressions.py"
                $<TARGET_FILE:cjsh> $<TARGET_FILE:syntax_validation_probe>)
    if(UNIX)
        cjsh_add_test(NAME directory_history_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_directory_history.py"
                    $<TARGET_FILE:cjsh>)
        cjsh_add_test(NAME history_expansion_interactive_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_history_expansion_interactive.py"
                    $<TARGET_FILE:cjsh>)
        cjsh_add_test(NAME history_concurrency_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/isocline/test_history_concurrency.py"
                    $<TARGET_FILE:history_concurrency_driver>)
        cjsh_add_test(NAME batch2_interactive_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_batch2_interactive.py"
                    $<TARGET_FILE:cjsh>)
        cjsh_add_test(NAME editor_session_interactive_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_editor_session_interactive.py"
                    $<TARGET_FILE:cjsh>)
        cjsh_add_test(NAME batch2_startup_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_batch2_startup.py"
                    $<TARGET_FILE:cjsh> $<TARGET_FILE:startup_policy_injector>)
        cjsh_add_test(NAME startup_interrupt_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_startup_interrupt.py"
                    $<TARGET_FILE:cjsh>)
    endif()
    if(UNIX)
        cjsh_add_test(
            NAME terminal_selection_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_terminal_selection.py"
                    $<TARGET_FILE:cjsh>
        )
        cjsh_add_test(
            NAME shell_lifecycle_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_shell_lifecycle.py"
                    $<TARGET_FILE:cjsh> $<TARGET_FILE:lifecycle_probe>
        )
        cjsh_add_test(
            NAME control_flow_interactive_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_control_flow_interactive.py"
                    $<TARGET_FILE:cjsh>
        )
    endif()
    if(UNIX)
        cjsh_add_test(
            NAME isocline_terminal_contract_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/isocline/test_terminal_contract.py"
                    $<TARGET_FILE:terminal_contract_driver>
        )
    endif()
    cjsh_add_test(
        NAME read_file_position_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_read_file_position.py"
                $<TARGET_FILE:cjsh>
    )
    cjsh_add_test(
        NAME child_signal_startup_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_child_signal_startup.py"
                $<TARGET_FILE:cjsh>
    )
    cjsh_add_test(
        NAME execution_jobs_signals_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_execution_jobs_signals.py"
                $<TARGET_FILE:cjsh>
    )

    # The PTY cases mostly wait for output, so six parts run in parallel.
    # Keep the count equal to len(PARTS) in test_isocline_pty.py. The script rejects another count.
    set(_pty_parts 6)
    set(_pty_tests)
    foreach(_part RANGE 1 ${_pty_parts})
        cjsh_add_test(
            NAME isocline_pty_integration_tests.${_part}
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/isocline/test_isocline_pty.py"
                    $<TARGET_FILE:isocline_pty_driver> ${_part}/${_pty_parts}
        )
        set_tests_properties(isocline_pty_integration_tests.${_part} PROPERTIES COST 40)
        list(APPEND _pty_tests isocline_pty_integration_tests.${_part})
    endforeach()

    cjsh_add_test(
        NAME isocline_optimization_pty_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/isocline/test_isocline_optimizations.py"
                $<TARGET_FILE:isocline_pty_driver>
    )

    cjsh_add_test(
        NAME isocline_menu_scrollbar_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/isocline/test_menu_scrollbars.py"
                $<TARGET_FILE:isocline_pty_driver>
    )

    cjsh_add_test(
        NAME isocline_input_scrollbar_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/isocline/test_input_scrollbars.py"
                $<TARGET_FILE:isocline_pty_driver>
    )

    cjsh_add_test(
        NAME build_system_configuration_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/build_system/test_build_system.py"
                "${CMAKE_SOURCE_DIR}"
    )
    set_tests_properties(build_system_configuration_tests PROPERTIES PROCESSORS 4)

    cjsh_add_test(
        NAME interactive_shutdown_hangup_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_interactive_shutdown.py"
                $<TARGET_FILE:cjsh>
    )

    # These suites require the control sequences that TERM=dumb disables.
    set_tests_properties(
        ${_pty_tests} isocline_optimization_pty_tests
        isocline_menu_scrollbar_tests isocline_input_scrollbar_tests
        interactive_shutdown_hangup_tests
        PROPERTIES ENVIRONMENT "TERM=xterm-256color"
    )

    cjsh_add_test(
        NAME agent_mode_interactive_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_agent_mode_interactive.py"
                $<TARGET_FILE:cjsh>
    )

    cjsh_add_test(
        NAME browser_interactive_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_browser_interactive.py"
                $<TARGET_FILE:cjsh>
    )

    if(UNIX)
        cjsh_add_test(
            NAME completion_auto_menu_integration_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_completion_auto_menu.py"
                    $<TARGET_FILE:cjsh>
        )
        cjsh_add_test(
            NAME completion_round_trip_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_completion_round_trip.py"
                    $<TARGET_FILE:cjsh>
        )
        cjsh_add_test(
            NAME completion_latency_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_completion_latency.py"
                    $<TARGET_FILE:cjsh>
        )
        # Timing checks need an idle runner. Sanitizer builds check only process counts.
        set_tests_properties(completion_latency_tests PROPERTIES
            RUN_SERIAL TRUE
            LABELS "timing"
            ENVIRONMENT "CJSH_TEST_SANITIZERS=$<OR:$<CONFIG:Debug>,$<BOOL:${CJSH_ENABLE_UBSAN}>>"
        )
        cjsh_add_test(
            NAME history_file_size_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_history_file_size.py"
                    $<TARGET_FILE:cjsh>
        )
        cjsh_add_test(
            NAME history_long_directory_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_history_long_directories.py"
                    $<TARGET_FILE:cjsh>
        )
        cjsh_add_test(
            NAME editor_control_byte_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_editor_control_bytes.py"
                    $<TARGET_FILE:cjsh>
        )
        cjsh_add_test(
            NAME idle_hook_interactive_tests
            COMMAND
                "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/core/test_idle_hook_interactive.py"
                $<TARGET_FILE:cjsh>
        )
        cjsh_add_test(
            NAME job_notification_interactive_tests
            COMMAND
                "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/core/test_job_notifications_interactive.py"
                $<TARGET_FILE:cjsh>
        )
        cjsh_add_test(
            NAME prompt_redraw_interactive_tests
            COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/core/test_prompt_redraw_interactive.py"
                    $<TARGET_FILE:cjsh>
        )
        cjsh_add_test(
            NAME prompt_security_interactive_tests
            COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/core/test_prompt_security_interactive.py"
                    $<TARGET_FILE:cjsh>
        )
    endif()

    if(UNIX)
        cjsh_add_test(
            NAME generate_completions_integration_tests
            COMMAND
                "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/core/test_generate_completions.py"
                $<TARGET_FILE:cjsh>
        )
    endif()

    if(APPLE AND TARGET syscall_fault_injector)
        cjsh_add_test(
            NAME syscall_fault_tests
            COMMAND
                "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/core/test_syscall_faults.py"
                $<TARGET_FILE:cjsh> $<TARGET_FILE:syscall_fault_injector>
        )
    endif()

    if(TARGET fg_terminal_race_injector)
        cjsh_add_test(
            NAME process_group_launch_tests
            COMMAND
                "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/core/test_process_group_launch.py"
                $<TARGET_FILE:cjsh> $<TARGET_FILE:fg_terminal_race_injector>
        )
        cjsh_add_test(
            NAME function_pipeline_job_control_tests
            COMMAND
                "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/core/test_function_pipeline_job_control.py"
                $<TARGET_FILE:cjsh> $<TARGET_FILE:fg_terminal_race_injector>
        )
        set_tests_properties(function_pipeline_job_control_tests PROPERTIES
            ENVIRONMENT "TERM=xterm-256color"
        )
    endif()

    cjsh_add_test(
        NAME test_runner_terminal_safety
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/runner/test_terminal_safety.py"
                $<TARGET_FILE:cjsh_test_runner> $<TARGET_FILE:function_syntax_tests> $<TARGET_FILE:cjsh>
    )
    cjsh_add_test(
        NAME ctest_summary_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/runner/test_ctest_summary.py"
    )
    cjsh_add_test(
        NAME terminal_recovery_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_terminal_recovery.py"
                $<TARGET_FILE:cjsh>
    )
    cjsh_add_test(
        NAME substitution_terminal_tests
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/core/test_substitution_terminal.py"
                $<TARGET_FILE:cjsh>
    )
    # Without CTestCostData.txt (as on CI), CTest runs tests in declaration order.
    # COST starts the slowest suites first so they do not run alone at the end.
    # Values are approximate CI seconds. Local cost data takes priority.
    foreach(_slow_test IN ITEMS
            build_system_configuration_tests:380
            completion_tests:70
            agent_mode_interactive_tests:60
            completion_round_trip_tests:55
            isocline_input_scrollbar_tests:45
            completion_latency_tests:42
            execution_jobs_signals_tests:41
            terminal_recovery_tests:40
            shell.test_script_control_flow:30)
        string(REPLACE ":" ";" _slow_test "${_slow_test}")
        list(GET _slow_test 0 _slow_name)
        list(GET _slow_test 1 _slow_cost)
        if(TEST "${_slow_name}")
            set_tests_properties("${_slow_name}" PROPERTIES COST ${_slow_cost})
        endif()
    endforeach()

    if(UNIX)
        add_subdirectory(conformance)
    endif()
elseif(UNIX AND CJSH_REQUIRE_CONFORMANCE)
    cjsh_add_test(NAME conformance.python COMMAND sh -c
        "echo 'Install Python 3 and configure the release build again.' >&2 && exit 1")
    set_tests_properties(conformance.python PROPERTIES LABELS "conformance;conformance-slow;corpus")
endif()

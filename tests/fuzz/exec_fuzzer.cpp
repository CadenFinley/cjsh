/*
  exec_fuzzer.cpp

  This file is part of cjsh, CJ's Shell

  MIT License

  Copyright (c) 2026 Caden Finley

  Permission is hereby granted, free of charge, to any person obtaining a copy
  of this software and associated documentation files (the "Software"), to deal
  in the Software without restriction, including without limitation the rights
  to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
  copies of the Software, and to permit persons to whom the Software is
  furnished to do so, subject to the following conditions:

  The above copyright notice and this permission notice shall be included in all
  copies or substantial portions of the Software.

  THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
  IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
  AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
  LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
  OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
  SOFTWARE.
*/

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>

#include "interpreter.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "variable_manager.h"

std::unique_ptr<Shell> shell;

extern "C" int LLVMFuzzerInitialize(int* /*argc*/, char*** /*argv*/) {
    cjsh_env::reset_shell_state();
    cjsh_env::set_startup_active(false);
    config::interactive_mode = false;
    config::force_interactive = false;
    shell = std::make_unique<Shell>();
    shell->set_interactive_mode(false);
    // Destroy the shell before the static objects that its destructor uses.
    (void)std::atexit([] { shell.reset(); });
    return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    if (size == 0 || size > 32) {
        return 0;
    }

    // Construct shell source from fixed syntax and decimal integers.
    std::string script =
        "_cjsh_fuzz_total=0\n"
        "_cjsh_fuzz_add() { _cjsh_fuzz_total=$((_cjsh_fuzz_total + $1)); }\n"
        "_cjsh_fuzz_return() { return \"$1\"; _cjsh_fuzz_total=9999; }\n";
    unsigned expected = 0;
    int expected_status = 0;
    for (std::size_t i = 0; i < size; ++i) {
        const unsigned input = data[i];
        const bool condition = (input & 16) != 0;
        const char* test = condition ? "true" : "false";
        const unsigned operand = 1 + (input >> 5);
        const std::string add =
            "_cjsh_fuzz_total=$((_cjsh_fuzz_total + " + std::to_string(operand) + "))";
        expected_status = 0;
        switch (input & 15) {
            case 0:
                script += std::string("if ") + test + "; then " + add + "; fi\n";
                expected += condition ? operand : 0;
                break;
            case 1:
                script += std::string("if ") + test + "; then :; else " + add + "; fi\n";
                expected += condition ? 0 : operand;
                break;
            case 2:
                script += std::string(test) + " && " + add + "\n";
                expected_status = condition ? 0 : 1;
                expected += condition ? operand : 0;
                break;
            case 3:
                script += std::string(test) + " || " + add + "\n";
                expected += condition ? 0 : operand;
                break;
            case 4:
                script += "for _cjsh_fuzz_item in 1 2; do " + add + "; done\n";
                expected += 2 * operand;
                break;
            case 5:
                script += std::string("case ") + (condition ? "ab" : "bc") + " in a*) " + add +
                          ";; *) :;; esac\n";
                expected += condition ? operand : 0;
                break;
            case 6:
                script += "_cjsh_fuzz_add " + std::to_string(operand) + "\n";
                expected += operand;
                break;
            case 7:
                script += std::string("if ") + test + "; then { false || " + add +
                          "; }; else { true && " + add + "; }; fi\n";
                expected += operand;
                break;
            case 8:
                script += std::string("_cjsh_fuzz_flag=") + (condition ? "yes" : "no") +
                          "; while test \"$_cjsh_fuzz_flag\" = yes; do _cjsh_fuzz_flag=no; " + add +
                          "; done\n";
                expected += condition ? operand : 0;
                break;
            case 9:
                script += std::string("_cjsh_fuzz_flag=") + (condition ? "no" : "yes") +
                          "; until test \"$_cjsh_fuzz_flag\" = yes; do _cjsh_fuzz_flag=yes; " +
                          add + "; done\n";
                expected += condition ? operand : 0;
                break;
            case 10:
                script += "for _cjsh_fuzz_item in 1 2; do " + add +
                          "; break; _cjsh_fuzz_total=9999; done\n";
                expected += operand;
                break;
            case 11:
                script += "for _cjsh_fuzz_item in 1 2; do " + add +
                          "; continue; _cjsh_fuzz_total=9999; done\n";
                expected += 2 * operand;
                break;
            case 12:
                script += "_cjsh_fuzz_return " + std::to_string(operand) + "\n";
                expected_status = static_cast<int>(operand);
                break;
            case 13:
                script += std::string("_cjsh_fuzz_arg=") + (condition ? "2" : "") +
                          "; _cjsh_fuzz_add \"${_cjsh_fuzz_arg:-" + std::to_string(operand) +
                          "}\"\n";
                expected += condition ? 2 : operand;
                break;
            case 14:
                script += "_cjsh_fuzz_arg=x" + std::to_string(operand) +
                          "; _cjsh_fuzz_add \"${_cjsh_fuzz_arg#x}\"\n";
                expected += operand;
                break;
            case 15:
                script += std::string("! { ") + add + "; " + test + "; }\n";
                expected += operand;
                expected_status = condition ? 1 : 0;
                break;
        }
    }

    const auto& variables = shell->get_interpreter()->get_variable_manager();
    for (const auto dialect : {config::ShellDialect::Cjsh, config::ShellDialect::Posix}) {
        config::set_shell_dialect(dialect);
        if (shell->execute(script) != expected_status ||
            variables.get_variable_value("_cjsh_fuzz_total") != std::to_string(expected)) {
            std::abort();
        }
    }
    return 0;
}

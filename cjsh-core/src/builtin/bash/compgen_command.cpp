/*
  compgen_command.cpp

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

#include <iostream>
#include <string>
#include <vector>

#include "bash_commands.h"
#include "builtin_help.h"
#include "compspec.h"
#include "interpreter.h"
#include "shell.h"
#include "variable_manager.h"

int compgen_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(
            args, {"Usage: compgen [-V varname] [-abcdefgjksuv] [-o option] [-A action] [-G "
                   "globpat] [-W wordlist] "
                   "[-F function] [-C command] [-X filterpat] [-P prefix] [-S suffix] [word]",
                   "Generate possible completion matches for WORD."})) {
        return 0;
    }

    bash_completion::ParsedCompArgs parsed;
    if (!bash_completion::parse_comp_args(args, false, "compgen", parsed)) {
        return 2;
    }

    const std::string word = parsed.operands.empty() ? std::string{} : parsed.operands.front();
    std::vector<std::string> candidates;
    (void)bash_completion::generate_completions_from_spec(parsed.spec, word, "compgen", {}, *shell,
                                                          false, candidates);
    if (candidates.empty() && bash_completion::spec_has_option(parsed.spec, "dirnames")) {
        bash_completion::collect_file_completions(word, true, candidates);
    }
    if (candidates.empty() && bash_completion::spec_has_option(parsed.spec, "default")) {
        bash_completion::collect_file_completions(word, false, candidates);
    }
    if (bash_completion::spec_has_option(parsed.spec, "plusdirs")) {
        bash_completion::collect_file_completions(word, true, candidates);
    }
    const int status = candidates.empty() && parsed.has_spec_flags ? 1 : 0;
    if (!parsed.array_name.empty()) {
        auto& variables = shell->get_interpreter()->get_variable_manager();
        return variables.set_indexed_array_elements(parsed.array_name, candidates) ? status : 1;
    }
    for (const auto& candidate : candidates) {
        std::cout << candidate << '\n';
    }
    return status;
}

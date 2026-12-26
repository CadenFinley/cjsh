/*
  compspec.h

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

#ifndef CJSH_CORE_SRC_BUILTIN_BASH_COMPSPEC_H
#define CJSH_CORE_SRC_BUILTIN_BASH_COMPSPEC_H

#include <array>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class Shell;

namespace bash_completion {

inline constexpr std::array<const char*, 9> kCompOptNames = {
    "bashdefault", "default", "dirnames", "filenames", "fullquote",
    "noquote",     "nosort",  "nospace",  "plusdirs",
};

// The completion actions with their short options, in the order that complete -p prints.
inline constexpr std::array<std::pair<const char*, char>, 24> kActions = {{
    {"alias", 'a'},     {"builtin", 'b'},    {"command", 'c'},   {"directory", 'd'},
    {"export", 'e'},    {"file", 'f'},       {"group", 'g'},     {"job", 'j'},
    {"keyword", 'k'},   {"service", 's'},    {"user", 'u'},      {"variable", 'v'},
    {"arrayvar", '\0'}, {"binding", '\0'},   {"disabled", '\0'}, {"enabled", '\0'},
    {"function", '\0'}, {"helptopic", '\0'}, {"hostname", '\0'}, {"running", '\0'},
    {"setopt", '\0'},   {"shopt", '\0'},     {"signal", '\0'},   {"stopped", '\0'},
}};

struct CompSpec {
    std::string function_name;
    std::string wordlist;
    std::string command_string;
    std::string glob_pattern;
    std::string prefix;
    std::string suffix;
    std::string filter_pattern;
    std::vector<std::string> actions;
    std::vector<std::string> options;
};

struct ProgrammableCompletionRegistry {
    std::map<std::string, CompSpec> commands;
    std::optional<CompSpec> default_spec;
    std::optional<CompSpec> empty_spec;
    std::optional<CompSpec> initial_spec;
};

struct ActiveCompletionOptions {
    std::vector<std::string>* options = nullptr;
};

struct ParsedCompArgs {
    CompSpec spec;
    bool has_spec_flags = false;
    bool print_mode = false;
    bool remove_mode = false;
    bool default_flag = false;
    bool empty_flag = false;
    bool initial_flag = false;
    std::string array_name;  // compgen -V
    std::vector<std::string> operands;
};

ProgrammableCompletionRegistry& completion_registry();
ActiveCompletionOptions*& active_completion_options();
bool is_valid_compopt_name(std::string_view opt);
std::string shell_quote_arg(const std::string& value);
std::string quote_operand(const std::string& name);
bool add_unique_item(std::vector<std::string>& items, const std::string& value);
bool spec_has_option(const CompSpec& spec, std::string_view opt);
void keep_first_special_flag(bool default_flag, bool& empty_flag, bool& initial_flag);

bool parse_comp_args(const std::vector<std::string>& args, bool is_complete, const char* cmd_name,
                     ParsedCompArgs& out);

void collect_file_completions(const std::string& word, bool dirs_only,
                              std::vector<std::string>& out);

int generate_completions_from_spec(CompSpec& spec, const std::string& word,
                                   const std::string& cmd_name, const std::string& prev_word,
                                   Shell& shell, bool from_editor, std::vector<std::string>& out);

}  // namespace bash_completion

#endif  // CJSH_CORE_SRC_BUILTIN_BASH_COMPSPEC_H

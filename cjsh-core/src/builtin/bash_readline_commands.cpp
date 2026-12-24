/*
  bash_readline_commands.cpp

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

#include "bash_readline_commands.h"

#include <dirent.h>
#include <fnmatch.h>
#include <glob.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "builtin.h"
#include "builtin_help.h"
#include "cjsh_filesystem.h"
#include "cjshopt_command.h"
#include "error_out.h"
#include "interpreter.h"
#include "isocline.h"
#include "keybindings.h"
#include "keycodes.h"
#include "shell.h"
#include "shell_env.h"
#include "signal_handler.h"
#include "variable_manager.h"

namespace {

constexpr std::array<const char*, 29> kReadlineFunctions = {
    "accept-line",
    "backward-char",
    "backward-delete-char",
    "backward-kill-line",
    "backward-kill-word",
    "backward-word",
    "beginning-of-history",
    "beginning-of-line",
    "clear-screen",
    "complete",
    "delete-char",
    "emacs-editing-mode",
    "end-of-history",
    "end-of-line",
    "forward-char",
    "forward-search-history",
    "forward-word",
    "kill-line",
    "kill-word",
    "next-history",
    "possible-completions",
    "previous-history",
    "redraw-current-line",
    "reverse-search-history",
    "self-insert",
    "transpose-chars",
    "undo",
    "unix-line-discard",
    "vi-editing-mode",
};

constexpr std::array<const char*, 22> kShellKeywords = {
    "!",   "[[",       "]]", "case", "coproc", "do",   "done", "elif",  "else",  "esac", "fi",
    "for", "function", "if", "in",   "select", "then", "time", "until", "while", "{",    "}",
};

constexpr std::array<const char*, 20> kShoptNames = {
    "assoc_expand_once",
    "autocd",
    "cdspell",
    "cmdhist",
    "dotglob",
    "extdebug",
    "extglob",
    "failglob",
    "globasciiranges",
    "globstar",
    "histappend",
    "huponexit",
    "interactive_comments",
    "lastpipe",
    "nocaseglob",
    "nocasematch",
    "nullglob",
    "patsub_replacement",
    "progcomp",
    "sourcepath",
};

constexpr std::array<const char*, 22> kSetoptNames = {
    "allexport", "braceexpand", "emacs",   "errexit",   "errtrace",  "functrace",
    "globstar",  "hashall",     "history", "huponexit", "ignoreeof", "interactive-comments",
    "monitor",   "noclobber",   "noexec",  "noglob",    "nounset",   "physical",
    "pipefail",  "posix",       "verbose", "vi",
};

struct ReadlineState {
    // Keymap -> (raw keyseq -> shell command) for bind -x.
    std::map<std::string, std::map<std::string, std::string>> shell_bindings;
    // Keymap -> (raw keyseq -> readline function name).
    std::map<std::string, std::map<std::string, std::string>> function_bindings;
    // Keymap -> (raw keyseq -> macro string).
    std::map<std::string, std::map<std::string, std::string>> macro_bindings;
    // Readline variable name -> value.
    std::map<std::string, std::string> variables = {
        {"bell-style", "audible"},  {"completion-ignore-case", "off"},
        {"editing-mode", "emacs"},  {"enable-bracketed-paste", "on"},
        {"mark-directories", "on"}, {"show-all-if-ambiguous", "off"},
    };
    // Single-chord keycodes installed in isocline by bind -x.
    std::unordered_set<ic_keycode_t> bridged_keycodes;
};

ReadlineState& readline_state() {
    static ReadlineState state;
    return state;
}

std::string normalize_keymap(std::string_view keymap) {
    if (keymap.empty() || keymap == "emacs" || keymap == "emacs-standard") {
        return "emacs";
    }
    if (keymap == "vi" || keymap == "vi-move" || keymap == "vi-command") {
        return "vi-command";
    }
    if (keymap == "vi-insert") {
        return "vi-insert";
    }
    return std::string(keymap);
}

std::string trim_ascii(std::string_view text) {
    size_t start = 0;
    while (start < text.size() && std::isspace(static_cast<unsigned char>(text[start])) != 0) {
        ++start;
    }
    size_t end = text.size();
    while (end > start && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
        --end;
    }
    return std::string(text.substr(start, end - start));
}

std::string strip_matching_quotes(std::string_view text) {
    std::string trimmed = trim_ascii(text);
    if (trimmed.size() >= 2 && ((trimmed.front() == '"' && trimmed.back() == '"') ||
                                (trimmed.front() == '\'' && trimmed.back() == '\''))) {
        return trimmed.substr(1, trimmed.size() - 2);
    }
    return trimmed;
}

std::optional<ic_keycode_t> translate_readline_keyseq_to_keycode(std::string_view raw_keyseq) {
    const std::string inner = strip_matching_quotes(raw_keyseq);
    std::string spec;
    if (inner.size() == 4 && inner[0] == '\\' && inner[1] == 'C' && inner[2] == '-') {
        unsigned char ch = static_cast<unsigned char>(inner[3]);
        if (std::isalpha(ch) != 0) {
            spec = std::string("ctrl-") + static_cast<char>(std::tolower(ch));
        }
    } else if (inner.size() == 2 && inner[0] == '\\' && inner[1] == 'e') {
        spec = "escape";
    } else if (inner.size() == 3 && inner[0] == '\\' && inner[1] == 'e') {
        unsigned char ch = static_cast<unsigned char>(inner[2]);
        if (std::isalnum(ch) != 0) {
            spec = std::string("alt-") + static_cast<char>(std::tolower(ch));
        }
    } else if (inner.size() == 4 && inner[0] == '\\' && inner[1] == 'M' && inner[2] == '-') {
        unsigned char ch = static_cast<unsigned char>(inner[3]);
        if (std::isalnum(ch) != 0) {
            spec = std::string("alt-") + static_cast<char>(std::tolower(ch));
        }
    }

    if (spec.empty()) {
        return std::nullopt;
    }

    ic_keycode_t code = IC_KEY_NONE;
    if (!ic_parse_key_spec(spec.c_str(), &code)) {
        return std::nullopt;
    }
    return code;
}

bool split_binding_spec(std::string_view spec, std::string& keyseq_out, std::string& target_out) {
    std::string trimmed = trim_ascii(spec);
    if (trimmed.empty()) {
        return false;
    }

    size_t colon = std::string::npos;
    if (trimmed.front() == '"' || trimmed.front() == '\'') {
        const char quote = trimmed.front();
        bool escaped = false;
        size_t close_quote = std::string::npos;
        for (size_t i = 1; i < trimmed.size(); ++i) {
            if (escaped) {
                escaped = false;
                continue;
            }
            if (quote == '"' && trimmed[i] == '\\') {
                escaped = true;
                continue;
            }
            if (trimmed[i] == quote) {
                close_quote = i;
                break;
            }
        }
        if (close_quote == std::string::npos) {
            return false;
        }
        size_t pos = close_quote + 1;
        while (pos < trimmed.size() &&
               std::isspace(static_cast<unsigned char>(trimmed[pos])) != 0) {
            ++pos;
        }
        if (pos >= trimmed.size() || trimmed[pos] != ':') {
            return false;
        }
        colon = pos;
        keyseq_out = trimmed.substr(0, close_quote + 1);
    } else {
        colon = trimmed.find(':');
        if (colon == std::string::npos || colon == 0) {
            return false;
        }
        keyseq_out = trim_ascii(std::string_view(trimmed).substr(0, colon));
    }

    target_out = trim_ascii(std::string_view(trimmed).substr(colon + 1));
    return !keyseq_out.empty();
}

bool apply_bind_line(const std::string& line, const std::string& keymap) {
    std::string trimmed = trim_ascii(line);
    if (trimmed.empty() || trimmed.front() == '#') {
        return true;
    }

    if (trimmed.rfind("set ", 0) == 0 || trimmed.rfind("set\t", 0) == 0) {
        std::string rest = trim_ascii(std::string_view(trimmed).substr(3));
        size_t sep = rest.find_first_of(" \t");
        if (sep == std::string::npos) {
            return false;
        }
        const std::string var_name = rest.substr(0, sep);
        const std::string var_value = trim_ascii(std::string_view(rest).substr(sep + 1));
        readline_state().variables[var_name] = var_value;
        return true;
    }

    std::string keyseq;
    std::string target;
    if (!split_binding_spec(trimmed, keyseq, target)) {
        return false;
    }

    auto& state = readline_state();
    if (!target.empty() && (target.front() == '"' || target.front() == '\'')) {
        state.macro_bindings[keymap][keyseq] = strip_matching_quotes(target);
        state.function_bindings[keymap].erase(keyseq);
    } else {
        state.function_bindings[keymap][keyseq] = target;
        state.macro_bindings[keymap].erase(keyseq);
    }
    return true;
}

bool apply_bind_shell_command(const std::string& spec, const std::string& keymap) {
    std::string keyseq;
    std::string command;
    if (!split_binding_spec(spec, keyseq, command)) {
        return false;
    }
    command = strip_matching_quotes(command);
    auto& state = readline_state();
    state.shell_bindings[keymap][keyseq] = command;

    if (auto code = translate_readline_keyseq_to_keycode(keyseq);
        code.has_value() &&
        (keymap == "emacs" || state.bridged_keycodes.find(*code) == state.bridged_keycodes.end())) {
        set_custom_keybinding(*code, command, "bind -x");
        (void)ic_bind_key(*code, IC_KEY_ACTION_RUNOFF);
        state.bridged_keycodes.insert(*code);
    }
    return true;
}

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

ProgrammableCompletionRegistry& completion_registry() {
    static ProgrammableCompletionRegistry registry;
    return registry;
}

std::string shell_quote_arg(const std::string& value) {
    std::string out = "'";
    for (char ch : value) {
        if (ch == '\'') {
            out += "'\\''";
        } else {
            out.push_back(ch);
        }
    }
    out.push_back('\'');
    return out;
}

std::string format_compspec(const CompSpec& spec, const std::string& target,
                            const char* special_flag = nullptr) {
    std::string line = "complete";
    for (const auto& opt : spec.options) {
        line += " -o " + opt;
    }
    for (const auto& act : spec.actions) {
        line += " -A " + act;
    }
    if (!spec.glob_pattern.empty()) {
        line += " -G " + shell_quote_arg(spec.glob_pattern);
    }
    if (!spec.wordlist.empty()) {
        line += " -W " + shell_quote_arg(spec.wordlist);
    }
    if (!spec.command_string.empty()) {
        line += " -C " + shell_quote_arg(spec.command_string);
    }
    if (!spec.function_name.empty()) {
        line += " -F " + spec.function_name;
    }
    if (!spec.prefix.empty()) {
        line += " -P " + shell_quote_arg(spec.prefix);
    }
    if (!spec.suffix.empty()) {
        line += " -S " + shell_quote_arg(spec.suffix);
    }
    if (!spec.filter_pattern.empty()) {
        line += " -X " + shell_quote_arg(spec.filter_pattern);
    }
    if (special_flag != nullptr) {
        line += ' ';
        line += special_flag;
    } else if (!target.empty()) {
        line += ' ';
        line += target;
    }
    return line;
}

bool add_unique_item(std::vector<std::string>& items, const std::string& value) {
    if (std::find(items.begin(), items.end(), value) == items.end()) {
        items.push_back(value);
        return true;
    }
    return false;
}

std::string action_for_short_flag(char opt) {
    switch (opt) {
        case 'a':
            return "alias";
        case 'b':
            return "builtin";
        case 'c':
            return "command";
        case 'd':
            return "directory";
        case 'e':
            return "export";
        case 'f':
            return "file";
        case 'g':
            return "group";
        case 'j':
            return "job";
        case 'k':
            return "keyword";
        case 's':
            return "service";
        case 'u':
            return "user";
        case 'v':
            return "variable";
        default:
            return {};
    }
}

struct ParsedCompArgs {
    CompSpec spec;
    bool has_spec_flags = false;
    bool print_mode = false;
    bool remove_mode = false;
    bool default_flag = false;
    bool empty_flag = false;
    bool initial_flag = false;
    std::vector<std::string> operands;
};

bool parse_comp_args(const std::vector<std::string>& args, bool is_complete, const char* cmd_name,
                     ParsedCompArgs& out) {
    size_t i = 1;
    while (i < args.size()) {
        const std::string& arg = args[i];
        if (arg == "--") {
            ++i;
            break;
        }
        if (arg.size() < 2 || arg[0] != '-') {
            break;
        }

        for (size_t j = 1; j < arg.size(); ++j) {
            const char opt = arg[j];
            auto consume_value = [&](std::string& dest) -> bool {
                if (j + 1 < arg.size()) {
                    dest = arg.substr(j + 1);
                    j = arg.size();
                    return true;
                }
                if (i + 1 >= args.size()) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 cmd_name,
                                 std::string("-") + opt + ": option requires an argument",
                                 {}});
                    return false;
                }
                dest = args[++i];
                j = arg.size();
                return true;
            };

            std::string short_action = action_for_short_flag(opt);
            if (!short_action.empty()) {
                (void)add_unique_item(out.spec.actions, short_action);
                out.has_spec_flags = true;
                continue;
            }

            if (is_complete) {
                if (opt == 'p') {
                    out.print_mode = true;
                    continue;
                }
                if (opt == 'r') {
                    out.remove_mode = true;
                    continue;
                }
                if (opt == 'D') {
                    out.default_flag = true;
                    continue;
                }
                if (opt == 'E') {
                    out.empty_flag = true;
                    continue;
                }
                if (opt == 'I') {
                    out.initial_flag = true;
                    continue;
                }
            }

            std::string value;
            switch (opt) {
                case 'F':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.function_name = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'W':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.wordlist = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'C':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.command_string = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'G':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.glob_pattern = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'P':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.prefix = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'S':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.suffix = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'X':
                    if (!consume_value(value)) {
                        return false;
                    }
                    out.spec.filter_pattern = std::move(value);
                    out.has_spec_flags = true;
                    break;
                case 'A':
                    if (!consume_value(value)) {
                        return false;
                    }
                    (void)add_unique_item(out.spec.actions, value);
                    out.has_spec_flags = true;
                    break;
                case 'o':
                    if (!consume_value(value)) {
                        return false;
                    }
                    (void)add_unique_item(out.spec.options, value);
                    out.has_spec_flags = true;
                    break;
                default:
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 cmd_name,
                                 std::string("invalid option: -") + opt,
                                 {}});
                    return false;
            }
        }
        ++i;
    }

    while (i < args.size()) {
        out.operands.push_back(args[i]);
        ++i;
    }
    return true;
}

bool starts_with(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

void split_wordlist(const std::string& wordlist, std::vector<std::string>& out) {
    std::string ifs_storage;
    const std::string_view ifs = cjsh_env::get_ifs_delimiters_view(ifs_storage);
    const std::string_view delims = ifs.empty() ? std::string_view(" \t\n") : ifs;

    std::string current;
    bool in_single = false;
    bool in_double = false;
    bool escaped = false;
    bool has_token = false;

    for (char ch : wordlist) {
        if (escaped) {
            current.push_back(ch);
            escaped = false;
            has_token = true;
            continue;
        }
        if (!in_single && ch == '\\') {
            escaped = true;
            has_token = true;
            continue;
        }
        if (!in_double && ch == '\'') {
            in_single = !in_single;
            has_token = true;
            continue;
        }
        if (!in_single && ch == '"') {
            in_double = !in_double;
            has_token = true;
            continue;
        }
        if (!in_single && !in_double && delims.find(ch) != std::string_view::npos) {
            if (has_token) {
                out.push_back(std::move(current));
                current.clear();
                has_token = false;
            }
            continue;
        }
        current.push_back(ch);
        has_token = true;
    }
    if (has_token) {
        out.push_back(std::move(current));
    }
}

void collect_file_completions(const std::string& word, bool dirs_only,
                              std::vector<std::string>& out) {
    std::string dir_prefix;
    std::string base_prefix = word;
    const size_t slash = word.rfind('/');
    if (slash != std::string::npos) {
        dir_prefix = word.substr(0, slash + 1);
        base_prefix = word.substr(slash + 1);
    }

    const std::string dir_to_open = dir_prefix.empty() ? "." : dir_prefix;
    DIR* dir = opendir(dir_to_open.c_str());
    if (dir == nullptr) {
        return;
    }

    const bool show_hidden = !base_prefix.empty() && base_prefix.front() == '.';
    while (const struct dirent* ent = readdir(dir)) {
        const std::string name(ent->d_name);
        if (name == "." || name == "..") {
            continue;
        }
        if (!show_hidden && !name.empty() && name.front() == '.') {
            continue;
        }
        if (!starts_with(name, base_prefix)) {
            continue;
        }
        const std::string full = dir_prefix + name;
        if (dirs_only) {
            struct stat st{};
            if (stat(full.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
                continue;
            }
        }
        out.push_back(full);
    }
    (void)closedir(dir);
}

void collect_action_completions(const std::string& action, const std::string& word, Shell* shell,
                                std::vector<std::string>& out) {
    if (action == "file") {
        collect_file_completions(word, false, out);
        return;
    }
    if (action == "directory") {
        collect_file_completions(word, true, out);
        return;
    }
    if (action == "alias") {
        if (shell != nullptr) {
            for (const auto& [name, val] : shell->get_aliases()) {
                (void)val;
                if (starts_with(name, word)) {
                    out.push_back(name);
                }
            }
        }
        return;
    }
    if (action == "builtin" || action == "enabled") {
        if (shell != nullptr && shell->get_builtins() != nullptr) {
            for (const auto& name : shell->get_builtins()->get_builtin_commands()) {
                if (starts_with(name, word) && !shell->get_builtins()->is_builtin_disabled(name)) {
                    out.push_back(name);
                }
            }
        }
        return;
    }
    if (action == "disabled") {
        if (shell != nullptr && shell->get_builtins() != nullptr) {
            for (const auto& name : shell->get_builtins()->get_builtin_commands()) {
                if (starts_with(name, word) && shell->get_builtins()->is_builtin_disabled(name)) {
                    out.push_back(name);
                }
            }
        }
        return;
    }
    if (action == "function") {
        if (shell != nullptr && shell->get_interpreter() != nullptr) {
            for (const auto& name : shell->get_interpreter()->get_function_names()) {
                if (starts_with(name, word)) {
                    out.push_back(name);
                }
            }
        }
        return;
    }
    if (action == "keyword") {
        for (const char* kw : kShellKeywords) {
            if (starts_with(kw, word)) {
                out.emplace_back(kw);
            }
        }
        return;
    }
    if (action == "binding") {
        for (const char* fn : kReadlineFunctions) {
            if (starts_with(fn, word)) {
                out.emplace_back(fn);
            }
        }
        return;
    }
    if (action == "shopt") {
        for (const char* opt : kShoptNames) {
            if (starts_with(opt, word)) {
                out.emplace_back(opt);
            }
        }
        return;
    }
    if (action == "setopt") {
        for (const char* opt : kSetoptNames) {
            if (starts_with(opt, word)) {
                out.emplace_back(opt);
            }
        }
        return;
    }
    if (action == "signal") {
        for (const auto& sig : SignalHandler::available_signals()) {
            if (sig.name == nullptr) {
                continue;
            }
            std::string full = std::string("SIG") + sig.name;
            if (starts_with(full, word)) {
                out.push_back(std::move(full));
            }
        }
        return;
    }
    if (action == "export") {
        for (const auto& [name, val] : cjsh_env::env_vars()) {
            (void)val;
            if (starts_with(name, word)) {
                out.push_back(name);
            }
        }
        return;
    }
    if (action == "variable" || action == "arrayvar") {
        std::set<std::string> names;
        for (const auto& [name, val] : cjsh_env::env_vars()) {
            (void)val;
            if (starts_with(name, word)) {
                names.insert(name);
            }
        }
        if (shell != nullptr && shell->get_interpreter() != nullptr) {
            const auto& vm = shell->get_interpreter()->get_variable_manager();
            for (const auto& name : vm.get_global_variable_names()) {
                if (!starts_with(name, word)) {
                    continue;
                }
                if (action == "arrayvar" && !vm.is_indexed_array(name) &&
                    !vm.is_associative_array(name)) {
                    continue;
                }
                names.insert(name);
            }
        }
        out.insert(out.end(), names.begin(), names.end());
        return;
    }
    if (action == "command") {
        collect_action_completions("alias", word, shell, out);
        collect_action_completions("keyword", word, shell, out);
        collect_action_completions("function", word, shell, out);
        collect_action_completions("builtin", word, shell, out);
        for (const auto& exe :
             cjsh_filesystem::get_path_completion_candidates_with_prefix(word, true)) {
            if (starts_with(exe, word)) {
                out.push_back(exe);
            }
        }
    }
}

void generate_completions_from_spec(const CompSpec& spec, const std::string& word,
                                    const std::string& cmd_name, const std::string& prev_word,
                                    Shell* shell, std::vector<std::string>& out) {
    for (const auto& action : spec.actions) {
        collect_action_completions(action, word, shell, out);
    }

    if (!spec.glob_pattern.empty()) {
        glob_t glob_result{};
        if (glob(spec.glob_pattern.c_str(), 0, nullptr, &glob_result) == 0) {
            for (size_t i = 0; i < glob_result.gl_pathc; ++i) {
                if (glob_result.gl_pathv[i] != nullptr) {
                    out.emplace_back(glob_result.gl_pathv[i]);
                }
            }
        }
        globfree(&glob_result);
    }

    if (!spec.wordlist.empty()) {
        std::vector<std::string> words;
        split_wordlist(spec.wordlist, words);
        for (const auto& candidate : words) {
            if (starts_with(candidate, word)) {
                out.push_back(candidate);
            }
        }
    }

    if (!spec.function_name.empty() && shell != nullptr && shell->get_interpreter() != nullptr) {
        auto& vm = shell->get_interpreter()->get_variable_manager();
        (void)vm.set_indexed_array_elements("COMPREPLY", {}, true);
        const std::string call = spec.function_name + " " + shell_quote_arg(cmd_name) + " " +
                                 shell_quote_arg(word) + " " + shell_quote_arg(prev_word);
        (void)shell->execute(call);
        auto replies = vm.get_array_entries("COMPREPLY");
        for (const auto& [idx, val] : replies) {
            (void)idx;
            out.push_back(val);
        }
    }

    if (!spec.filter_pattern.empty()) {
        const bool invert = spec.filter_pattern.front() == '!';
        const std::string pattern = invert ? spec.filter_pattern.substr(1) : spec.filter_pattern;
        std::vector<std::string> filtered;
        filtered.reserve(out.size());
        for (const auto& candidate : out) {
            const bool matches = fnmatch(pattern.c_str(), candidate.c_str(), 0) == 0;
            if (invert ? matches : !matches) {
                filtered.push_back(candidate);
            }
        }
        out = std::move(filtered);
    }

    if (!spec.prefix.empty() || !spec.suffix.empty()) {
        for (auto& candidate : out) {
            if (!spec.prefix.empty()) {
                candidate.insert(0, spec.prefix);
            }
            if (!spec.suffix.empty()) {
                candidate.append(spec.suffix);
            }
        }
    }
}

bool spec_has_option(const CompSpec& spec, std::string_view opt) {
    return std::find(spec.options.begin(), spec.options.end(), opt) != spec.options.end();
}

}  // namespace

int bind_command(const std::vector<std::string>& args, Shell*) {
    if (builtin_handle_help(
            args,
            {"Usage: bind [-lpsvPSVX] [-m keymap] [-f filename] [-q name] [-u name] [-r keyseq] "
             "[-x keyseq:shell-command] [readline-line ...]",
             "Set or display Readline key bindings and variables."})) {
        return 0;
    }

    std::string keymap = "emacs";
    bool list_functions = false;
    bool print_functions = false;
    bool print_functions_reusable = false;
    bool print_macros = false;
    bool print_macros_reusable = false;
    bool print_vars = false;
    bool print_vars_reusable = false;
    bool print_shell_cmds = false;
    std::vector<std::string> query_funcs;
    std::vector<std::string> unbind_funcs;
    std::vector<std::string> remove_keys;
    std::vector<std::string> shell_specs;
    std::vector<std::string> bind_files;
    std::vector<std::string> readline_lines;

    size_t i = 1;
    while (i < args.size()) {
        const std::string& arg = args[i];
        if (arg == "--") {
            ++i;
            while (i < args.size()) {
                readline_lines.push_back(args[i]);
                ++i;
            }
            break;
        }
        if (arg.size() < 2 || arg[0] != '-') {
            readline_lines.push_back(arg);
            ++i;
            continue;
        }

        for (size_t j = 1; j < arg.size(); ++j) {
            const char opt = arg[j];
            auto consume_value = [&](std::string& dest) -> bool {
                if (j + 1 < arg.size()) {
                    dest = arg.substr(j + 1);
                    j = arg.size();
                    return true;
                }
                if (i + 1 >= args.size()) {
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "bind",
                                 std::string("-") + opt + ": option requires an argument",
                                 {}});
                    return false;
                }
                dest = args[++i];
                j = arg.size();
                return true;
            };

            std::string value;
            switch (opt) {
                case 'm':
                    if (!consume_value(value)) {
                        return 2;
                    }
                    keymap = normalize_keymap(value);
                    break;
                case 'l':
                    list_functions = true;
                    break;
                case 'p':
                    print_functions_reusable = true;
                    break;
                case 'P':
                    print_functions = true;
                    break;
                case 's':
                    print_macros_reusable = true;
                    break;
                case 'S':
                    print_macros = true;
                    break;
                case 'v':
                    print_vars_reusable = true;
                    break;
                case 'V':
                    print_vars = true;
                    break;
                case 'X':
                    print_shell_cmds = true;
                    break;
                case 'f':
                    if (!consume_value(value)) {
                        return 2;
                    }
                    bind_files.push_back(std::move(value));
                    break;
                case 'q':
                    if (!consume_value(value)) {
                        return 2;
                    }
                    query_funcs.push_back(std::move(value));
                    break;
                case 'u':
                    if (!consume_value(value)) {
                        return 2;
                    }
                    unbind_funcs.push_back(std::move(value));
                    break;
                case 'r':
                    if (!consume_value(value)) {
                        return 2;
                    }
                    remove_keys.push_back(std::move(value));
                    break;
                case 'x':
                    if (!consume_value(value)) {
                        return 2;
                    }
                    shell_specs.push_back(std::move(value));
                    break;
                default:
                    print_error({ErrorType::INVALID_ARGUMENT,
                                 "bind",
                                 std::string("invalid option: -") + opt,
                                 {}});
                    return 2;
            }
        }
        ++i;
    }

    auto& state = readline_state();
    int status = 0;

    if (list_functions) {
        for (const char* fn : kReadlineFunctions) {
            std::cout << fn << '\n';
        }
    }

    if (print_functions || print_functions_reusable) {
        const auto km_it = state.function_bindings.find(keymap);
        if (km_it != state.function_bindings.end()) {
            for (const auto& [keyseq, fn] : km_it->second) {
                if (print_functions_reusable) {
                    std::cout << keyseq << ": " << fn << '\n';
                } else {
                    std::cout << fn << " can be found on " << keyseq << ".\n";
                }
            }
        }
    }

    if (print_macros || print_macros_reusable) {
        const auto km_it = state.macro_bindings.find(keymap);
        if (km_it != state.macro_bindings.end()) {
            for (const auto& [keyseq, macro] : km_it->second) {
                if (print_macros_reusable) {
                    std::cout << keyseq << ": \"" << macro << "\"\n";
                } else {
                    std::cout << keyseq << " outputs \"" << macro << "\"\n";
                }
            }
        }
    }

    if (print_vars || print_vars_reusable) {
        for (const auto& [name, val] : state.variables) {
            if (print_vars_reusable) {
                std::cout << "set " << name << ' ' << val << '\n';
            } else {
                std::cout << name << " is set to `" << val << "'\n";
            }
        }
    }

    if (print_shell_cmds) {
        const auto km_it = state.shell_bindings.find(keymap);
        if (km_it != state.shell_bindings.end()) {
            for (const auto& [keyseq, cmd] : km_it->second) {
                std::cout << keyseq << ": \"" << cmd << "\"\n";
            }
        }
    }

    for (const auto& fn : query_funcs) {
        std::vector<std::string> keys;
        const auto km_it = state.function_bindings.find(keymap);
        if (km_it != state.function_bindings.end()) {
            for (const auto& [keyseq, target] : km_it->second) {
                if (target == fn) {
                    keys.push_back(keyseq);
                }
            }
        }
        const bool known = std::find(kReadlineFunctions.begin(), kReadlineFunctions.end(), fn) !=
                           kReadlineFunctions.end();
        if (!known && keys.empty()) {
            print_error({ErrorType::INVALID_ARGUMENT, "bind", fn + ": unknown function name", {}});
            status = 1;
        } else if (keys.empty()) {
            std::cout << fn << " is not bound to any keys.\n";
        } else {
            std::cout << fn << " can be invoked via ";
            for (size_t k = 0; k < keys.size(); ++k) {
                if (k > 0) {
                    std::cout << ", ";
                }
                std::cout << keys[k];
            }
            std::cout << ".\n";
        }
    }

    for (const auto& fn : unbind_funcs) {
        auto km_it = state.function_bindings.find(keymap);
        if (km_it != state.function_bindings.end()) {
            for (auto it = km_it->second.begin(); it != km_it->second.end();) {
                if (it->second == fn) {
                    it = km_it->second.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

    for (const auto& raw_key : remove_keys) {
        const std::string quoted =
            (!raw_key.empty() && (raw_key.front() == '"' || raw_key.front() == '\''))
                ? raw_key
                : ("\"" + raw_key + "\"");
        state.function_bindings[keymap].erase(raw_key);
        state.function_bindings[keymap].erase(quoted);
        state.macro_bindings[keymap].erase(raw_key);
        state.macro_bindings[keymap].erase(quoted);
        state.shell_bindings[keymap].erase(raw_key);
        state.shell_bindings[keymap].erase(quoted);
        if (auto code = translate_readline_keyseq_to_keycode(raw_key);
            code.has_value() && state.bridged_keycodes.erase(*code) > 0) {
            clear_custom_keybinding(*code);
            (void)ic_clear_key_binding(*code);
        }
    }

    for (const auto& file_path : bind_files) {
        std::ifstream input(file_path);
        if (!input.is_open()) {
            print_error({ErrorType::FILE_NOT_FOUND, "bind", file_path + ": cannot read file", {}});
            status = 1;
            continue;
        }
        std::string line;
        while (std::getline(input, line)) {
            (void)apply_bind_line(line, keymap);
        }
    }

    for (const auto& spec : shell_specs) {
        if (!apply_bind_shell_command(spec, keymap)) {
            print_error({ErrorType::INVALID_ARGUMENT, "bind", "invalid binding: " + spec, {}});
            status = 1;
        }
    }

    for (const auto& line : readline_lines) {
        if (!apply_bind_line(line, keymap)) {
            print_error({ErrorType::INVALID_ARGUMENT, "bind", "invalid binding: " + line, {}});
            status = 1;
        }
    }

    return status;
}

int complete_command(const std::vector<std::string>& args, Shell*) {
    if (builtin_handle_help(
            args,
            {"Usage: complete [-abcdefgjksuv] [-pr] [-DEI] [-o option] [-A action] [-G globpat] "
             "[-W wordlist] [-F function] [-C command] [-X filterpat] [-P prefix] [-S suffix] "
             "[name ...]",
             "Specify how arguments are completed for each NAME."})) {
        return 0;
    }

    ParsedCompArgs parsed;
    if (!parse_comp_args(args, true, "complete", parsed)) {
        return 2;
    }

    auto& reg = completion_registry();

    if (parsed.remove_mode) {
        int status = 0;
        if (parsed.default_flag) {
            reg.default_spec.reset();
        }
        if (parsed.empty_flag) {
            reg.empty_spec.reset();
        }
        if (parsed.initial_flag) {
            reg.initial_spec.reset();
        }
        if (!parsed.default_flag && !parsed.empty_flag && !parsed.initial_flag &&
            parsed.operands.empty()) {
            reg.commands.clear();
            reg.default_spec.reset();
            reg.empty_spec.reset();
            reg.initial_spec.reset();
            return 0;
        }
        for (const auto& name : parsed.operands) {
            if (reg.commands.erase(name) == 0) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "complete",
                             name + ": no completion specification",
                             {}});
                status = 1;
            }
        }
        return status;
    }

    const bool implicit_print = !parsed.has_spec_flags && !parsed.default_flag &&
                                !parsed.empty_flag && !parsed.initial_flag &&
                                parsed.operands.empty();
    if (parsed.print_mode || implicit_print) {
        if (parsed.operands.empty() && !parsed.default_flag && !parsed.empty_flag &&
            !parsed.initial_flag) {
            for (const auto& [name, spec] : reg.commands) {
                std::cout << format_compspec(spec, name) << '\n';
            }
            if (reg.default_spec.has_value()) {
                std::cout << format_compspec(*reg.default_spec, {}, "-D") << '\n';
            }
            if (reg.empty_spec.has_value()) {
                std::cout << format_compspec(*reg.empty_spec, {}, "-E") << '\n';
            }
            if (reg.initial_spec.has_value()) {
                std::cout << format_compspec(*reg.initial_spec, {}, "-I") << '\n';
            }
            return 0;
        }

        int status = 0;
        if (parsed.default_flag) {
            if (reg.default_spec.has_value()) {
                std::cout << format_compspec(*reg.default_spec, {}, "-D") << '\n';
            } else {
                status = 1;
            }
        }
        if (parsed.empty_flag) {
            if (reg.empty_spec.has_value()) {
                std::cout << format_compspec(*reg.empty_spec, {}, "-E") << '\n';
            } else {
                status = 1;
            }
        }
        if (parsed.initial_flag) {
            if (reg.initial_spec.has_value()) {
                std::cout << format_compspec(*reg.initial_spec, {}, "-I") << '\n';
            } else {
                status = 1;
            }
        }
        for (const auto& name : parsed.operands) {
            const auto it = reg.commands.find(name);
            if (it == reg.commands.end()) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "complete",
                             name + ": no completion specification",
                             {}});
                status = 1;
            } else {
                std::cout << format_compspec(it->second, name) << '\n';
            }
        }
        return status;
    }

    if (!parsed.default_flag && !parsed.empty_flag && !parsed.initial_flag &&
        parsed.operands.empty()) {
        print_error({ErrorType::INVALID_ARGUMENT, "complete", "no command names specified", {}});
        return 2;
    }

    if (parsed.default_flag) {
        reg.default_spec = parsed.spec;
    }
    if (parsed.empty_flag) {
        reg.empty_spec = parsed.spec;
    }
    if (parsed.initial_flag) {
        reg.initial_spec = parsed.spec;
    }
    for (const auto& name : parsed.operands) {
        reg.commands[name] = parsed.spec;
    }
    return 0;
}

int compgen_command(const std::vector<std::string>& args, Shell* shell) {
    if (builtin_handle_help(
            args,
            {"Usage: compgen [-abcdefgjksuv] [-o option] [-A action] [-G globpat] [-W wordlist] "
             "[-F function] [-C command] [-X filterpat] [-P prefix] [-S suffix] [word]",
             "Generate possible completion matches for WORD."})) {
        return 0;
    }

    ParsedCompArgs parsed;
    if (!parse_comp_args(args, false, "compgen", parsed)) {
        return 2;
    }

    const std::string word = parsed.operands.empty() ? std::string{} : parsed.operands.front();
    std::vector<std::string> candidates;
    generate_completions_from_spec(parsed.spec, word, {}, {}, shell, candidates);
    for (const auto& candidate : candidates) {
        std::cout << candidate << '\n';
    }
    return candidates.empty() ? 1 : 0;
}

ProgrammableCompletionResult bash_try_programmable_completion(Shell* shell, const std::string& line,
                                                              size_t cursor_pos,
                                                              const std::vector<std::string>& words,
                                                              size_t cword) {
    ProgrammableCompletionResult result;
    if (shell == nullptr || shell->get_interpreter() == nullptr || words.empty() ||
        !shell->get_shell_option(ShellOption::Progcomp)) {
        return result;
    }

    auto& reg = completion_registry();
    const CompSpec* spec = nullptr;
    const std::string& cmd = words[0];
    if (auto it = reg.commands.find(cmd); it != reg.commands.end()) {
        spec = &it->second;
    } else {
        const size_t slash = cmd.rfind('/');
        if (slash != std::string::npos && slash + 1 < cmd.size()) {
            const std::string base = cmd.substr(slash + 1);
            if (auto base_it = reg.commands.find(base); base_it != reg.commands.end()) {
                spec = &base_it->second;
            }
        }
    }
    if (spec == nullptr && reg.default_spec.has_value()) {
        spec = &*reg.default_spec;
    }
    if (spec == nullptr) {
        return result;
    }

    auto& vm = shell->get_interpreter()->get_variable_manager();
    (void)vm.assign_global_variable("COMP_LINE", line);
    (void)vm.assign_global_variable("COMP_POINT", std::to_string(cursor_pos));
    (void)vm.set_indexed_array_elements("COMP_WORDS", words, true);
    (void)vm.assign_global_variable("COMP_CWORD", std::to_string(cword));

    const std::string cur = cword < words.size() ? words[cword] : std::string{};
    const std::string prev =
        (cword > 0 && cword - 1 < words.size()) ? words[cword - 1] : std::string{};

    generate_completions_from_spec(*spec, cur, cmd, prev, shell, result.candidates);
    result.handled = true;
    result.nospace = spec_has_option(*spec, "nospace");
    result.filenames = spec_has_option(*spec, "filenames");
    result.fallback_default = result.candidates.empty() && (spec_has_option(*spec, "default") ||
                                                            spec_has_option(*spec, "bashdefault"));
    return result;
}

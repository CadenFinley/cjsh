/*
  programmable_completion.cpp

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

#include <dirent.h>
#include <glob.h>
#include <grp.h>
#include <netdb.h>
#include <pwd.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <fstream>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "builtin.h"
#include "cjsh_filesystem.h"
#include "compspec.h"
#include "error_out.h"
#include "exec.h"
#include "interpreter.h"
#include "isocline/isocline.h"
#include "job_control.h"
#include "job_state.h"
#include "pattern_matcher.h"
#include "programmable_completion.h"
#include "readline_keys.h"
#include "shell.h"
#include "shell_env.h"
#include "signal_handler.h"
#include "string_utils.h"
#include "variable_manager.h"

namespace {

constexpr std::array<const char*, 22> kShellKeywords = {
    "!",   "[[",       "]]", "case", "coproc", "do",   "done", "elif",  "else",  "esac", "fi",
    "for", "function", "if", "in",   "select", "then", "time", "until", "while", "{",    "}",
};

constexpr std::string_view kDefaultCompWordbreaks = " \t\n\"'><=;|&(:";
constexpr int kMaxCompletionRetries = 8;

bool starts_with(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

}  // namespace

void collect_host_completions(const std::string& word, std::vector<std::string>& out) {
    const std::string host_file = cjsh_env::shell_variable_is_set("HOSTFILE")
                                      ? cjsh_env::get_shell_variable_value("HOSTFILE")
                                      : std::string("/etc/hosts");
    std::ifstream input(host_file);
    std::string line;
    while (std::getline(input, line)) {
        std::istringstream fields(line.substr(0, line.find('#')));
        std::string field;
        (void)(fields >> field);  // The first field is the address.
        while (fields >> field) {
            if (starts_with(field, word)) {
                (void)bash_completion::add_unique_item(out, field);
            }
        }
    }
}

namespace bash_completion {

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

    while (const struct dirent* ent = readdir(dir)) {
        const std::string name(ent->d_name);
        if (name == "." || name == "..") {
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

namespace {

struct ScopedActiveCompletionOptions {
    ActiveCompletionOptions* previous;
    ActiveCompletionOptions frame;

    explicit ScopedActiveCompletionOptions(std::vector<std::string>* opts)
        : previous(active_completion_options()), frame{opts} {
        active_completion_options() = &frame;
    }
    ~ScopedActiveCompletionOptions() {
        active_completion_options() = previous;
    }
};

void collect_job_completions(std::optional<JobState> state, const std::string& word,
                             std::vector<std::string>& out) {
    auto& manager = JobManager::instance();
    manager.update_job_statuses();
    for (const auto& job : manager.get_all_jobs()) {
        if (state.has_value() && job->state.load() != *state) {
            continue;
        }
        const std::string name = job->command.substr(0, job->command.find_first_of(" \t\n"));
        if (starts_with(name, word)) {
            out.push_back(name);
        }
    }
}

template <typename Names>
void collect_matching_names(const Names& names, const std::string& word,
                            std::vector<std::string>& out) {
    for (const auto& name : names) {
        if (starts_with(name, word)) {
            out.emplace_back(name);
        }
    }
}

// Read every entry of a system database. NEXT returns nullptr after the last entry.
template <typename Next, typename Name>
std::set<std::string> system_names(Next next, Name name) {
    std::set<std::string> names;
    while (const auto* entry = next()) {
        (void)names.insert(entry->*name);
    }
    return names;
}

void collect_builtin_completions(std::optional<bool> enabled, const std::string& word, Shell& shell,
                                 std::vector<std::string>& out) {
    for (const auto& [name, is_enabled] : shell.get_builtins()->list_builtins_with_status(false)) {
        if (starts_with(name, word) && enabled.value_or(is_enabled) == is_enabled) {
            out.push_back(name);
        }
    }
}

void collect_action_completions(const std::string& action, const std::string& word, Shell& shell,
                                std::vector<std::string>& out) {
    auto& variables = shell.get_interpreter()->get_variable_manager();
    if (action == "file") {
        collect_file_completions(word, false, out);
    } else if (action == "directory") {
        collect_file_completions(word, true, out);
    } else if (action == "alias") {
        std::set<std::string> names;
        for (const auto& entry : shell.get_aliases()) {
            (void)names.insert(entry.first);
        }
        collect_matching_names(names, word, out);
    } else if (action == "builtin") {
        collect_builtin_completions(std::nullopt, word, shell, out);
    } else if (action == "enabled") {
        collect_builtin_completions(true, word, shell, out);
    } else if (action == "disabled") {
        collect_builtin_completions(false, word, shell, out);
    } else if (action == "helptopic") {
        collect_matching_names(std::array<const char*, 1>{"[["}, word, out);
        collect_builtin_completions(std::nullopt, word, shell, out);
    } else if (action == "function") {
        collect_matching_names(shell.get_interpreter()->get_function_names(), word, out);
    } else if (action == "keyword") {
        collect_matching_names(kShellKeywords, word, out);
    } else if (action == "binding") {
        collect_matching_names(bash_readline::kReadlineFunctions, word, out);
    } else if (action == "shopt" || action == "setopt") {
        const bool shopt = action == "shopt";
        std::set<std::string> names;
        if (!shopt) {
            names.insert({"interactive-comments", "posix"});
        }
        for (const auto& descriptor : get_shell_option_descriptors()) {
            if (descriptor.shopt == shopt) {
                names.insert(descriptor.name);
            }
        }
        collect_matching_names(names, word, out);
    } else if (action == "signal") {
        for (const auto& sig : SignalHandler::available_signals()) {
            if (sig.name != nullptr && starts_with(sig.name, word)) {
                out.emplace_back(sig.name);
            }
        }
    } else if (action == "export") {
        collect_matching_names(cjsh_env::exported_variable_names(), word, out);
    } else if (action == "variable" || action == "arrayvar") {
        auto names = variables.get_variable_names();
        std::sort(names.begin(), names.end());
        if (action == "arrayvar") {
            names.erase(std::remove_if(names.begin(), names.end(),
                                       [&](const std::string& name) {
                                           return !variables.is_indexed_array(name) &&
                                                  !variables.is_associative_array(name);
                                       }),
                        names.end());
        }
        collect_matching_names(names, word, out);
    } else if (action == "user") {
        setpwent();
        collect_matching_names(system_names(getpwent, &passwd::pw_name), word, out);
        endpwent();
    } else if (action == "group") {
        setgrent();
        collect_matching_names(system_names(getgrent, &group::gr_name), word, out);
        endgrent();
    } else if (action == "service") {
        setservent(0);
        collect_matching_names(system_names(getservent, &servent::s_name), word, out);
        endservent();
    } else if (action == "hostname") {
        collect_host_completions(word, out);
    } else if (action == "job") {
        collect_job_completions(std::nullopt, word, out);
    } else if (action == "running") {
        collect_job_completions(JobState::RUNNING, word, out);
    } else if (action == "stopped") {
        collect_job_completions(JobState::STOPPED, word, out);
    } else if (action == "command") {
        for (const char* source : {"alias", "keyword", "function", "enabled"}) {
            collect_action_completions(source, word, shell, out);
        }
        collect_matching_names(
            cjsh_filesystem::get_path_completion_candidates_with_prefix(word, true), word, out);
    }
}

// In a filter pattern, & stands for WORD and \\& for a literal &.
std::string expand_filter_pattern(std::string_view pattern, const std::string& word) {
    std::string out;
    for (size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] == '\\' && i + 1 < pattern.size()) {
            if (pattern[++i] != '&') {
                out.push_back('\\');
            }
            out.push_back(pattern[i]);
        } else if (pattern[i] == '&') {
            out += word;
        } else {
            out.push_back(pattern[i]);
        }
    }
    return out;
}

}  // namespace

int generate_completions_from_spec(CompSpec& spec, const std::string& word,
                                   const std::string& cmd_name, const std::string& prev_word,
                                   Shell& shell, bool from_editor, std::vector<std::string>& out) {
    int func_status = 0;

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
        try {
            collect_matching_names(shell.get_interpreter()->expand_word_list(spec.wordlist), word,
                                   out);
        } catch (const std::runtime_error& error) {
            if (!from_editor) {
                throw;
            }
            // An error in a word list must not end the interactive shell.
            const bool terminal_suspended = ic_suspend_readline_terminal();
            print_error({ErrorType::RUNTIME_ERROR, "complete", error.what(), {}});
            if (terminal_suspended) {
                (void)ic_resume_readline_terminal();
            }
        }
    }

    if (!spec.command_string.empty()) {
        const std::string call = spec.command_string + " " + shell_quote_arg(cmd_name) + " " +
                                 shell_quote_arg(word) + " " + shell_quote_arg(prev_word);
        auto captured = exec_utils::execute_with_stdout_capture(
            [&]() -> int { return shell.execute(call); }, true);
        size_t start = 0;
        while (start < captured.output.size()) {
            size_t nl = captured.output.find('\n', start);
            if (nl == std::string::npos) {
                nl = captured.output.size();
            }
            std::string item = captured.output.substr(start, nl - start);
            if (!item.empty() && item.back() == '\r') {
                item.pop_back();
            }
            if (!item.empty()) {
                out.push_back(std::move(item));
            }
            start = nl + 1;
        }
    }

    if (!spec.function_name.empty()) {
        auto& vm = shell.get_interpreter()->get_variable_manager();
        (void)vm.set_indexed_array_elements("COMPREPLY", {}, true);
        const std::string call = spec.function_name + " " + shell_quote_arg(cmd_name) + " " +
                                 shell_quote_arg(word) + " " + shell_quote_arg(prev_word);
        const ScopedActiveCompletionOptions opt_scope(from_editor ? &spec.options : nullptr);
        const bool terminal_suspended = from_editor && ic_suspend_readline_terminal();
        func_status = shell.execute(call);
        if (terminal_suspended) {
            (void)ic_resume_readline_terminal();
        }
        if (func_status == 124) {
            return func_status;
        }
        auto replies = vm.get_array_entries("COMPREPLY");
        for (const auto& [idx, val] : replies) {
            (void)idx;
            out.push_back(val);
        }
    }

    if (!spec.filter_pattern.empty()) {
        const bool invert = spec.filter_pattern.front() == '!';
        const std::string pattern = expand_filter_pattern(
            std::string_view(spec.filter_pattern).substr(invert ? 1 : 0), word);
        const PatternMatcher matcher;
        const bool ignore_case = shell.get_shell_option(ShellOption::Nocasematch);
        std::vector<std::string> filtered;
        filtered.reserve(out.size());
        for (const auto& candidate : out) {
            const bool matches =
                ignore_case ? matcher.matches_pattern(string_utils::to_lower_copy(candidate),
                                                      string_utils::to_lower_copy(pattern))
                            : matcher.matches_pattern(candidate, pattern);
            if (matches == invert) {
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

    return func_status;
}

}  // namespace bash_completion

namespace {

void split_comp_line_words(const std::string& line, size_t cursor_pos, std::string_view wordbreaks,
                           std::vector<std::string>& words_out, size_t& cword_out,
                           size_t& cur_start_out) {
    words_out.clear();
    const size_t clamped_cursor = std::min(cursor_pos, line.size());

    struct WordSpan {
        std::string text;
        size_t start = 0;
        size_t end = 0;
        bool is_separator = false;
    };
    std::vector<WordSpan> spans;

    std::string current;
    size_t current_start = 0;
    bool in_word = false;
    bool in_single = false;
    bool in_double = false;
    bool escaped = false;

    auto flush_word = [&](size_t end_pos) {
        if (in_word) {
            spans.push_back(WordSpan{std::move(current), current_start, end_pos, false});
            current.clear();
            in_word = false;
        }
    };

    for (size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (escaped) {
            if (!in_word) {
                in_word = true;
                current_start = i - 1;
            }
            current.push_back(ch);
            escaped = false;
            continue;
        }
        if (!in_single && ch == '\\') {
            if (!in_word) {
                in_word = true;
                current_start = i;
            }
            escaped = true;
            continue;
        }
        if (!in_double && ch == '\'') {
            if (!in_word) {
                in_word = true;
                current_start = i;
            }
            in_single = !in_single;
            continue;
        }
        if (!in_single && ch == '"') {
            if (!in_word) {
                in_word = true;
                current_start = i;
            }
            in_double = !in_double;
            continue;
        }
        if (!in_single && !in_double && wordbreaks.find(ch) != std::string_view::npos) {
            flush_word(i);
            if (ch != ' ' && ch != '\t' && ch != '\n') {
                spans.push_back(WordSpan{std::string(1, ch), i, i + 1, true});
            }
            continue;
        }
        if (!in_word) {
            in_word = true;
            current_start = i;
        }
        current.push_back(ch);
    }
    flush_word(line.size());

    if (spans.empty()) {
        words_out.emplace_back();
        cword_out = 0;
        cur_start_out = clamped_cursor;
        return;
    }

    bool located = false;
    for (size_t idx = 0; idx < spans.size(); ++idx) {
        const auto& span = spans[idx];
        if (!located && clamped_cursor <= span.end) {
            if (clamped_cursor < span.start) {
                words_out.emplace_back();
                cword_out = words_out.size() - 1;
                cur_start_out = clamped_cursor;
                located = true;
            } else if (!span.is_separator) {
                cword_out = words_out.size();
                cur_start_out = span.start;
                located = true;
            } else if (clamped_cursor == span.start) {
                words_out.emplace_back();
                cword_out = words_out.size() - 1;
                cur_start_out = clamped_cursor;
                located = true;
            } else {
                // Cursor sits immediately after a non-whitespace separator token.
                words_out.push_back(span.text);
                if (idx + 1 < spans.size() && spans[idx + 1].start == clamped_cursor &&
                    !spans[idx + 1].is_separator) {
                    cword_out = words_out.size();
                    cur_start_out = spans[idx + 1].start;
                } else {
                    words_out.emplace_back();
                    cword_out = words_out.size() - 1;
                    cur_start_out = clamped_cursor;
                }
                located = true;
                continue;
            }
        }
        words_out.push_back(span.text);
    }

    if (!located) {
        words_out.emplace_back();
        cword_out = words_out.size() - 1;
        cur_start_out = clamped_cursor;
    }
}

const bash_completion::CompSpec* lookup_completion_spec(
    const bash_completion::ProgrammableCompletionRegistry& reg,
    const std::vector<std::string>& words, bool is_empty_line, bool is_command_pos) {
    if (is_empty_line) {
        return reg.empty_spec.has_value() ? &*reg.empty_spec : nullptr;
    }
    if (is_command_pos) {
        return reg.initial_spec.has_value() ? &*reg.initial_spec : nullptr;
    }
    if (words.empty()) {
        return nullptr;
    }

    const std::string& cmd = words[0];
    if (auto it = reg.commands.find(cmd); it != reg.commands.end()) {
        return &it->second;
    }
    const size_t slash = cmd.rfind('/');
    if (slash != std::string::npos && slash + 1 < cmd.size()) {
        const std::string base = cmd.substr(slash + 1);
        if (auto base_it = reg.commands.find(base); base_it != reg.commands.end()) {
            return &base_it->second;
        }
    }
    if (reg.default_spec.has_value()) {
        return &*reg.default_spec;
    }
    return nullptr;
}

}  // namespace

ProgrammableCompletionResult bash_try_programmable_completion(Shell* shell, const std::string& line,
                                                              size_t cursor_pos, bool is_empty_line,
                                                              bool is_command_pos) {
    ProgrammableCompletionResult result;
    if (shell == nullptr || shell->get_interpreter() == nullptr ||
        !shell->get_shell_option(ShellOption::Progcomp)) {
        return result;
    }

    const std::string wordbreaks = cjsh_env::shell_variable_is_set("COMP_WORDBREAKS")
                                       ? cjsh_env::get_shell_variable_value("COMP_WORDBREAKS")
                                       : std::string(kDefaultCompWordbreaks);

    std::vector<std::string> comp_words;
    size_t comp_cword = 0;
    size_t cur_start = 0;
    split_comp_line_words(line, cursor_pos, wordbreaks, comp_words, comp_cword, cur_start);

    const auto& reg = bash_completion::completion_registry();
    auto& vm = shell->get_interpreter()->get_variable_manager();

    for (int attempt = 0; attempt < kMaxCompletionRetries; ++attempt) {
        const bash_completion::CompSpec* stored_spec =
            lookup_completion_spec(reg, comp_words, is_empty_line, is_command_pos);
        if (stored_spec == nullptr) {
            return result;
        }

        bash_completion::CompSpec active_spec = *stored_spec;
        const size_t clamped_cursor = std::min(cursor_pos, line.size());
        (void)vm.assign_global_variable("COMP_LINE", line);
        (void)vm.assign_global_variable("COMP_POINT", std::to_string(clamped_cursor));
        (void)vm.set_indexed_array_elements("COMP_WORDS", comp_words, true);
        (void)vm.assign_global_variable("COMP_CWORD", std::to_string(comp_cword));
        (void)vm.assign_global_variable("COMP_TYPE", "9");
        (void)vm.assign_global_variable("COMP_KEY", "9");

        const std::string cmd = comp_words.empty() ? std::string{} : comp_words[0];
        const std::string cur = comp_cword < comp_words.size() ? comp_words[comp_cword] : "";
        const std::string prev = (comp_cword > 0 && comp_cword - 1 < comp_words.size())
                                     ? comp_words[comp_cword - 1]
                                     : std::string{};

        result.candidates.clear();
        const int func_status = bash_completion::generate_completions_from_spec(
            active_spec, cur, cmd, prev, *shell, true, result.candidates);

        (void)vm.unset_variable("COMP_LINE");
        (void)vm.unset_variable("COMP_POINT");
        (void)vm.unset_variable("COMP_WORDS");
        (void)vm.unset_variable("COMP_CWORD");
        (void)vm.unset_variable("COMP_TYPE");
        (void)vm.unset_variable("COMP_KEY");

        if (func_status == 124) {
            continue;
        }

        result.handled = true;
        result.nospace = bash_completion::spec_has_option(active_spec, "nospace");
        result.filenames = bash_completion::spec_has_option(active_spec, "filenames");
        result.noquote = bash_completion::spec_has_option(active_spec, "noquote");
        result.dirnames = bash_completion::spec_has_option(active_spec, "dirnames");
        result.plusdirs = bash_completion::spec_has_option(active_spec, "plusdirs");
        result.nosort = bash_completion::spec_has_option(active_spec, "nosort");
        result.replace_len = clamped_cursor >= cur_start ? (clamped_cursor - cur_start) : 0;
        result.fallback_default = result.candidates.empty() &&
                                  (bash_completion::spec_has_option(active_spec, "default") ||
                                   bash_completion::spec_has_option(active_spec, "bashdefault"));

        if (!result.nosort && result.candidates.size() > 1) {
            std::sort(result.candidates.begin(), result.candidates.end());
            result.candidates.erase(std::unique(result.candidates.begin(), result.candidates.end()),
                                    result.candidates.end());
        }
        return result;
    }

    return result;
}

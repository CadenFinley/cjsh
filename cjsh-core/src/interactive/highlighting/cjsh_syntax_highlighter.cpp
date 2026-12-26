/*
  cjsh_syntax_highlighter.cpp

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

#include "cjsh_syntax_highlighter.h"
#include <dirent.h>
#include <algorithm>
#include <cstdint>

#include <cctype>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "agent_mode.h"
#include "cjsh_filesystem.h"
#include "command_analysis.h"
#include "command_lookup.h"
#include "function_evaluator.h"
#include "highlight_helpers.h"
#include "input_analysis.h"
#include "isocline.h"
#include "parser_utils.h"
#include "shell.h"
#include "shell_env.h"
#include "syntax_tree.h"
#include "token_classifier.h"
#include "token_constants.h"
#include "word_scanner.h"

namespace {

bool is_grouping_delimiter_token(const std::string& token) {
    return token == "(" || token == ")" || token == "{" || token == "}";
}

bool is_opening_grouping_delimiter_token(const std::string& token) {
    return token == "(" || token == "{";
}

enum class ExistingPathType : std::uint8_t {
    None,
    RegularFile,
    Other,
    Unresolved
};

constexpr size_t kMaxHighlightCacheEntries = 64;

bool is_plain_basename(const std::string& token) {
    return token != "." && token != ".." && token.find_first_of("/\\~$'\"") == std::string::npos;
}

struct HighlightPathContext {
    std::optional<std::string> cwd;
    std::string previous_directory;
    std::optional<std::vector<std::string>> executables;
    size_t executable_scan_count = 0;
    bool executables_sorted = false;
    std::optional<std::unordered_set<std::string>> commands;
    // A redraw sees one snapshot; never retain filesystem or shell-state answers
    // across callbacks. Repeated words in multiline input need only one lookup.
    // Cap each cache so large inputs with unique words do not allocate per token.
    std::unordered_map<std::string, command_analysis::CommandTokenClassification> classifications;
    std::unordered_set<std::string> input_functions;
    std::unordered_map<std::string, ExistingPathType> argument_paths;
    std::unordered_map<std::string, bool> split_candidates;
    size_t basename_lookups = 0;
    size_t directory_entry_limit = 0;
    bool directory_observed = false;
    std::optional<std::unordered_map<std::string, ExistingPathType>> directory_paths;

    std::optional<ExistingPathType> classify_basename(const std::string& token) {
        if (directory_entry_limit == 0 || !is_plain_basename(token)) {
            return std::nullopt;
        }
        // Short commands are cheaper to inspect directly. For a large redraw,
        // a bounded directory snapshot avoids a stat for every missing word.
        if (++basename_lookups < kMaxHighlightCacheEntries) {
            return std::nullopt;
        }
        if (!directory_observed) {
            directory_observed = true;
            initialize();
            std::unique_ptr<DIR, decltype(&closedir)> entries(opendir(cwd->c_str()), &closedir);
            if (entries) {
                std::vector<std::pair<std::string, ExistingPathType>> observed;
                observed.reserve(directory_entry_limit);
                bool complete = true;
                while (true) {
                    errno = 0;
                    const dirent* entry = readdir(entries.get());
                    if (!entry) {
                        complete = errno == 0;
                        break;
                    }
                    if (std::strcmp(entry->d_name, ".") == 0 ||
                        std::strcmp(entry->d_name, "..") == 0) {
                        continue;
                    }
                    if (observed.size() >= directory_entry_limit) {
                        complete = false;
                        break;
                    }
                    ExistingPathType type = ExistingPathType::Unresolved;
#if defined(DT_REG) && defined(DT_DIR)
                    if (entry->d_type == DT_REG) {
                        type = ExistingPathType::RegularFile;
                    } else if (entry->d_type == DT_DIR) {
                        type = ExistingPathType::Other;
                    }
#endif
                    observed.emplace_back(entry->d_name, type);
                }
                if (complete) {
                    directory_paths.emplace();
                    directory_paths->reserve(observed.size());
                    for (auto& [name, type] : observed) {
                        directory_paths->emplace(std::move(name), type);
                    }
                }
            }
        }
        if (!directory_paths) {
            return std::nullopt;
        }
        const auto entry = directory_paths->find(token);
        if (entry == directory_paths->end()) {
            return ExistingPathType::None;
        }
        return entry->second == ExistingPathType::Unresolved
                   ? std::nullopt
                   : std::optional<ExistingPathType>{entry->second};
    }

    command_analysis::CommandTokenClassification classify(const std::string& token,
                                                          size_t absolute_start) {
        // Quick history substitution is only recognized at the start of the input.
        if (!token.empty() && token.front() == '^') {
            return command_analysis::classify_command_token(token, absolute_start, shell.get());
        }
        if (input_functions.count(token) != 0) {
            return {command_analysis::CommandTokenKind::AvailableCommand, true};
        }
        const auto found = classifications.find(token);
        if (found != classifications.end()) {
            return found->second;
        }
        const auto result =
            command_analysis::classify_command_token(token, absolute_start, shell.get());
        if (classifications.size() < kMaxHighlightCacheEntries) {
            classifications.emplace(token, result);
        }
        return result;
    }

    void initialize() {
        if (!cwd.has_value()) {
            cwd = cjsh_filesystem::safe_current_directory();
            previous_directory = shell ? shell->get_previous_directory() : "";
        }
    }

    const std::unordered_set<std::string>& available_commands() {
        if (!commands.has_value()) {
            commands = shell ? shell->get_available_commands() : std::unordered_set<std::string>{};
        }
        return *commands;
    }

    const std::vector<std::string>& executables_in_path() {
        if (!executables.has_value()) {
            executables = cjsh_filesystem::get_path_completion_candidates();
        }
        // A typical redraw checks only one split typo. Amortize the sort over
        // many lookups: building the index for a short paste costs more than a
        // scan, but rescanning all PATH names for thousands of words is costly.
        if (!executables_sorted && ++executable_scan_count >= 128) {
            std::sort(executables->begin(), executables->end());
            executables_sorted = true;
        }
        return *executables;
    }
};

ExistingPathType classify_existing_path_argument(const std::string& token,
                                                 HighlightPathContext& paths) {
    if (token.empty() || token == "-") {
        return ExistingPathType::None;
    }

    const auto found = paths.argument_paths.find(token);
    if (found != paths.argument_paths.end()) {
        return found->second;
    }
    if (const auto type = paths.classify_basename(token)) {
        return *type;
    }
    // Plain basenames need no shell expansion or absolute-path normalization.
    // This also keeps the fallback cheap in directories too large to snapshot.
    std::filesystem::path path_to_check(token);
    if (!is_plain_basename(token)) {
        paths.initialize();
        path_to_check =
            cjsh_filesystem::resolve_shell_token_path(token, *paths.cwd, paths.previous_directory);
    }
    std::error_code status_error;
    const std::filesystem::file_status status =
        std::filesystem::status(path_to_check, status_error);
    const auto result = status_error || !std::filesystem::exists(status) ? ExistingPathType::None
                        : std::filesystem::is_regular_file(status) ? ExistingPathType::RegularFile
                                                                   : ExistingPathType::Other;
    if (paths.argument_paths.size() >= kMaxHighlightCacheEntries) {
        paths.argument_paths.clear();
    }
    paths.argument_paths.emplace(token, result);
    return result;
}

bool has_nearby_split_merge_candidate(const std::string& first_token,
                                      const std::string& second_token,
                                      HighlightPathContext& paths) {
    if (first_token.length() < 2 || second_token.length() < 2) {
        return false;
    }

    // Include the boundary: different word splits can have the same concatenation.
    const std::string key = first_token + '\0' + second_token;
    const auto found = paths.split_candidates.find(key);
    if (found != paths.split_candidates.end()) {
        return found->second;
    }
    constexpr size_t kMaxGapChars = 1;
    const size_t min_candidate_length = first_token.length() + second_token.length();
    const size_t max_candidate_length = min_candidate_length + kMaxGapChars;

    auto matches_candidate = [&](const std::string& candidate) {
        if (candidate.length() < min_candidate_length ||
            candidate.length() > max_candidate_length) {
            return false;
        }

        if (candidate.rfind(first_token, 0) != 0) {
            return false;
        }

        return candidate.compare(candidate.length() - second_token.length(), second_token.length(),
                                 second_token) == 0;
    };

    for (const auto& candidate : paths.available_commands()) {
        if (matches_candidate(candidate)) {
            if (paths.split_candidates.size() < kMaxHighlightCacheEntries) {
                paths.split_candidates.emplace(key, true);
            }
            return true;
        }
    }

    const auto& executables = paths.executables_in_path();
    auto begin = executables.begin();
    auto end = executables.end();
    if (paths.executables_sorted) {
        begin = std::lower_bound(begin, end, first_token);
        end = begin;
        while (end != executables.end() && end->rfind(first_token, 0) == 0) {
            ++end;
        }
    }
    const bool result = std::any_of(begin, end, [&](const std::string& candidate) {
        return matches_candidate(candidate) &&
               !cjsh_filesystem::find_executable_in_path(candidate).empty();
    });
    if (paths.split_candidates.size() < kMaxHighlightCacheEntries) {
        paths.split_candidates.emplace(key, result);
    }
    return result;
}

void highlight_command_range(ic_highlight_env_t* henv, const syntax::QuoteMap& quotes,
                             const std::string& analysis, size_t cmd_start, size_t cmd_end,
                             const std::unordered_set<std::string>& comparison_ops,
                             HighlightPathContext& paths, bool reuse_quotes = false) {
    using namespace token_classifier;
    using namespace highlight_helpers;

    if (cmd_start >= cmd_end ||
        !ic_highlight_is_visible(henv, static_cast<long>(cmd_start), static_cast<long>(cmd_end))) {
        return;
    }

    std::string cmd_str(analysis.c_str() + cmd_start, cmd_end - cmd_start);

    // One scan of the command gives all its tokens.
    const auto tokens = reuse_quotes ? command_analysis::split_tokens(cmd_str, quotes)
                                     : command_analysis::split_tokens(cmd_str);
    if (tokens.empty()) {
        return;
    }
    const size_t first_token_start = tokens[0].first;
    const size_t first_token_end = tokens[0].second;

    std::string token = cmd_str.substr(first_token_start, first_token_end - first_token_start);
    bool is_sudo_command = (token == "sudo");
    size_t absolute_token_start = cmd_start + first_token_start;
    size_t first_token_length = first_token_end - first_token_start;

    if (token.rfind("((", 0) == 0) {
        const auto& regions = quotes.scan().regions;
        const auto region = std::lower_bound(
            regions.begin(), regions.end(), absolute_token_start,
            [](const syntax::Region& entry, size_t offset) { return entry.span.begin < offset; });
        if (region != regions.end() && region->span.begin == absolute_token_start &&
            region->kind == syntax::RegionKind::Arithmetic) {
            ic_highlight(henv, static_cast<long>(absolute_token_start),
                         static_cast<long>(region->span.end - absolute_token_start),
                         "cjsh-arithmetic");
            return;
        }
    }

    const auto classification = paths.classify(token, absolute_token_start);
    const bool first_token_unknown = !classification.known;

    bool highlight_split_unknown_second_token = false;
    size_t split_second_token_absolute_start = 0;
    size_t split_second_token_length = 0;
    if (first_token_unknown && tokens.size() >= 2) {
        const size_t second_token_start = tokens[1].first;
        const size_t second_token_end = tokens[1].second;
        const bool has_third_token = tokens.size() >= 3;
        if (!has_third_token && command_lookup::token_allows_split_command_merge(token)) {
            std::string second_token =
                cmd_str.substr(second_token_start, second_token_end - second_token_start);
            if (command_lookup::token_allows_split_command_merge(second_token)) {
                const size_t absolute_second_token_start = cmd_start + second_token_start;
                const bool merged_token_known =
                    paths.classify(token + second_token, absolute_token_start).known;
                const bool merged_token_near_match =
                    !merged_token_known &&
                    has_nearby_split_merge_candidate(token, second_token, paths);

                if (merged_token_known || merged_token_near_match) {
                    highlight_split_unknown_second_token = true;
                    split_second_token_absolute_start = absolute_second_token_start;
                    split_second_token_length = second_token_end - second_token_start;
                }
            }
        }
    }

    size_t next_region = 0;
    const char* command_style = nullptr;
    using Kind = command_analysis::CommandTokenKind;
    if (is_grouping_delimiter_token(token)) {
        command_style = "cjsh-operator";
    } else {
        switch (classification.kind) {
            case Kind::Variable:
                highlight_variable_assignment(henv, quotes, absolute_token_start, token,
                                              next_region);
                break;
            case Kind::Empty:
            case Kind::HistoryExpansion:
                break;
            case Kind::ExplicitPath:
            case Kind::External:
                command_style = classification.known ? "cjsh-system" : "cjsh-unknown-command";
                break;
            case Kind::Abbreviation:
            case Kind::Builtin:
            case Kind::AvailableCommand:
                command_style = "cjsh-builtin";
                break;
            case Kind::Keyword:
                command_style = "cjsh-keyword";
                break;
            case Kind::Directory:
                command_style = "cjsh-path-exists";
                break;
            case Kind::Unknown:
                command_style = "cjsh-unknown-command";
                break;
        }
    }
    if (command_style != nullptr) {
        ic_highlight(henv, static_cast<long>(absolute_token_start),
                     static_cast<long>(first_token_length), command_style);
    }

    bool recurse_into_nested_command = (token_constants::inline_command_keywords().find(token) !=
                                        token_constants::inline_command_keywords().end()) ||
                                       is_opening_grouping_delimiter_token(token);

    if (recurse_into_nested_command) {
        size_t nested_start = first_token_end;
        while (nested_start < cmd_str.size() &&
               (std::isspace(static_cast<unsigned char>(cmd_str[nested_start])) != 0)) {
            nested_start++;
        }
        if (nested_start < cmd_str.size()) {
            highlight_command_range(henv, quotes, analysis, cmd_start + nested_start, cmd_end,
                                    comparison_ops, paths);
        }
        return;
    }

    bool is_cd_command = (token == "cd");
    // A missing path is an error only where the shell must open it. Other words
    // with a slash (branches, URLs, output files) can be valid without a file.
    // highlight_input_redirection_target handles the `<` operand.
    const bool requires_existing_path =
        is_cd_command || token == "pushd" || token == "source" || token == ".";
    for (size_t token_index = 1; token_index < tokens.size(); ++token_index) {
        const size_t arg_start = tokens[token_index].first;
        const size_t arg_end = tokens[token_index].second;
        size_t absolute_arg_start = cmd_start + arg_start;
        size_t arg_length = arg_end - arg_start;
        if (!ic_highlight_is_visible(henv, static_cast<long>(absolute_arg_start),
                                     static_cast<long>(cmd_start + arg_end))) {
            continue;
        }
        std::string arg = cmd_str.substr(arg_start, arg_length);

        if (highlight_split_unknown_second_token && token_index == 1 &&
            absolute_arg_start == split_second_token_absolute_start &&
            arg_length == split_second_token_length) {
            ic_highlight(henv, static_cast<long>(absolute_arg_start), static_cast<long>(arg_length),
                         "cjsh-unknown-command");
            continue;
        }

        if (is_redirection_operator(arg) || comparison_ops.count(arg) > 0) {
            ic_highlight(henv, static_cast<long>(absolute_arg_start), static_cast<long>(arg_length),
                         "cjsh-operator");
        }

        else if (is_variable_reference(arg)) {
            highlight_variable_assignment(henv, quotes, absolute_arg_start, arg, next_region);
        }

        else if (is_grouping_delimiter_token(arg)) {
            ic_highlight(henv, static_cast<long>(absolute_arg_start), static_cast<long>(arg_length),
                         "cjsh-operator");
        }

        else if (arg == "((" || arg == "))") {
            ic_highlight(henv, static_cast<long>(absolute_arg_start), static_cast<long>(arg_length),
                         "cjsh-arithmetic");
        }

        else if (command_lookup::is_shell_keyword(arg)) {
            ic_highlight(henv, static_cast<long>(absolute_arg_start), static_cast<long>(arg_length),
                         "cjsh-keyword");
        }

        else if (is_option(arg)) {
            ic_highlight(henv, static_cast<long>(absolute_arg_start), static_cast<long>(arg_length),
                         "cjsh-option");
        }

        else if (is_numeric_literal(arg)) {
            ic_highlight(henv, static_cast<long>(absolute_arg_start), static_cast<long>(arg_length),
                         "cjsh-number");
        }

        else {
            char quote_type = 0;
            if (is_quoted_string(arg, quote_type)) {
                ic_highlight(henv, static_cast<long>(absolute_arg_start),
                             static_cast<long>(arg_length), "cjsh-string");
            } else if (is_sudo_command && token_index == 1) {
                if (!command_analysis::token_is_history_expansion(arg, absolute_arg_start)) {
                    if (arg.rfind("./", 0) == 0) {
                        // This runs in a C callback, so filesystem errors must not throw.
                        std::error_code status_error;
                        if (!std::filesystem::is_regular_file(arg, status_error)) {
                            ic_highlight(henv, static_cast<long>(absolute_arg_start),
                                         static_cast<long>(arg_length), "cjsh-unknown-command");
                        } else {
                            ic_highlight(henv, static_cast<long>(absolute_arg_start),
                                         static_cast<long>(arg_length), "cjsh-system");
                        }
                    } else {
                        bool is_abbreviation = false;
                        if (shell != nullptr && shell->get_interactive_mode()) {
                            const auto& abbreviations = shell->get_abbreviations();
                            is_abbreviation = abbreviations.find(arg) != abbreviations.end();
                        }

                        if (is_abbreviation || (shell && shell->get_aliases().count(arg) != 0) ||
                            command_lookup::has_shell_function(arg, shell.get()) ||
                            command_lookup::is_shell_builtin(arg, shell.get())) {
                            ic_highlight(henv, static_cast<long>(absolute_arg_start),
                                         static_cast<long>(arg_length), "cjsh-builtin");
                        } else if (is_external_command(arg)) {
                            ic_highlight(henv, static_cast<long>(absolute_arg_start),
                                         static_cast<long>(arg_length), "cjsh-system");
                        } else {
                            ic_highlight(henv, static_cast<long>(absolute_arg_start),
                                         static_cast<long>(arg_length), "cjsh-unknown-command");
                        }
                    }
                }
            } else if (is_cd_command && (arg == "~" || arg == "-")) {
                ic_highlight(henv, static_cast<long>(absolute_arg_start),
                             static_cast<long>(arg_length), "cjsh-path-exists");
            } else if (is_glob_pattern(arg)) {
                ic_highlight(henv, static_cast<long>(absolute_arg_start),
                             static_cast<long>(arg_length), "cjsh-glob-pattern");
            } else {
                const ExistingPathType path_type = classify_existing_path_argument(arg, paths);
                if (path_type == ExistingPathType::RegularFile) {
                    ic_highlight(henv, static_cast<long>(absolute_arg_start),
                                 static_cast<long>(arg_length), "cjsh-file-argument");
                } else if (path_type == ExistingPathType::Other) {
                    ic_highlight(henv, static_cast<long>(absolute_arg_start),
                                 static_cast<long>(arg_length), "cjsh-path-exists");
                } else if (requires_existing_path) {
                    ic_highlight(henv, static_cast<long>(absolute_arg_start),
                                 static_cast<long>(arg_length), "cjsh-path-not-exists");
                }
            }
        }

        if (!is_variable_reference(arg) &&
            (arg.find('$') != std::string::npos || arg.find('`') != std::string::npos)) {
            highlight_quotes_and_variables(henv, quotes, absolute_arg_start, arg_length);
        }
    }
}

// `<` is a command separator, so its operand is not in a command range.
void highlight_input_redirection_target(ic_highlight_env_t* henv, const syntax::QuoteMap& quotes,
                                        const std::string& analysis, size_t start,
                                        HighlightPathContext& paths) {
    const size_t len = analysis.size();
    while (start < len && std::isspace(static_cast<unsigned char>(analysis[start])) != 0) {
        ++start;
    }
    size_t end = start;
    while (end < len &&
           (!quotes.plain(end) || (std::isspace(static_cast<unsigned char>(analysis[end])) == 0 &&
                                   std::strchr(";&|<>()", analysis[end]) == nullptr))) {
        ++end;
    }
    const std::string word = analysis.substr(start, end - start);
    // Leave expansions and quoted words alone: the raw text is not the path.
    if (word.empty() || word.find_first_of("$`'\"\\*?[") != std::string::npos ||
        !ic_highlight_is_visible(henv, static_cast<long>(start), static_cast<long>(end))) {
        return;
    }
    const ExistingPathType path_type = classify_existing_path_argument(word, paths);
    ic_highlight(henv, static_cast<long>(start), static_cast<long>(word.size()),
                 path_type == ExistingPathType::RegularFile ? "cjsh-file-argument"
                 : path_type == ExistingPathType::Other     ? "cjsh-path-exists"
                                                            : "cjsh-path-not-exists");
}

}  // namespace

void SyntaxHighlighter::initialize_syntax_highlighting() {
    if (config::syntax_highlighting_enabled) {
        ic_set_default_highlighter(SyntaxHighlighter::highlight, nullptr);
        (void)ic_enable_highlight(true);
    } else {
        ic_set_default_highlighter(nullptr, nullptr);
        (void)ic_enable_highlight(false);
    }
}

void SyntaxHighlighter::highlight(ic_highlight_env_t* henv, const char* input, void*) {
    const cjsh_filesystem::ScopedInteractivePathLookup path_lookup;
    using namespace token_classifier;
    using namespace highlight_helpers;
    using namespace token_constants;

    size_t len = std::strlen(input);
    if (len == 0) {
        return;
    }

    const std::string_view input_view(input, len);
    const auto agent_prefix_length = agent_mode::matching_trigger_prefix_length(input_view);
    if (agent_prefix_length.has_value()) {
        ic_highlight(henv, 0L, static_cast<long>(*agent_prefix_length), "cjsh-agent-prefix");
        if (*agent_prefix_length < len) {
            ic_highlight(henv, static_cast<long>(*agent_prefix_length),
                         static_cast<long>(len - *agent_prefix_length), "cjsh-agent-request");
        }
        return;
    }

    // The status line reads the same analysis, so both see the same commands.
    const auto analysis = input_analysis::analyze(input_view, input_analysis::Slot::Other);
    const auto& quotes = analysis->quotes;
    for (size_t i = input_view.find_first_of("()[]{}"); i != std::string_view::npos;
         i = input_view.find_first_of("()[]{}", i + 1)) {
        const auto quote = quotes.quote(i);
        if (quote == syntax::Quote::Single || quote == syntax::Quote::DollarSingle) {
            ic_highlight_brace_skip(henv, static_cast<long>(i));
        }
    }
    const auto& heredoc_ranges = analysis->heredocs;
    // Here-document text is blank in `masked`, with the same offsets and newlines.
    input = analysis->masked.c_str();
    const auto highlight_heredocs = [&] {
        for (const auto& range : heredoc_ranges) {
            ic_highlight(henv, static_cast<long>(range.start),
                         static_cast<long>(range.end - range.start),
                         range.is_delimiter ? "cjsh-heredoc-delimiter" : "cjsh-string");
        }
    };

    const auto& comment_ranges = analysis->comments;
    const std::string& sanitized_input = analysis->sanitized;

    const auto& comparison_ops = token_constants::comparison_operators();
    HighlightPathContext paths;
    // Bound the cost of an unsuccessful scan by the amount of input, and build
    // the name index only after obtaining a complete listing.
    if (len >= 1024) {
        const size_t spaces = std::count_if(sanitized_input.begin(), sanitized_input.end(),
                                            [](unsigned char c) { return std::isspace(c); });
        if (spaces >= 512) {
            paths.directory_entry_limit =
                std::clamp(spaces / 8, kMaxHighlightCacheEntries, size_t{1024});
        }
    }

    (void)command_analysis::visit_command_ranges(
        sanitized_input,
        [&](size_t command_start, size_t command_end) {
            const auto command = std::string_view(sanitized_input)
                                     .substr(command_start, command_end - command_start);
            if (const auto header = function_evaluator::parse_function_header(command, true)) {
                const std::string& function_name = header->name;
                if (is_valid_identifier(function_name)) {
                    paths.input_functions.insert(function_name);
                    ic_highlight(henv, static_cast<long>(command_start + header->name_start),
                                 static_cast<long>(function_name.size()),
                                 "cjsh-function-definition");
                    const size_t paren =
                        command.find("()", header->name_start + function_name.size());
                    if (paren != std::string::npos) {
                        ic_highlight(henv, static_cast<long>(command_start + paren), 2L,
                                     "cjsh-function-definition");
                    }
                    if (header->opening != '\0' && header->opening != 'k') {
                        ic_highlight(henv, static_cast<long>(command_start + header->body_start),
                                     1L, "cjsh-operator");
                    }
                    if (header->opening != '\0') {
                        const size_t body_start =
                            header->body_start + (header->opening == 'k' ? 0 : 1);
                        const size_t body = command.find_first_not_of(" \t\r\n", body_start);
                        if (body != std::string::npos) {
                            highlight_command_range(henv, quotes, sanitized_input,
                                                    command_start + body, command_end,
                                                    comparison_ops, paths);
                        }
                    }
                    return true;
                }
            }

            const bool whole_input = command_start == 0 && command_end == len &&
                                     comment_ranges.empty() && heredoc_ranges.empty();
            highlight_command_range(henv, quotes, sanitized_input, command_start, command_end,
                                    comparison_ops, paths, whole_input);
            return true;
        },
        [&](size_t separator_start, const command_analysis::CommandSeparator& separator) {
            if (separator.skip_brace_matching) {
                ic_highlight_brace_skip(henv, static_cast<long>(separator_start));
            }
            if ((separator.length > 0) && separator.is_operator) {
                ic_highlight(henv, static_cast<long>(separator_start),
                             static_cast<long>(separator.length), "cjsh-operator");
                // The scanner splits `<<<` into `<<` and `<`.
                if (separator.length == 1 && sanitized_input[separator_start] == '<' &&
                    (separator_start == 0 || sanitized_input[separator_start - 1] != '<')) {
                    highlight_input_redirection_target(henv, quotes, sanitized_input,
                                                       separator_start + 1, paths);
                }
            }
        },
        &quotes);

    if (config::history_expansion_enabled) {
        highlight_history_expansions(henv, input, quotes, len);
    }

    size_t scan_start = 0;
    for (const auto& range : comment_ranges) {
        if (range.start > scan_start) {
            size_t segment_len = range.start - scan_start;
            highlight_quotes_and_variables(henv, quotes, scan_start, segment_len);
            highlight_compound_redirections(henv, input, quotes, scan_start, segment_len);
        }
        scan_start = range.end;
    }
    if (scan_start < len) {
        size_t segment_len = len - scan_start;
        highlight_quotes_and_variables(henv, quotes, scan_start, segment_len);
        highlight_compound_redirections(henv, input, quotes, scan_start, segment_len);
    }

    for (const auto& range : comment_ranges) {
        if (range.end > range.start) {
            ic_highlight(henv, static_cast<long>(range.start),
                         static_cast<long>(range.end - range.start), "cjsh-comment");
        }
    }

    highlight_heredocs();
}

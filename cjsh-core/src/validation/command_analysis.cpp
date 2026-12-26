/*
  command_analysis.cpp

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

#include "command_analysis.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cjsh_filesystem.h"
#include "command_lookup.h"
#include "shell.h"
#include "shell_env.h"
#include "syntax_tree.h"
#include "token_classifier.h"
#include "validation_common.h"
#include "word_scanner.h"

namespace command_analysis {

std::vector<std::pair<size_t, size_t>> split_tokens(const std::string& cmd) {
    return split_tokens(cmd, syntax::QuoteMap(cmd));
}

std::vector<std::pair<size_t, size_t>> split_tokens(const std::string& cmd,
                                                    const syntax::QuoteMap& quotes) {
    const std::vector<size_t> ends = shell_validation::internal::substitution_ends(quotes);
    std::vector<std::pair<size_t, size_t>> tokens;
    const size_t len = cmd.length();
    size_t cursor = 0;
    for (;;) {
        while (cursor < len && (std::isspace(static_cast<unsigned char>(cmd[cursor])) != 0)) {
            ++cursor;
        }
        if (cursor >= len) {
            return tokens;
        }
        size_t end = cursor;
        while (end < len) {
            if (ends[end] > end) {
                end = ends[end];
            } else if (!quotes.quoted(end) &&
                       std::isspace(static_cast<unsigned char>(cmd[end])) != 0) {
                break;
            } else {
                ++end;
            }
        }
        end = std::min(end, len);
        tokens.emplace_back(cursor, end);
        cursor = end;
    }
}

bool extract_next_token(const std::string& cmd, size_t& cursor, size_t& token_start,
                        size_t& token_end) {
    for (const auto& [begin, end] : split_tokens(cmd)) {
        if (begin >= cursor) {
            token_start = begin;
            token_end = cursor = end;
            return true;
        }
    }
    cursor = cmd.size();
    return false;
}

namespace {

std::string resolve_token_path(const std::string& token, const Shell* shell) {
    std::string path_token = token;
    if (token.find_first_of("\\\"'") != std::string::npos) {
        const syntax::QuoteMap quotes(token);
        const auto& scan = quotes.scan();
        if (scan.complete && scan.tokens.size() == 1 &&
            scan.tokens.front().kind == syntax::ScanTokenKind::Word &&
            scan.tokens.front().span.begin == 0 && scan.tokens.front().span.end == token.size() &&
            std::all_of(scan.regions.begin(), scan.regions.end(),
                        [](const syntax::Region& region) { return region.closed; })) {
            path_token.clear();
            for (size_t i = 0; i < token.size(); ++i) {
                if (!quotes.mark(i) && (token[i] != '\n' || !quotes.escaped(i))) {
                    path_token += token[i];
                }
            }
            // A quoted or escaped tilde names a literal path.
            if (!path_token.empty() && path_token.front() == '~' && token.front() != '~') {
                path_token.insert(0, "./");
            }
        }
    }
    const std::string previous_directory =
        (shell != nullptr) ? shell->get_previous_directory() : "";
    return cjsh_filesystem::resolve_shell_token_path(
        path_token, cjsh_filesystem::safe_current_directory(), previous_directory);
}

}  // namespace

bool token_is_history_expansion(const std::string& token, size_t absolute_cmd_start) {
    if (!config::history_expansion_enabled || token.empty()) {
        return false;
    }

    if (token[0] == '!') {
        return true;
    }

    if (token[0] == '^' && absolute_cmd_start == 0) {
        return true;
    }

    return false;
}

CommandTokenClassification classify_command_token(
    const std::string& token, size_t absolute_cmd_start, Shell* shell,
    const std::unordered_set<std::string>& available_commands) {
    using namespace token_classifier;
    using Kind = CommandTokenKind;
    if (token.empty()) {
        return {Kind::Empty, true};
    }
    if (is_variable_reference(token)) {
        return {Kind::Variable, true};
    }
    if (token_is_history_expansion(token, absolute_cmd_start)) {
        return {Kind::HistoryExpansion, true};
    }
    if (cjsh_filesystem::token_has_explicit_path_hint(token)) {
        std::error_code ec;
        return {Kind::ExplicitPath, std::filesystem::exists(resolve_token_path(token, shell), ec)};
    }
    if (shell != nullptr && shell->get_interactive_mode() &&
        shell->get_abbreviations().count(token) != 0) {
        return {Kind::Abbreviation, true};
    }
    if (token == "(" || token == ")" || command_lookup::is_shell_keyword(token)) {
        return {Kind::Keyword, true};
    }
    if (command_lookup::is_shell_builtin(token, shell)) {
        return {Kind::Builtin, true};
    }

    bool directory = false;
    if (command_lookup::should_auto_cd_token(token, shell, &directory)) {
        return {Kind::Directory, true};
    }

    const bool available = available_commands.count(token) != 0 ||
                           (shell != nullptr && shell->get_aliases().count(token) != 0) ||
                           command_lookup::has_shell_function(token, shell);
    const bool known = available || is_external_command(token);
    // Directories retain their path style even when an alias/function/executable takes
    // precedence over automatic cd during command execution.
    return {directory   ? Kind::Directory
            : available ? Kind::AvailableCommand
            : known     ? Kind::External
                        : Kind::Unknown,
            known};
}

bool is_known_command_token(const std::string& token, size_t absolute_cmd_start, Shell* shell,
                            const std::unordered_set<std::string>& available_commands) {
    return classify_command_token(token, absolute_cmd_start, shell, available_commands).known;
}

std::string sanitize_input_for_analysis(const std::string& input,
                                        std::vector<CommentRange>* comment_ranges) {
    return sanitize_input_for_analysis(input, syntax::QuoteMap(input), comment_ranges);
}

std::string sanitize_input_for_analysis(std::string_view input, const syntax::QuoteMap& quotes,
                                        std::vector<CommentRange>* comment_ranges) {
    std::string sanitized(input);
    for (const syntax::Region& region : quotes.scan().regions) {
        if (region.kind != syntax::RegionKind::Comment) {
            continue;
        }
        const size_t begin = region.span.begin;
        size_t end = std::min(region.span.end, input.size());
        if (end > begin && input[end - 1] == '\r') {
            --end;
        }
        std::fill(sanitized.begin() + static_cast<std::ptrdiff_t>(begin),
                  sanitized.begin() + static_cast<std::ptrdiff_t>(end), ' ');
        if (comment_ranges != nullptr && end > begin) {
            comment_ranges->push_back({begin, end});
        }
    }
    return sanitized;
}

CommandSeparator scan_command_separator(const std::string& analysis, size_t index) {
    CommandSeparator match;
    const size_t len = analysis.size();
    if (index >= len) {
        return match;
    }

    char current = analysis[index];
    if ((current == '>' || current == '<') && index + 1 < len && analysis[index + 1] == '&') {
        return match;
    }
    if (index + 2 < len && current == '&' && analysis[index + 1] == '^' &&
        analysis[index + 2] == '!') {
        match.length = 3;
        match.is_operator = true;
        return match;
    }

    if (index + 1 < len) {
        char next = analysis[index + 1];
        if ((current == '&' && next == '&') || (current == '&' && next == '^') ||
            (current == '|' && next == '|') || (current == '>' && next == '>') ||
            (current == '<' && next == '<') || (current == '&' && next == '>')) {
            match.length = 2;
            match.is_operator = true;
            return match;
        }
        if (current == '\r' && next == '\n') {
            match.length = 2;
            match.is_operator = false;
            return match;
        }
    }

    if (current == '|' || current == ';' || current == '>' || current == '<') {
        match.length = 1;
        match.is_operator = true;
        return match;
    }

    if (current == '&' && (index == len - 1 || analysis[index + 1] != '&')) {
        if (index > 0 && (analysis[index - 1] == '>' || analysis[index - 1] == '<')) {
            return match;
        }
        match.length = 1;
        match.is_operator = true;
        return match;
    }

    if (current == '\n' || current == '\r') {
        match.length = 1;
        match.is_operator = false;
        return match;
    }

    return match;
}

namespace {

bool separator_is_redirection_operator(const std::string& analysis, size_t separator_start,
                                       const CommandSeparator& separator) {
    if (!separator.is_operator || separator.length == 0 || separator_start >= analysis.size()) {
        return false;
    }

    const char first = analysis[separator_start];
    if (first == '>' || first == '<') {
        return true;
    }

    return separator.length >= 2 && first == '&' && separator_start + 1 < analysis.size() &&
           analysis[separator_start + 1] == '>';
}

size_t find_command_end(const std::string& analysis, const syntax::QuoteMap& quotes,
                        const std::vector<size_t>& ends, size_t start) {
    const size_t len = analysis.size();
    size_t cmd_end = start;
    while (cmd_end < len) {
        if (cmd_end < ends.size() && ends[cmd_end] > cmd_end) {
            cmd_end = ends[cmd_end];
            continue;
        }
        if (!quotes.quoted(cmd_end) && scan_command_separator(analysis, cmd_end).length > 0) {
            break;
        }
        cmd_end++;
    }
    return std::min(cmd_end, len);
}

}  // namespace

size_t find_command_end(const std::string& analysis, size_t start) {
    const syntax::QuoteMap quotes(analysis);
    return find_command_end(analysis, quotes, shell_validation::internal::substitution_ends(quotes),
                            start);
}

namespace {

struct CasePatternRange {
    syntax::Span span;
    std::vector<syntax::Span> operators;
};

std::vector<CasePatternRange> case_pattern_ranges(const std::string& analysis,
                                                  const syntax::QuoteMap& quotes) {
    if (analysis.find("case") == std::string::npos) {
        return {};
    }
    enum class Phase : std::uint8_t {
        Subject,
        In,
        Patterns,
        Body
    };
    struct CaseState {
        Phase phase = Phase::Subject;
        CasePatternRange pattern;
        bool pattern_has_content = false;
    };

    const auto word_is = [&](const syntax::ScanToken& token, std::string_view word) {
        if (token.kind != syntax::ScanTokenKind::Word ||
            token.span.end - token.span.begin != word.size() ||
            analysis.compare(token.span.begin, word.size(), word) != 0) {
            return false;
        }
        for (size_t i = token.span.begin; i < token.span.end; ++i) {
            if (!quotes.plain(i)) {
                return false;
            }
        }
        return true;
    };
    std::vector<CaseState> cases;
    std::vector<CasePatternRange> ranges;
    bool command_start = true;
    const auto finish_pattern = [&](CaseState& state, size_t end) {
        state.pattern.span.end = end;
        if (state.pattern.span.begin < end) {
            ranges.push_back(std::move(state.pattern));
        }
        state.pattern = {};
    };

    for (const syntax::ScanToken& token : quotes.scan().tokens) {
        const bool plain_word = token.kind != syntax::ScanTokenKind::Newline;
        const bool reserved_case = plain_word && word_is(token, "case");
        const bool reserved_esac = plain_word && word_is(token, "esac");
        if (token.kind == syntax::ScanTokenKind::Operator) {
            const std::string_view op(analysis.data() + token.span.begin,
                                      token.span.end - token.span.begin);
            if (!cases.empty()) {
                CaseState& state = cases.back();
                if (state.phase == Phase::Patterns && op == ")") {
                    state.pattern.operators.push_back(token.span);
                    finish_pattern(state, token.span.end);
                    state.phase = Phase::Body;
                } else if (state.phase == Phase::Body &&
                           (op == ";;" || op == ";&" || op == ";;&")) {
                    state.phase = Phase::Patterns;
                    state.pattern.span.begin = token.span.end;
                    state.pattern_has_content = false;
                } else if (state.phase == Phase::Patterns) {
                    state.pattern.operators.push_back(token.span);
                    state.pattern_has_content = true;
                }
            }
            command_start = !separator_is_redirection_operator(
                analysis, token.span.begin, {token.span.end - token.span.begin, true});
            continue;
        }
        if (token.kind == syntax::ScanTokenKind::Newline) {
            command_start = true;
            continue;
        }

        if (command_start && reserved_case &&
            (cases.empty() || cases.back().phase != Phase::Patterns)) {
            cases.push_back({});
        } else if (!cases.empty()) {
            CaseState& state = cases.back();
            if (state.phase == Phase::Subject) {
                state.phase = Phase::In;
            } else if (state.phase == Phase::In && word_is(token, "in")) {
                state.phase = Phase::Patterns;
                state.pattern.span.begin = token.span.end;
            } else if (state.phase == Phase::Patterns && reserved_esac &&
                       !state.pattern_has_content) {
                finish_pattern(state, token.span.begin);
                cases.pop_back();
            } else if (state.phase == Phase::Patterns) {
                state.pattern_has_content = true;
            } else if (reserved_esac && command_start) {
                cases.pop_back();
            }
        }

        command_start = command_start &&
                        (word_is(token, "then") || word_is(token, "do") || word_is(token, "else") ||
                         word_is(token, "elif") || word_is(token, "{") || word_is(token, "!") ||
                         word_is(token, "if") || word_is(token, "while") ||
                         word_is(token, "until") || word_is(token, "time"));
    }

    for (CaseState& state : cases) {
        if (state.phase == Phase::Patterns) {
            finish_pattern(state, analysis.size());
        }
    }
    return ranges;
}

}  // namespace

bool visit_command_ranges(
    const std::string& analysis,
    const std::function<bool(size_t command_start, size_t command_end)>& visit_command,
    const std::function<void(size_t separator_start, const CommandSeparator&)>& visit_separator,
    const syntax::QuoteMap* source_quotes) {
    const size_t length = analysis.size();
    const syntax::QuoteMap own_quotes(source_quotes == nullptr ? std::string_view(analysis)
                                                               : std::string_view());
    const syntax::QuoteMap& quotes = source_quotes == nullptr ? own_quotes : *source_quotes;
    const std::vector<size_t> ends = shell_validation::internal::substitution_ends(quotes);
    const std::vector<CasePatternRange> patterns = case_pattern_ranges(analysis, quotes);
    size_t pattern_index = 0;
    size_t position = 0;
    bool next_range_is_redirection_operand = false;

    while (position < length) {
        while (pattern_index < patterns.size() && patterns[pattern_index].span.end <= position) {
            ++pattern_index;
        }
        if (pattern_index < patterns.size() && patterns[pattern_index].span.begin <= position) {
            const CasePatternRange& pattern = patterns[pattern_index++];
            if (visit_separator) {
                for (const syntax::Span& op : pattern.operators) {
                    const bool skip_brace_matching =
                        op.end - op.begin == 1 &&
                        (analysis[op.begin] == '(' || analysis[op.begin] == ')');
                    visit_separator(op.begin, {op.end - op.begin, true, skip_brace_matching});
                }
            }
            position = pattern.span.end;
            next_range_is_redirection_operand = false;
            continue;
        }

        size_t command_end = find_command_end(analysis, quotes, ends, position);
        if (pattern_index < patterns.size() && patterns[pattern_index].span.begin < command_end) {
            command_end = patterns[pattern_index].span.begin;
        }
        size_t command_start = position;
        // A "(" that opens a subshell is an operator, and the command starts after it.
        // "((" opens an arithmetic command instead.
        for (;;) {
            while (command_start < command_end &&
                   std::isspace(static_cast<unsigned char>(analysis[command_start])) != 0) {
                ++command_start;
            }
            if (command_start >= command_end || analysis[command_start] != '(' ||
                quotes.quoted(command_start) ||
                (command_start + 1 < length && analysis[command_start + 1] == '(')) {
                break;
            }
            if (visit_separator) {
                visit_separator(command_start, {1, true});
            }
            ++command_start;
        }

        if (command_start < command_end && !next_range_is_redirection_operand && visit_command &&
            !visit_command(command_start, command_end)) {
            return false;
        }

        position = command_end;
        if (position >= length) {
            break;
        }

        const auto separator = scan_command_separator(analysis, position);
        if (separator.length == 0) {
            next_range_is_redirection_operand = false;
            ++position;
            continue;
        }

        if (visit_separator) {
            visit_separator(position, separator);
        }
        next_range_is_redirection_operand =
            separator_is_redirection_operator(analysis, position, separator);
        position += separator.length;
    }

    return true;
}

}  // namespace command_analysis

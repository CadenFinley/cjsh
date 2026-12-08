/*
  command_analysis.h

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

#ifndef CJSH_CORE_SRC_VALIDATION_COMMAND_ANALYSIS_H
#define CJSH_CORE_SRC_VALIDATION_COMMAND_ANALYSIS_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "word_scanner.h"

class Shell;

namespace command_analysis {

struct CommentRange {
    size_t start = 0;
    size_t end = 0;
};

struct CommandSeparator {
    size_t length = 0;
    bool is_operator = false;
    bool skip_brace_matching = false;
};

// The [begin, end) offsets of each token of cmd, from one scan. A token ends at an
// unquoted blank that is not inside a substitution.
std::vector<std::pair<size_t, size_t>> split_tokens(const std::string& cmd);
// The next token at or after cursor. Each call scans cmd, so use split_tokens to
// read all tokens of a long command.
bool extract_next_token(const std::string& cmd, size_t& cursor, size_t& token_start,
                        size_t& token_end);

bool token_has_explicit_path_hint(const std::string& token);
std::string resolve_token_path(const std::string& token, const Shell* shell);
bool token_is_history_expansion(const std::string& token, size_t absolute_cmd_start);

enum class CommandTokenKind : std::uint8_t {
    Empty,
    Variable,
    HistoryExpansion,
    ExplicitPath,
    Abbreviation,
    Keyword,
    Builtin,
    Directory,
    AvailableCommand,
    External,
    Unknown
};

struct CommandTokenClassification {
    CommandTokenKind kind;
    bool known;
};

CommandTokenClassification classify_command_token(
    const std::string& token, size_t absolute_cmd_start, Shell* shell,
    const std::unordered_set<std::string>& available_commands = {});

bool is_known_command_token(const std::string& token, size_t absolute_cmd_start, Shell* shell,
                            const std::unordered_set<std::string>& available_commands = {});

// Replace each comment that the lexer finds with spaces. The second form reads the
// comments from quotes, a QuoteMap of input or of a text with the same offsets.
std::string sanitize_input_for_analysis(const std::string& input,
                                        std::vector<CommentRange>* comment_ranges = nullptr);
std::string sanitize_input_for_analysis(const std::string& input, const syntax::QuoteMap& quotes,
                                        std::vector<CommentRange>* comment_ranges = nullptr);

CommandSeparator scan_command_separator(const std::string& analysis, size_t index);
bool separator_is_redirection_operator(const std::string& analysis, size_t separator_start,
                                       const CommandSeparator& separator);
size_t find_command_end(const std::string& analysis, size_t start);
bool visit_command_ranges(
    const std::string& analysis,
    const std::function<bool(size_t command_start, size_t command_end)>& visit_command,
    const std::function<void(size_t separator_start, const CommandSeparator&)>& visit_separator =
        nullptr,
    // The quotes of the original input, when analysis has the same offsets. When
    // null, the lexer reads analysis.
    const syntax::QuoteMap* source_quotes = nullptr);

}  // namespace command_analysis

#endif  // CJSH_CORE_SRC_VALIDATION_COMMAND_ANALYSIS_H

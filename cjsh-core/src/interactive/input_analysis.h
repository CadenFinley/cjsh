/*
  input_analysis.h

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

#ifndef CJSH_CORE_SRC_INTERACTIVE_INPUT_ANALYSIS_H
#define CJSH_CORE_SRC_INTERACTIVE_INPUT_ANALYSIS_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "shell_dialect.h"
#include "validation/command_analysis.h"
#include "word_scanner.h"

// One scan of the editor input, shared by the syntax highlighter and the status line.
// Both read the same command boundaries, so they cannot disagree about the input.
namespace input_analysis {

struct HeredocRange {
    size_t start;
    size_t end;
    bool is_delimiter;
};

struct InputAnalysis {
    InputAnalysis(std::string text, std::string ctype_locale, config::ShellDialect shell_dialect,
                  bool extended_glob);

    std::string input;  // the text as typed
    std::string locale;
    config::ShellDialect dialect;
    bool extglob;
    syntax::QuoteMap quotes;  // quotes of `input`
    std::vector<HeredocRange> heredocs;
    // `input` with here-document bodies and delimiters as blanks. Newlines and offsets
    // stay, so command analysis never reads here-document text as commands.
    std::string masked;
    std::vector<command_analysis::CommentRange> comments;
    // `masked` with comments also as blanks. Command analysis reads this text.
    std::string sanitized;
};

// Which cache entry a caller fills on a miss. A lookup reads both entries.
enum class Slot : std::uint8_t {
    Editor,  // the status line: always the current editor input
    Other    // the highlighter: the editor input, or a menu row
};

// The analysis of `input` with the current locale, dialect, and extglob setting. The
// highlighter highlights menu rows too. Those fill the Other entry, so the Editor entry
// keeps the editor input across a menu redraw. An Editor lookup that finds the input in
// the Other entry moves it, and a new Editor entry frees a large Other entry. So at most
// one large analysis stays in memory.
std::shared_ptr<const InputAnalysis> analyze(std::string_view input, Slot slot);

// Drop the Editor entry. The status line calls this when it is turned off.
void forget_editor_input();

std::vector<HeredocRange> find_heredoc_ranges(const syntax::QuoteMap& quotes);

}  // namespace input_analysis

#endif  // CJSH_CORE_SRC_INTERACTIVE_INPUT_ANALYSIS_H

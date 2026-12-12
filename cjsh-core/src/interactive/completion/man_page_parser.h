/*
  man_page_parser.h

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

#ifndef CJSH_CORE_SRC_INTERACTIVE_COMPLETION_MAN_PAGE_PARSER_H
#define CJSH_CORE_SRC_INTERACTIVE_COMPLETION_MAN_PAGE_PARSER_H

#include <string>
#include <vector>

#include "completion_spec.h"

// Text parsing for man pages. These functions read no files and run no commands.
namespace man_page_parser {

// Remove carriage returns and backspace overstrikes from raw man output.
std::string sanitize_man_output(const std::string& raw);

// Read the options and subcommands that the man page of doc_target documents.
std::vector<completion_specs::CompletionEntry> parse_man_text(const std::string& doc_target,
                                                              const std::string& man_text);

// Return the one-line description from the NAME section, or an empty string.
std::string extract_command_summary(const std::string& doc_target, const std::string& man_text);

std::string normalize_subcommand_token(const std::string& token);
bool is_token_allowed_for_combination(const std::string& token);

}  // namespace man_page_parser

#endif  // CJSH_CORE_SRC_INTERACTIVE_COMPLETION_MAN_PAGE_PARSER_H

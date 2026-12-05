/*
  function_evaluator.h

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

#ifndef CJSH_CORE_SRC_INTERPRETER_FUNCTION_EVALUATOR_H
#define CJSH_CORE_SRC_INTERPRETER_FUNCTION_EVALUATOR_H

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "syntax_tree.h"

namespace function_evaluator {

struct FunctionHeader {
    std::string name;
    size_t body_start;
    char opening;
    char closing;
};

std::optional<FunctionHeader> parse_function_header(const std::string& source,
                                                    bool allow_missing_body = false);
size_t find_function_body_end(const std::string& source, const FunctionHeader& header);

struct SyntaxValidationCache {
    std::optional<std::pair<int, bool>> validated_options;
};

struct FunctionDefinition {
    std::vector<std::string> body_lines;
    bool uses_subshell_body = false;
    SyntaxValidationCache syntax_cache;
    // A function that the tree path defined: a list with one command, the body, and
    // the source text that its spans index. tree_line counts the lines before it.
    std::shared_ptr<const std::string> tree_source;
    std::shared_ptr<const syntax::List> tree_list;
    size_t tree_line = 0;
};

using FunctionMap = std::unordered_map<std::string, std::shared_ptr<FunctionDefinition>>;

struct FunctionParseResult {
    bool found;
    std::string remaining_line;
};

FunctionParseResult parse_and_register_functions(
    const std::string& line, const std::vector<std::string>& lines, size_t& line_index,
    FunctionMap& functions, const std::function<std::string(const std::string&)>& trim_func,
    const std::function<std::string(const std::string&)>& strip_comment_func,
    const std::function<std::vector<std::string>(const std::string&)>& parse_lines_func);

bool has_function(const FunctionMap& functions, const std::string& name);

std::vector<std::string> get_function_names(const FunctionMap& functions);

}  // namespace function_evaluator

#endif  // CJSH_CORE_SRC_INTERPRETER_FUNCTION_EVALUATOR_H

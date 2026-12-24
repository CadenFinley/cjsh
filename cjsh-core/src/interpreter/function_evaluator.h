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
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "syntax_tree.h"

namespace function_evaluator {

struct FunctionHeader {
    std::string name;
    size_t name_start;
    size_t body_start;
    char opening;
    char closing;
};

std::optional<FunctionHeader> parse_function_header(std::string_view source,
                                                    bool allow_missing_body = false);
size_t find_function_body_end(const std::string& source, const FunctionHeader& header);

struct FunctionDefinition {
    // A function that the tree path defined: a list with one command, the body, and
    // the source text that its spans index. tree_line counts the lines before it.
    std::shared_ptr<const std::string> tree_source;
    std::shared_ptr<const syntax::List> tree_list;
    size_t tree_line = 0;
    std::string defined_source;
};

using FunctionMap = std::unordered_map<std::string, std::shared_ptr<FunctionDefinition>>;

bool has_function(const FunctionMap& functions, const std::string& name);

std::vector<std::string> get_function_names(const FunctionMap& functions);

}  // namespace function_evaluator

#endif  // CJSH_CORE_SRC_INTERPRETER_FUNCTION_EVALUATOR_H

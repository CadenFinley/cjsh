/*
  syntax_printer.h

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

#ifndef CJSH_CORE_SRC_PARSING_SYNTAX_PRINTER_H
#define CJSH_CORE_SRC_PARSING_SYNTAX_PRINTER_H

#include <string>
#include <string_view>

#include "syntax_tree.h"

namespace syntax {

// The definition of a function in the layout of Bash. The spans of BODY index SOURCE.
std::string print_function(const std::string& name, const Command& body, std::string_view source);

// A command as BASH_COMMAND gives it.
std::string print_command(const Command& command, std::string_view source);

// A command on one line, without the text of its here-documents, as dash and yash list a job.
std::string print_command_line(const Command& command, std::string_view source);

// The text before the body of a for, select, or case command.
std::string print_command_head(const Command& command, std::string_view source);

// One expression of a for (( )) loop, as an arithmetic command.
std::string print_loop_expression(const Word& expression, std::string_view source);

}  // namespace syntax

#endif  // CJSH_CORE_SRC_PARSING_SYNTAX_PRINTER_H

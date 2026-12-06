/*
  conditional_evaluator.h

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
  FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
*/

#ifndef CJSH_CORE_SRC_INTERPRETER_CONDITIONAL_EVALUATOR_H
#define CJSH_CORE_SRC_INTERPRETER_CONDITIONAL_EVALUATOR_H

#include <functional>
#include <string>

namespace conditional_evaluator {

int evaluate_logical_condition(const std::string& condition,
                               const std::function<int(const std::string&)>& executor);

}  // namespace conditional_evaluator

#endif  // CJSH_CORE_SRC_INTERPRETER_CONDITIONAL_EVALUATOR_H

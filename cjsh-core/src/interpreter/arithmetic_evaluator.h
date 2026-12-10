/*
  arithmetic_evaluator.h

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

#ifndef CJSH_CORE_SRC_INTERPRETER_ARITHMETIC_EVALUATOR_H
#define CJSH_CORE_SRC_INTERPRETER_ARITHMETIC_EVALUATOR_H

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

// Evaluate shell arithmetic with the operators, precedence, and integer forms of bash.
// It parses by recursive descent. &&, ||, and ?: skip the side effects of the operand
// that they do not use. Errors throw std::runtime_error.
class ArithmeticEvaluator {
   public:
    // A variable name may carry a subscript, such as a[i+1]. The reader returns the
    // value as a number, and the writer stores a number.
    using VariableReader = std::function<long long(const std::string&)>;
    using VariableWriter = std::function<void(const std::string&, long long)>;

    ArithmeticEvaluator(VariableReader var_reader, VariableWriter var_writer);
    long long evaluate(const std::string& expr);

   private:
    // A result and, for a plain variable reference, the name that can take an assignment.
    struct Value {
        long long number = 0;
        std::string name;
    };

    VariableReader read_variable;
    VariableWriter write_variable;
    std::string_view text_;
    size_t pos_ = 0;
    size_t operator_cache_pos_ = std::string_view::npos;
    std::string_view operator_cache_;
    int skip_ = 0;  // above 0 inside an operand that &&, ||, or ?: does not use

    std::string_view peek_operator();
    bool accept(std::string_view op);
    void skip_spaces();
    // Evaluate A, or A op B with op in + - *, where A and B are names or plain decimals.
    // Returns false, having read nothing, for any other form.
    bool evaluate_simple(long long& result);
    [[noreturn]] void fail(const std::string& message) const;

    long long read(const std::string& name);
    void write(const std::string& name, long long value);
    long long apply(std::string_view op, long long a, long long b);

    Value comma();
    Value assignment();
    Value conditional();
    Value logical_or();
    Value logical_and();
    Value bit_or();
    Value bit_xor();
    Value bit_and();
    Value equality();
    Value relational();
    Value shift();
    Value additive();
    Value multiplicative();
    Value power();
    Value unary();
    Value postfix();
    Value primary();
    long long number_literal();
};

#endif  // CJSH_CORE_SRC_INTERPRETER_ARITHMETIC_EVALUATOR_H

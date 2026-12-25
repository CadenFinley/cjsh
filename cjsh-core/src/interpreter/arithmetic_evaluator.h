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
#include <cstdint>
#include <deque>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>

// An invalid arithmetic expression. It ends the command that expands the expression, but
// not the shell.
class ArithmeticError : public std::runtime_error {
   public:
    using std::runtime_error::runtime_error;
};

// An invalid expression in an array subscript. Unlike ArithmeticError, it also ends the
// line in (( )), let, and [[ ]], as in Bash.
class SubscriptError : public std::runtime_error {
   public:
    using std::runtime_error::runtime_error;
};

// Evaluate shell arithmetic with the operators, precedence, and integer forms of bash.
// &&, ||, and ?: skip side effects of the unused operand. Errors throw ArithmeticError.
class ArithmeticEvaluator {
   public:
    // A variable name may carry a subscript, such as a[i+1]. The reader returns the
    // value as a number, and the writer stores a number.
    using VariableReader = std::function<long long(const std::string&)>;
    using VariableWriter = std::function<void(const std::string&, long long)>;
    using FastVariableReader = long long (*)(void*, std::string_view);
    using FastVariableWriter = void (*)(void*, std::string_view, long long);
    using FastTargetResolver = std::string (*)(void*, std::string_view);

    ArithmeticEvaluator(VariableReader var_reader, VariableWriter var_writer);
    ArithmeticEvaluator(void* context, FastVariableReader var_reader, FastVariableWriter var_writer,
                        FastTargetResolver target_resolver = nullptr);
    long long evaluate(std::string_view expr);

   private:
    enum class Op : std::uint8_t {
        None = 0,
        Assign,
        MulAssign,
        DivAssign,
        ModAssign,
        AddAssign,
        SubAssign,
        ShlAssign,
        ShrAssign,
        AndAssign,
        XorAssign,
        OrAssign,
        Comma,
        Question,
        Colon,
        LParen,
        RParen,
        LogOr,
        LogAnd,
        BitOr,
        BitXor,
        BitAnd,
        Eq,
        Ne,
        Lt,
        Gt,
        Le,
        Ge,
        Shl,
        Shr,
        Add,
        Sub,
        Mul,
        Div,
        Mod,
        Pow,
        Inc,
        Dec,
        Bang,
        Tilde,
    };

    struct OpToken {
        Op op = Op::None;
        std::uint8_t len = 0;
    };

    // A result and, for a plain variable reference, the name that can take an assignment.
    struct Value {
        long long number = 0;
        std::string_view name;
    };

    VariableReader read_variable;
    VariableWriter write_variable;
    void* fast_context_ = nullptr;
    FastVariableReader fast_reader_ = nullptr;
    FastVariableWriter fast_writer_ = nullptr;
    FastTargetResolver fast_target_resolver_ = nullptr;
    std::deque<std::string> resolved_names_;
    std::string_view text_;
    size_t pos_ = 0;
    size_t peek_pos_ = std::string_view::npos;
    size_t peek_after_spaces_ = 0;
    OpToken peek_tok_{};
    int skip_ = 0;  // above 0 inside an operand that &&, ||, or ?: does not use

    static OpToken scan_op(std::string_view text, size_t at);
    OpToken peek_op();
    bool accept(Op op);
    void skip_spaces();
    // Evaluate simple single-operation forms without entering the general parser.
    // Returns false, leaving pos_ unchanged, for any other form.
    bool evaluate_simple(long long& result);
    bool evaluate_cached_bytecode(std::string_view expr, long long& result);
    [[noreturn]] void fail(const std::string& message) const;

    long long read(std::string_view name);
    void write(std::string_view name, long long value);
    long long apply(Op op, long long a, long long b);

    Value comma();
    Value assignment();
    Value conditional();
    Value binary(int min_prec);
    Value unary();
    Value postfix();
    Value primary();
    long long number_literal();
};

#endif  // CJSH_CORE_SRC_INTERPRETER_ARITHMETIC_EVALUATOR_H

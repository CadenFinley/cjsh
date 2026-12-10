/*
  arithmetic_evaluator.cpp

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

#include "arithmetic_evaluator.h"

#include <array>
#include <cctype>
#include <charconv>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace {

// Group operators by their first character and put longer matches first.
constexpr std::array<std::string_view, 39> kOperators = {
    "<<=", "<<", "<=", "<",  ">>=", ">>", ">=", ">", "**", "*=", "*", "==", "=",
    "!=",  "!",  "&&", "&=", "&",   "||", "|=", "|", "++", "+=", "+", "--", "-=",
    "-",   "/=", "/",  "%=", "%",   "^=", "^",  "~", "?",  ":",  ",", "(",  ")"};

constexpr auto kOperatorStarts = [] {
    std::array<size_t, 128> starts{};
    for (size_t i = kOperators.size(); i > 0; --i) {
        starts[static_cast<unsigned char>(kOperators[i - 1].front())] = i;
    }
    return starts;
}();

constexpr std::array<std::string_view, 11> kAssignmentOperators = {
    "=", "*=", "/=", "%=", "+=", "-=", "<<=", ">>=", "&=", "^=", "|="};

// Shell arithmetic wraps on overflow, as two's complement does. Unsigned math wraps
// without undefined behavior.
long long wrap_add(long long a, long long b) {
    return static_cast<long long>(static_cast<unsigned long long>(a) +
                                  static_cast<unsigned long long>(b));
}

long long wrap_sub(long long a, long long b) {
    return static_cast<long long>(static_cast<unsigned long long>(a) -
                                  static_cast<unsigned long long>(b));
}

long long wrap_mul(long long a, long long b) {
    return static_cast<long long>(static_cast<unsigned long long>(a) *
                                  static_cast<unsigned long long>(b));
}

bool is_name_start(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_';
}

bool is_name_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
}

// The value of a digit in base, or -1. Bases above 36 use a-z, A-Z, @, and _ in order.
int digit_value(char c, int base) {
    int value = -1;
    if (c >= '0' && c <= '9') {
        value = c - '0';
    } else if (c >= 'a' && c <= 'z') {
        value = c - 'a' + 10;
    } else if (c >= 'A' && c <= 'Z') {
        value = c - 'A' + (base <= 36 ? 10 : 36);
    } else if (c == '@' && base > 36) {
        value = 62;
    } else if (c == '_' && base > 36) {
        value = 63;
    }
    return value < base ? value : -1;
}

}  // namespace

ArithmeticEvaluator::ArithmeticEvaluator(VariableReader var_reader, VariableWriter var_writer)
    : read_variable(std::move(var_reader)), write_variable(std::move(var_writer)) {
}

long long ArithmeticEvaluator::evaluate(const std::string& expr) {
    text_ = expr;
    pos_ = 0;
    operator_cache_pos_ = std::string_view::npos;
    skip_ = 0;
    skip_spaces();
    if (pos_ >= text_.size()) {
        return 0;
    }
    if (long long simple = 0; evaluate_simple(simple)) {
        return simple;
    }
    const long long result = comma().number;
    skip_spaces();
    if (pos_ < text_.size()) {
        fail("syntax error in expression");
    }
    return result;
}

bool ArithmeticEvaluator::evaluate_simple(long long& result) {
    struct Operand {
        std::string_view text;
        bool name = false;
    };
    size_t at = pos_;
    const auto spaces = [&] {
        while (at < text_.size() && std::isspace(static_cast<unsigned char>(text_[at])) != 0) {
            ++at;
        }
    };
    // A name not followed by [ or (, or 0, or a decimal without a leading zero.
    const auto operand = [&](Operand& out) {
        const size_t start = at;
        if (at < text_.size() && is_name_start(text_[at])) {
            while (at < text_.size() && is_name_char(text_[at])) {
                ++at;
            }
            if (at < text_.size() && (text_[at] == '[' || text_[at] == '(')) {
                return false;
            }
            out = {text_.substr(start, at - start), true};
            return true;
        }
        while (at < text_.size() && std::isdigit(static_cast<unsigned char>(text_[at])) != 0) {
            ++at;
        }
        if (at == start || (text_[start] == '0' && at - start > 1) ||
            (at < text_.size() && (is_name_char(text_[at]) || text_[at] == '#'))) {
            return false;
        }
        out = {text_.substr(start, at - start), false};
        return true;
    };
    const auto value = [&](const Operand& item, long long& out) {
        if (item.name) {
            out = read(std::string(item.text));
            return true;
        }
        const auto parsed = std::from_chars(item.text.data(), item.text.data() + item.text.size(), out);
        return parsed.ec == std::errc{};
    };

    Operand left;
    if (!operand(left)) {
        return false;
    }
    spaces();
    char op = '\0';
    Operand right;
    if (at < text_.size()) {
        op = text_[at];
        if ((op != '+' && op != '-' && op != '*') || at + 1 >= text_.size() ||
            text_[at + 1] == op || text_[at + 1] == '=') {
            return false;
        }
        ++at;
        spaces();
        if (!operand(right)) {
            return false;
        }
        spaces();
        if (at != text_.size()) {
            return false;
        }
    }
    // A literal that overflows is left to the full parser, which reports it.
    long long a = 0;
    if ((!left.name && !value(left, a)) || (op != '\0' && !right.name &&
                                           std::from_chars(right.text.data(),
                                                           right.text.data() + right.text.size(),
                                                           result).ec != std::errc{})) {
        return false;
    }
    if (left.name) {
        (void)value(left, a);
    }
    if (op == '\0') {
        result = a;
        pos_ = at;
        return true;
    }
    long long b = 0;
    (void)value(right, b);
    result = op == '+' ? wrap_add(a, b) : op == '-' ? wrap_sub(a, b) : wrap_mul(a, b);
    pos_ = at;
    return true;
}

void ArithmeticEvaluator::skip_spaces() {
    while (pos_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[pos_])) != 0) {
        ++pos_;
    }
}

std::string_view ArithmeticEvaluator::peek_operator() {
    skip_spaces();
    if (operator_cache_pos_ == pos_) {
        return operator_cache_;
    }
    operator_cache_pos_ = pos_;
    operator_cache_ = {};
    if (pos_ == text_.size()) {
        return {};
    }
    const auto first = static_cast<unsigned char>(text_[pos_]);
    if (first >= kOperatorStarts.size() || kOperatorStarts[first] == 0) {
        return {};
    }
    for (size_t i = kOperatorStarts[first] - 1;
         i < kOperators.size() && kOperators[i].front() == text_[pos_]; ++i) {
        const auto op = kOperators[i];
        if (text_.substr(pos_, op.size()) == op) {
            operator_cache_ = op;
            return op;
        }
    }
    return {};
}

bool ArithmeticEvaluator::accept(std::string_view op) {
    if (peek_operator() != op) {
        return false;
    }
    pos_ += op.size();
    return true;
}

void ArithmeticEvaluator::fail(const std::string& message) const {
    const std::string_view token = pos_ < text_.size() ? text_.substr(pos_) : std::string_view();
    throw std::runtime_error(message + " (error token is \"" + std::string(token) + "\")");
}

long long ArithmeticEvaluator::read(const std::string& name) {
    return skip_ > 0 ? 0 : read_variable(name);
}

void ArithmeticEvaluator::write(const std::string& name, long long value) {
    if (skip_ == 0) {
        write_variable(name, value);
    }
}

long long ArithmeticEvaluator::apply(std::string_view op, long long a, long long b) {
    if (op == "+") {
        return wrap_add(a, b);
    }
    if (op == "-") {
        return wrap_sub(a, b);
    }
    if (op == "*") {
        return wrap_mul(a, b);
    }
    if (op == "/" || op == "%") {
        if (b == 0) {
            if (skip_ > 0) {
                return 0;
            }
            throw std::runtime_error("Division by zero");
        }
        // LLONG_MIN / -1 overflows. Wrap it as bash does.
        if (b == -1) {
            return op == "/" ? wrap_sub(0, a) : 0;
        }
        return op == "/" ? a / b : a % b;
    }
    if (op == "<<") {
        return static_cast<long long>(static_cast<unsigned long long>(a) << (b & 63));
    }
    if (op == ">>") {
        return a >> (b & 63);
    }
    if (op == "&") {
        return a & b;
    }
    if (op == "|") {
        return a | b;
    }
    if (op == "^") {
        return a ^ b;
    }
    // "**"
    if (b < 0) {
        if (skip_ > 0) {
            return 0;
        }
        fail("exponent less than 0");
    }
    long long result = 1;
    long long base = a;
    for (unsigned long long exponent = static_cast<unsigned long long>(b); exponent != 0;
         exponent >>= 1U) {
        if ((exponent & 1U) != 0) {
            result = wrap_mul(result, base);
        }
        base = wrap_mul(base, base);
    }
    return result;
}

ArithmeticEvaluator::Value ArithmeticEvaluator::comma() {
    Value value = assignment();
    while (accept(",")) {
        value = assignment();
    }
    return value;
}

ArithmeticEvaluator::Value ArithmeticEvaluator::assignment() {
    Value target = conditional();
    const std::string_view op = peek_operator();
    bool is_assignment = false;
    for (const auto candidate : kAssignmentOperators) {
        is_assignment = is_assignment || op == candidate;
    }
    if (!is_assignment) {
        return target;
    }
    if (target.name.empty()) {
        fail("attempted assignment to non-variable");
    }
    pos_ += op.size();
    const long long rhs = assignment().number;
    const long long result =
        op == "=" ? rhs : apply(op.substr(0, op.size() - 1), target.number, rhs);
    write(target.name, result);
    return {result, {}};
}

ArithmeticEvaluator::Value ArithmeticEvaluator::conditional() {
    Value condition = logical_or();
    if (!accept("?")) {
        return condition;
    }
    const bool take_first = condition.number != 0;
    skip_ += take_first ? 0 : 1;
    const long long first = comma().number;
    skip_ -= take_first ? 0 : 1;
    if (!accept(":")) {
        fail("`:' expected for conditional expression");
    }
    skip_ += take_first ? 1 : 0;
    const long long second = conditional().number;
    skip_ -= take_first ? 1 : 0;
    return {take_first ? first : second, {}};
}

ArithmeticEvaluator::Value ArithmeticEvaluator::logical_or() {
    Value left = logical_and();
    while (accept("||")) {
        const bool known = left.number != 0;
        skip_ += known ? 1 : 0;
        const long long right = logical_and().number;
        skip_ -= known ? 1 : 0;
        left = {(known || right != 0) ? 1 : 0, {}};
    }
    return left;
}

ArithmeticEvaluator::Value ArithmeticEvaluator::logical_and() {
    Value left = bit_or();
    while (accept("&&")) {
        const bool known = left.number == 0;
        skip_ += known ? 1 : 0;
        const long long right = bit_or().number;
        skip_ -= known ? 1 : 0;
        left = {(!known && right != 0) ? 1 : 0, {}};
    }
    return left;
}

ArithmeticEvaluator::Value ArithmeticEvaluator::bit_or() {
    Value left = bit_xor();
    while (accept("|")) {
        left = {apply("|", left.number, bit_xor().number), {}};
    }
    return left;
}

ArithmeticEvaluator::Value ArithmeticEvaluator::bit_xor() {
    Value left = bit_and();
    while (accept("^")) {
        left = {apply("^", left.number, bit_and().number), {}};
    }
    return left;
}

ArithmeticEvaluator::Value ArithmeticEvaluator::bit_and() {
    Value left = equality();
    while (accept("&")) {
        left = {apply("&", left.number, equality().number), {}};
    }
    return left;
}

ArithmeticEvaluator::Value ArithmeticEvaluator::equality() {
    Value left = relational();
    for (;;) {
        if (accept("==")) {
            left = {left.number == relational().number ? 1 : 0, {}};
        } else if (accept("!=")) {
            left = {left.number != relational().number ? 1 : 0, {}};
        } else {
            return left;
        }
    }
}

ArithmeticEvaluator::Value ArithmeticEvaluator::relational() {
    Value left = shift();
    for (;;) {
        const std::string_view op = peek_operator();
        if (op != "<" && op != ">" && op != "<=" && op != ">=") {
            return left;
        }
        pos_ += op.size();
        const long long right = shift().number;
        const bool result = op == "<"    ? left.number < right
                            : op == ">"  ? left.number > right
                            : op == "<=" ? left.number <= right
                                         : left.number >= right;
        left = {result ? 1 : 0, {}};
    }
}

ArithmeticEvaluator::Value ArithmeticEvaluator::shift() {
    Value left = additive();
    for (;;) {
        const std::string_view op = peek_operator();
        if (op != "<<" && op != ">>") {
            return left;
        }
        pos_ += op.size();
        left = {apply(op, left.number, additive().number), {}};
    }
}

ArithmeticEvaluator::Value ArithmeticEvaluator::additive() {
    Value left = multiplicative();
    for (;;) {
        const std::string_view op = peek_operator();
        if (op != "+" && op != "-") {
            return left;
        }
        pos_ += op.size();
        left = {apply(op, left.number, multiplicative().number), {}};
    }
}

ArithmeticEvaluator::Value ArithmeticEvaluator::multiplicative() {
    Value left = power();
    for (;;) {
        const std::string_view op = peek_operator();
        if (op != "*" && op != "/" && op != "%") {
            return left;
        }
        pos_ += op.size();
        left = {apply(op, left.number, power().number), {}};
    }
}

ArithmeticEvaluator::Value ArithmeticEvaluator::power() {
    Value base = unary();
    if (!accept("**")) {
        return base;
    }
    // ** groups from the right: 2**3**2 is 2**9.
    const long long exponent = power().number;
    return {apply("**", base.number, exponent), {}};
}

ArithmeticEvaluator::Value ArithmeticEvaluator::unary() {
    const std::string_view op = peek_operator();
    if (op == "++" || op == "--") {
        pos_ += op.size();
        skip_spaces();
        // ++ and -- before a variable change it. Before anything else, bash reads
        // them as two signs, so ++5 is 5.
        if (pos_ < text_.size() && is_name_start(text_[pos_])) {
            const Value target = primary();
            const long long result =
                op == "++" ? wrap_add(target.number, 1) : wrap_sub(target.number, 1);
            write(target.name, result);
            return {result, {}};
        }
        return {unary().number, {}};
    }
    if (op == "-" || op == "+" || op == "!" || op == "~") {
        pos_ += op.size();
        const long long operand = unary().number;
        if (op == "-") {
            return {wrap_sub(0, operand), {}};
        }
        if (op == "!") {
            return {operand == 0 ? 1 : 0, {}};
        }
        if (op == "~") {
            return {~operand, {}};
        }
        return {operand, {}};
    }
    return postfix();
}

ArithmeticEvaluator::Value ArithmeticEvaluator::postfix() {
    Value value = primary();
    if (value.name.empty()) {
        return value;
    }
    const std::string_view op = peek_operator();
    if (op == "++" || op == "--") {
        pos_ += op.size();
        write(value.name, op == "++" ? wrap_add(value.number, 1) : wrap_sub(value.number, 1));
        return {value.number, {}};
    }
    return value;
}

ArithmeticEvaluator::Value ArithmeticEvaluator::primary() {
    skip_spaces();
    if (pos_ >= text_.size()) {
        fail("syntax error: operand expected");
    }
    const char c = text_[pos_];
    if (c == '(') {
        ++pos_;
        const long long value = comma().number;
        if (!accept(")")) {
            fail("missing `)'");
        }
        return {value, {}};
    }
    if (std::isdigit(static_cast<unsigned char>(c)) != 0) {
        return {number_literal(), {}};
    }
    // an unexpanded for (( )) header can quote an operand: '3', "3", $'3', or $"3".
    // bash accepts these, so evaluate the quoted text as an operand.
    const size_t quote_at = (c == '$' && pos_ + 1 < text_.size()) ? pos_ + 1 : pos_;
    const char quote = text_[quote_at];
    if (quote == '\'' || quote == '"') {
        const size_t close = text_.find(quote, quote_at + 1);
        if (close == std::string_view::npos) {
            fail("unterminated quote");
        }
        const std::string inner(text_.substr(quote_at + 1, close - quote_at - 1));
        pos_ = close + 1;
        if (skip_ > 0) {
            return {0, {}};
        }
        ArithmeticEvaluator nested(read_variable, write_variable);
        return {nested.evaluate(inner), {}};
    }
    // some callers pass $name or ${name} unexpanded, as in a for (( )) header.
    if (c == '$' && pos_ + 1 < text_.size()) {
        const bool braced = text_[pos_ + 1] == '{';
        const size_t name_start = pos_ + (braced ? 2 : 1);
        size_t name_end = name_start;
        while (name_end < text_.size() && is_name_char(text_[name_end])) {
            ++name_end;
        }
        if (name_end > name_start &&
            (!braced || (name_end < text_.size() && text_[name_end] == '}'))) {
            pos_ = name_end + (braced ? 1 : 0);
            return {read(std::string(text_.substr(name_start, name_end - name_start))), {}};
        }
    }
    if (!is_name_start(c)) {
        fail("syntax error: operand expected");
    }
    const size_t start = pos_;
    while (pos_ < text_.size() && is_name_char(text_[pos_])) {
        ++pos_;
    }
    // a[expr] names an element. The variable code evaluates or looks up the subscript.
    if (pos_ < text_.size() && text_[pos_] == '[') {
        int depth = 0;
        size_t close = pos_;
        for (; close < text_.size(); ++close) {
            depth += text_[close] == '[' ? 1 : (text_[close] == ']' ? -1 : 0);
            if (depth == 0) {
                break;
            }
        }
        if (close >= text_.size()) {
            fail("missing `]'");
        }
        pos_ = close + 1;
    }
    std::string name(text_.substr(start, pos_ - start));
    const long long value = read(name);
    return {value, std::move(name)};
}

long long ArithmeticEvaluator::number_literal() {
    const size_t start = pos_;
    while (pos_ < text_.size() &&
           (is_name_char(text_[pos_]) || text_[pos_] == '#' || text_[pos_] == '@')) {
        ++pos_;
    }
    const std::string_view literal = text_.substr(start, pos_ - start);
    int base = 10;
    std::string_view digits = literal;
    if (const size_t hash = literal.find('#'); hash != std::string_view::npos) {
        base = 0;
        for (const char d : literal.substr(0, hash)) {
            base = (std::isdigit(static_cast<unsigned char>(d)) != 0 && base <= 64)
                       ? base * 10 + (d - '0')
                       : 65;
        }
        if (base < 2 || base > 64) {
            pos_ = start;
            fail("invalid arithmetic base");
        }
        digits = literal.substr(hash + 1);
    } else if (literal.size() > 1 && literal[0] == '0' &&
               (literal[1] == 'x' || literal[1] == 'X')) {
        base = 16;
        digits = literal.substr(2);
    } else if (literal.size() > 1 && literal[0] == '0') {
        base = 8;
        digits = literal.substr(1);
    }
    if (digits.empty() && base != 16) {
        pos_ = start;
        fail("invalid integer constant");
    }
    unsigned long long value = 0;
    for (const char d : digits) {
        const int digit = digit_value(d, base);
        if (digit < 0) {
            pos_ = start;
            fail("value too great for base");
        }
        value =
            value * static_cast<unsigned long long>(base) + static_cast<unsigned long long>(digit);
    }
    return static_cast<long long>(value);
}

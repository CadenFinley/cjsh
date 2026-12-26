/*
  syntax_parser.cpp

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

#include "syntax_parser.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "grammar_rules.h"
#include "parser_utils.h"
#include "shell_dialect.h"
#include "syntax_tree.h"

namespace syntax {

std::string join_word_prefix(const Word& word, std::string_view source, size_t end) {
    std::string prefix;
    for (const auto& part : word.parts) {
        if (part.span.begin >= end) {
            break;
        }
        prefix.append(
            source.substr(part.span.begin, std::min(part.span.end, end) - part.span.begin));
    }
    return prefix;
}

namespace {

// Check for an interrupt after this many tokens or here-document lines.
constexpr size_t kInterruptInterval = 4096;
// Each level is a compound command, a substitution, or a nested word group.
constexpr size_t kMaxDepth = 200;
constexpr size_t kMaxTokenTextInMessage = 40;

constexpr std::uint8_t kCharMetachar = 1U << 0U;
constexpr std::uint8_t kCharWordSpecial = 1U << 1U;

constexpr std::array<std::uint8_t, 256> make_char_flags() {
    std::array<std::uint8_t, 256> flags{};
    for (const char ch : {' ', '\t', '\n', ';', '&', '|', '<', '>', '(', ')'}) {
        flags[static_cast<unsigned char>(ch)] = kCharMetachar | kCharWordSpecial;
    }
    for (const char ch : {'\\', '\'', '"', '`', '$'}) {
        flags[static_cast<unsigned char>(ch)] |= kCharWordSpecial;
    }
    return flags;
}

constexpr std::array<std::uint8_t, 256> kCharFlags = make_char_flags();

inline bool is_metachar(char ch) {
    return (kCharFlags[static_cast<unsigned char>(ch)] & kCharMetachar) != 0;
}

inline bool is_word_special(char ch) {
    return (kCharFlags[static_cast<unsigned char>(ch)] & kCharWordSpecial) != 0;
}

bool is_digit(char ch) {
    return ch >= '0' && ch <= '9';
}

bool is_digits(std::string_view text) {
    return !text.empty() && std::all_of(text.begin(), text.end(), is_digit);
}

bool is_one_of(std::string_view text, std::initializer_list<std::string_view> values) {
    return std::find(values.begin(), values.end(), text) != values.end();
}

// The reserved words that end a list. The value is the word that opens the construct.
std::string_view closing_word_opener(std::string_view word) {
    if (word.empty() || word.size() > 4) {
        return {};
    }
    switch (word[0]) {
        case '}':
            return word.size() == 1 ? std::string_view("{") : std::string_view{};
        case 'd':
            if (word == "done") {
                return "do";
            }
            if (word == "do") {
                return "for, select, while, or until";
            }
            return {};
        case 'e':
            if (word == "elif" || word == "else") {
                return "if";
            }
            if (word == "esac") {
                return "case";
            }
            return {};
        case 'f':
            return word == "fi" ? std::string_view("if") : std::string_view{};
        case 't':
            return word == "then" ? std::string_view("if") : std::string_view{};
        default:
            return {};
    }
}

// True for a reserved word that a command or another reserved word can follow.
bool command_can_follow(std::string_view word) {
    static constexpr std::array<std::string_view, 14> words = {
        "!",  "do",   "done", "elif",  "else",  "esac", "fi",
        "if", "then", "time", "until", "while", "{",    "}"};
    return std::find(words.begin(), words.end(), word) != words.end();
}

bool is_redirection_operator(std::string_view op) {
    if (op.empty()) {
        return false;
    }
    switch (op[0]) {
        case '<':
            return op.size() == 1 || op == "<&" || op == "<>" || op == "<<" || op == "<<-" ||
                   op == "<<<";
        case '>':
            return op.size() == 1 || op == ">>" || op == ">&" || op == ">|";
        case '&':
            return op == "&>" || op == "&>>";
        default:
            return false;
    }
}

// The position of '=' in NAME=value. With bash assignments, also NAME+=value and
// NAME[subscript]=value.
std::optional<size_t> assignment_equals(std::string_view text, bool allow_append) {
    if (text.empty() || !is_valid_identifier_start(text[0])) {
        return std::nullopt;
    }
    size_t i = 1;
    while (i < text.size() && is_valid_identifier_char(text[i])) {
        ++i;
    }
    if (allow_append && i < text.size() && text[i] == '[') {
        int depth = 0;
        char quote = '\0';
        while (i < text.size()) {
            const char ch = text[i];
            if (ch == '\\' && quote != '\'' && i + 1 < text.size()) {
                i += 2;
                continue;
            }
            if (quote != '\0') {
                if (ch == quote) {
                    quote = '\0';
                }
                ++i;
                continue;
            }
            if (ch == '\'' || ch == '"') {
                quote = ch;
                ++i;
                continue;
            }
            if (ch == '[') {
                ++depth;
            } else if (ch == ']') {
                --depth;
                if (depth == 0) {
                    ++i;
                    break;
                }
            }
            ++i;
        }
        if (depth != 0) {
            return std::nullopt;
        }
    }
    if (allow_append && i < text.size() && text[i] == '+') {
        ++i;
    }
    if (i < text.size() && text[i] == '=') {
        return i;
    }
    return std::nullopt;
}

// The here-document delimiter after quote removal. Any quote character marks it quoted.
std::string here_document_delimiter(std::string_view text, bool& quoted) {
    std::string delimiter;
    for (size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        if (ch == '\\' && i + 1 < text.size() && text[i + 1] == '\n') {
            ++i;  // A line continuation is not a quote.
        } else if (ch == '\\') {
            quoted = true;
            if (i + 1 < text.size()) {
                delimiter += text[++i];
            }
        } else if (ch == '\'') {
            quoted = true;
            for (++i; i < text.size() && text[i] != '\''; ++i) {
                delimiter += text[i];
            }
        } else if (ch == '"') {
            quoted = true;
            for (++i; i < text.size() && text[i] != '"'; ++i) {
                if (text[i] == '\\' && i + 1 < text.size() && text[i + 1] == '\n') {
                    ++i;  // A line continuation inside double quotes.
                    continue;
                }
                if (text[i] == '\\' && i + 1 < text.size() &&
                    std::string_view("\\\"$`").find(text[i + 1]) != std::string_view::npos) {
                    ++i;
                }
                delimiter += text[i];
            }
        } else if (ch == '$' && i + 1 < text.size() &&
                   (text[i + 1] == '\'' || text[i + 1] == '"')) {
            continue;
        } else {
            delimiter += ch;
        }
    }
    return delimiter;
}

bool is_special_builtin(std::string_view name) {
    return is_one_of(name, {"break", ":", ".", "continue", "eval", "exec", "exit", "export",
                            "readonly", "return", "set", "shift", "times", "trap", "unset"});
}

// The commands whose arguments can assign arrays: declare a=(1 2).
bool is_declaration_command(const Word& word, std::string_view source) {
    if (word.parts.size() != 1 || word.parts.front().kind != WordPartKind::Literal) {
        return false;
    }
    const Span span = word.parts.front().span;
    const std::string_view name = source.substr(span.begin, span.end - span.begin);
    if (name.size() < 3 || name.size() > 8) {
        return false;
    }
    switch (name[0]) {
        case 'a':
            return name == "alias";
        case 'd':
            return name == "declare";
        case 't':
            return name == "typeset";
        case 'l':
            return name == "local" || name == "let";
        case 'e':
            return name == "export" || name == "eval";
        case 'r':
            return name == "readonly";
        default:
            return false;
    }
}

bool is_scan_command_start_keyword(std::string_view text) {
    if (text.empty() || text.size() > 5) {
        return false;
    }
    switch (text[0]) {
        case '{':
        case '!':
            return text.size() == 1;
        case 'i':
            return text == "if";
        case 'd':
            return text == "do";
        case 't':
            return text == "then" || text == "time";
        case 'e':
            return text == "else" || text == "elif";
        case 'w':
            return text == "while";
        case 'u':
            return text == "until";
        default:
            return false;
    }
}

void append_items(List& target, List&& source) {
    target.items.insert(target.items.end(), std::make_move_iterator(source.items.begin()),
                        std::make_move_iterator(source.items.end()));
}

}  // namespace

Parser::Parser(std::string_view source, GrammarRules rules, InterruptCheck interrupted)
    : Parser(source, rules, std::move(interrupted), 0) {
}

Parser::Parser(std::string_view source, const GrammarRules& rules, InterruptCheck interrupted,
               size_t depth)
    : source_(source), rules_(rules), interrupted_(std::move(interrupted)), depth_(depth) {
    if (depth_ > kMaxDepth) {
        fail("commands are nested too deeply", 0);
    }
}

size_t Parser::line_of(size_t offset) const {
    const auto end =
        source_.begin() + static_cast<std::ptrdiff_t>(std::min(offset, source_.size()));
    return 1 + static_cast<size_t>(std::count(source_.begin(), end, '\n'));
}

void Parser::fail(const std::string& message, size_t offset) const {
    const size_t opener =
        opener_offsets_.empty() ? static_cast<size_t>(-1) : opener_offsets_.back();
    if (in_double_bracket_) {
        throw FatalSyntaxError(message, offset, {}, opener);
    }
    throw SyntaxError(message, offset, {}, opener);
}

void Parser::not_available(const std::string& what, size_t offset) const {
    if (rules_.dialect == config::ShellDialect::Bash) {
        fail("Bash mode does not support " + what, offset);
    }
    fail(what + " is not available in POSIX mode", offset);
}

// POSIX has ${name}, ${#name}, and the -, =, ?, +, #, and % operators.
void Parser::check_posix_parameter(size_t begin, size_t body) const {
    size_t pos = body;
    const auto at = [this, &pos](std::string_view chars) {
        return pos < source_.size() && chars.find(source_[pos]) != std::string_view::npos;
    };
    if (at("!") && pos + 1 < source_.size() && source_[pos + 1] != '}') {
        not_available("${!name}", begin);
    }
    if (at("#") && pos + 1 < source_.size() && source_[pos + 1] != '}') {
        const char next = source_[pos + 1];
        const bool next_is_special_only =
            pos + 2 < source_.size() && source_[pos + 2] == '}' &&
            std::string_view("@*#?$!-").find(next) != std::string_view::npos;
        const bool next_starts_param =
            is_valid_identifier_start(next) || std::isdigit(static_cast<unsigned char>(next)) != 0;
        if (next_starts_param || next_is_special_only) {
            ++pos;
        }
    }
    if (pos < source_.size() && is_valid_identifier_start(source_[pos])) {
        while (pos < source_.size() && is_valid_identifier_char(source_[pos])) {
            ++pos;
        }
    } else {
        ++pos;
    }
    if (at("[")) {
        not_available("an array subscript", begin);
    }
    if (at(":") && pos + 1 < source_.size() &&
        std::string_view("-=?+").find(source_[pos + 1]) == std::string_view::npos) {
        not_available("a substring expansion", begin);
    }
    if (at("/^,@")) {
        not_available("${name" + std::string(1, source_[pos]) + "...}", begin);
    }
}

Parser::DepthGuard Parser::enter(size_t offset) {
    if (++depth_ > kMaxDepth) {
        too_deep_ = true;
        fail("commands are nested too deeply", offset);
    }
    return DepthGuard{&depth_};
}

bool Parser::resume_at(size_t offset, ResumeKind kind) {
    if (resume_ == nullptr) {
        return false;
    }
    const size_t key = offset * 8 + static_cast<size_t>(kind);
    const auto found = resume_->offsets.find(key);
    if (found == resume_->offsets.end()) {
        return false;
    }
    peeked_.reset();
    pos_ = found->second;
    if (resume_->pending.empty()) {
        pending_here_documents_.clear();
    } else {
        const auto pending = resume_->pending.find(key);
        pending_here_documents_ = pending == resume_->pending.end()
                                      ? decltype(pending_here_documents_){}
                                      : pending->second;
    }
    return true;
}

// More text cannot change the construct before position, unless a here-document
// body is open or waits for its line.
// pending holds the here-documents that wait for their bodies at position. An open
// body can still grow, so no resume point follows it.
bool Parser::save_resume(size_t offset, ResumeKind kind, size_t position,
                         const PendingDocuments& pending) {
    if (resume_ == nullptr || open_here_document_) {
        return false;
    }
    const size_t key = offset * 8 + static_cast<size_t>(kind);
    resume_->offsets[key] = position;
    if (pending.empty()) {
        if (!resume_->pending.empty()) {
            (void)resume_->pending.erase(key);
        }
    } else {
        resume_->pending[key] = pending;
    }
    return true;
}

// A newline between end and the next token, from a line continuation or a newline
// token, starts a line that more text cannot change.
bool Parser::save_resume_after_continuation(size_t offset, ResumeKind kind, size_t end) {
    if (resume_ == nullptr) {
        return false;
    }
    if (peeked_) {
        const size_t next_begin = peeked_->span.begin;
        return next_begin > end &&
               source_.substr(end, next_begin - end).find('\n') != std::string_view::npos &&
               save_resume(offset, kind, next_begin, pending_here_documents_);
    }
    // Only a line continuation before the next token puts a newline in the gap. Without
    // one, no resume point follows, so the waiting here-documents need no copy.
    size_t scan = pos_;
    bool continued = false;
    while (scan < source_.size()) {
        if (source_[scan] == ' ' || source_[scan] == '\t') {
            ++scan;
        } else if (source_.compare(scan, 2, "\\\n") == 0) {
            continued = true;
            scan += 2;
        } else {
            break;
        }
    }
    if (!continued) {
        return false;
    }
    // The next token can be a newline that reads the bodies of waiting here-documents.
    // The resume starts before that newline, so it waits for the same here-documents.
    const auto pending = pending_here_documents_;
    const size_t next_begin = peek().span.begin;
    return next_begin > end && save_resume(offset, kind, next_begin, pending);
}

void Parser::check_interrupt() {
    ++interrupt_checks_;
    if (interrupted_ && interrupted_()) {
        throw ParseInterrupted();
    }
}

void Parser::tick() {
    if (++ticks_ % kInterruptInterval == 0) {
        check_interrupt();
    }
}

// ---------------------------------------------------------------------------
// Lexer

const Parser::Token& Parser::peek() {
    if (!peeked_) {
        peeked_ = lex();
    }
    return *peeked_;
}

Parser::Token Parser::next() {
    Token token = peeked_ ? std::move(*peeked_) : lex();
    peeked_.reset();
    if (nofork_body_) {
        // As in Bash, a reserved word can follow a newline, an operator that is not a
        // redirection, and a reserved word that a command can follow.
        switch (token.kind) {
            case TokenKind::Newline:
                reserved_ok_ = true;
                break;
            case TokenKind::Operator:
                reserved_ok_ = !is_redirection_operator(token.text);
                break;
            case TokenKind::Word:
                reserved_ok_ = reserved_ok_ && token.literal && command_can_follow(token.text);
                break;
            case TokenKind::End:
                break;
        }
    }
    tick();
    return token;
}

void Parser::skip_blanks() {
    const char* const data = source_.data();
    const size_t size = source_.size();
    size_t pos = pos_;
    while (pos < size) {
        const char ch = data[pos];
        if (ch == ' ' || ch == '\t') {
            ++pos;
        } else if (ch == '\\' && pos + 1 < size && data[pos + 1] == '\n') {
            record(RegionKind::Escape, {pos, pos + 2});
            pos += 2;
            continuation_end_ = pos;
        } else {
            break;
        }
    }
    pos_ = pos;
}

// The position after the line continuations at pos. POSIX removes each
// backslash-newline before it reads operators and the character after $.
size_t Parser::skip_continuations(size_t pos) const {
    const char* const data = source_.data();
    const size_t size = source_.size();
    while (pos + 1 < size && data[pos] == '\\' && data[pos + 1] == '\n') {
        pos += 2;
    }
    return pos;
}

// The position of a ( at pos after line continuations, or npos.
size_t Parser::paren_at(size_t pos) const {
    pos = skip_continuations(pos);
    return pos < source_.size() && source_[pos] == '(' ? pos : std::string_view::npos;
}

std::string_view Parser::match_operator(size_t& end) {
    const char* const data = source_.data();
    const size_t size = source_.size();
    const auto next_pos = [&](size_t pos) {
        return pos < size && data[pos] != '\\' ? pos : skip_continuations(pos);
    };
    const auto accept_gated = [&](std::string_view op, bool allowed, size_t op_end) -> bool {
        if (allowed) {
            end = op_end;
            return true;
        }
        if (scan_ != nullptr) {
            return false;  // A tolerant scan reads a shorter operator.
        }
        not_available("'" + std::string(op) + "'", pos_);
    };

    const size_t p0 = next_pos(pos_);
    if (p0 >= size) {
        return {};
    }
    switch (data[p0]) {
        case '(':
            end = p0 + 1;
            return "(";
        case ')':
            end = p0 + 1;
            return ")";
        case ';': {
            const size_t p1 = next_pos(p0 + 1);
            if (p1 < size) {
                if (data[p1] == ';') {
                    const size_t p2 = next_pos(p1 + 1);
                    if (p2 < size && data[p2] == '&' &&
                        accept_gated(";;&", rules_.case_continue_matching, p2 + 1)) {
                        return ";;&";
                    }
                    end = p1 + 1;
                    return ";;";
                }
                if (data[p1] == '&') {
                    end = p1 + 1;
                    return ";&";
                }
            }
            end = p0 + 1;
            return ";";
        }
        case '|': {
            const size_t p1 = next_pos(p0 + 1);
            if (p1 < size) {
                if (data[p1] == '|') {
                    end = p1 + 1;
                    return "||";
                }
                if (data[p1] == '&' && accept_gated("|&", rules_.pipe_stderr, p1 + 1)) {
                    return "|&";
                }
            }
            end = p0 + 1;
            return "|";
        }
        case '<': {
            const size_t p1 = next_pos(p0 + 1);
            if (p1 < size) {
                if (data[p1] == '<') {
                    const size_t p2 = next_pos(p1 + 1);
                    if (p2 < size) {
                        if (data[p2] == '<' && accept_gated("<<<", rules_.here_string, p2 + 1)) {
                            return "<<<";
                        }
                        if (data[p2] == '-') {
                            end = p2 + 1;
                            return "<<-";
                        }
                    }
                    end = p1 + 1;
                    return "<<";
                }
                if (data[p1] == '&') {
                    end = p1 + 1;
                    return "<&";
                }
                if (data[p1] == '>') {
                    end = p1 + 1;
                    return "<>";
                }
            }
            end = p0 + 1;
            return "<";
        }
        case '>': {
            const size_t p1 = next_pos(p0 + 1);
            if (p1 < size) {
                if (data[p1] == '>') {
                    end = p1 + 1;
                    return ">>";
                }
                if (data[p1] == '&') {
                    end = p1 + 1;
                    return ">&";
                }
                if (data[p1] == '|') {
                    end = p1 + 1;
                    return ">|";
                }
            }
            end = p0 + 1;
            return ">";
        }
        case '&': {
            const size_t p1 = next_pos(p0 + 1);
            if (p1 < size) {
                if (data[p1] == '>' && !rules_.ampersand_ends_command) {
                    const size_t p2 = next_pos(p1 + 1);
                    if (p2 < size && data[p2] == '>' &&
                        accept_gated("&>>", rules_.redirect_output_and_error, p2 + 1)) {
                        return "&>>";
                    }
                    if (accept_gated("&>", rules_.redirect_output_and_error, p1 + 1)) {
                        return "&>";
                    }
                } else if (data[p1] == '^') {
                    const size_t p2 = next_pos(p1 + 1);
                    if (p2 < size && data[p2] == '!' &&
                        accept_gated("&^!", rules_.auto_background, p2 + 1)) {
                        return "&^!";
                    }
                    if (accept_gated("&^", rules_.auto_background, p1 + 1)) {
                        return "&^";
                    }
                } else if (data[p1] == '&') {
                    end = p1 + 1;
                    return "&&";
                }
            }
            end = p0 + 1;
            return "&";
        }
        default:
            return {};
    }
}

Parser::Token Parser::lex() {
    skip_blanks();
    if (pos_ < source_.size() && source_[pos_] == '#' && !(in_regex_group_ && in_double_bracket_)) {
        const size_t begin = pos_;
        const size_t newline = source_.find('\n', pos_);
        pos_ = newline == std::string_view::npos ? source_.size() : newline;
        record(RegionKind::Comment, {begin, pos_});
    }

    Token token;
    token.span = {pos_, pos_};
    if (pos_ >= source_.size()) {
        // A continued command line can add more redirections before the first body.
        if (resume_ == nullptr || continuation_end_ != pos_) {
            read_here_documents();
        }
        return token;
    }

    const char ch = source_[pos_];
    if (ch == '\n') {
        ++pos_;
        token.kind = TokenKind::Newline;
        token.span.end = pos_;
        read_here_documents();
        return token;
    }

    // The } that closes a ${ list; } substitution is a token, also when other text follows.
    // As in Bash, it closes the substitution only where a reserved word can be.
    const bool nofork_close = nofork_body_ && reserved_ok_ && !in_double_bracket_;
    if ((compact_function_brace_body_ || nofork_close) && ch == '}') {
        token.kind = TokenKind::Word;
        token.text = source_.substr(pos_, 1);
        token.literal = true;
        token.word.span = {pos_, pos_ + 1};
        WordPart part;
        part.kind = WordPartKind::Literal;
        part.span = token.word.span;
        token.word.parts.push_back(std::move(part));
        ++pos_;
        token.span.end = pos_;
        return token;
    }

    const bool process_substitution =
        (ch == '<' || ch == '>') && paren_at(pos_ + 1) != std::string_view::npos;
    if (process_substitution && !rules_.process_substitution && scan_ == nullptr) {
        not_available("process substitution", pos_);
    }
    // A tolerant POSIX scan reads <( as two operators, as the POSIX grammar does.
    if (is_metachar(ch) && (!process_substitution || !rules_.process_substitution)) {
        size_t end = 0;
        const std::string_view op = match_operator(end);
        if (!op.empty()) {
            pos_ = end;
            token.kind = TokenKind::Operator;
            token.text = op;
            token.span.end = pos_;
            return token;
        }
    }

    token.kind = TokenKind::Word;
    if (discard_ast_) {
        scan_word_discard_ast(token);
        return token;
    }
    token.word = scan_word();
    token.span = token.word.span;
    // A line continuation adds no part, so "}\<newline>" is still the literal "}".
    // A continuation inside a word splits its literal, so "f\<newline>i" is "fi".
    const auto& parts = token.word.parts;
    if (!parts.empty() && std::all_of(parts.begin(), parts.end(), [](const WordPart& part) {
            return part.kind == WordPartKind::Literal;
        })) {
        token.literal = true;
        const Span first = parts.front().span;
        token.text = source_.substr(first.begin, first.end - first.begin);
        if (parts.size() > 1) {
            std::string& joined = joined_words_.emplace_back();
            for (const WordPart& part : parts) {
                joined.append(source_.substr(part.span.begin, part.span.end - part.span.begin));
            }
            token.text = joined;
        }
    }
    return token;
}

void Parser::append_literal(Word& word, size_t begin, size_t end) {
    if (!word.parts.empty() && word.parts.back().kind == WordPartKind::Literal &&
        word.parts.back().span.end == begin) {
        word.parts.back().span.end = end;
        return;
    }
    WordPart part;
    part.span = {begin, end};
    word.parts.push_back(std::move(part));
}

Word Parser::here_document_word() {
    Word word;
    word.span = {pos_, source_.size()};
    while (pos_ < source_.size()) {
        const size_t begin = pos_;
        const char ch = source_[pos_];
        if (ch == '$') {
            if (auto part = scan_dollar(true)) {
                word.parts.push_back(std::move(*part));
                continue;
            }
        } else if (ch == '`') {
            word.parts.push_back(scan_backquote(true));
            continue;
        } else if (ch == '\\' && pos_ + 1 < source_.size() &&
                   std::string_view("$`\\").find(source_[pos_ + 1]) != std::string_view::npos) {
            WordPart escape;
            escape.kind = WordPartKind::Escape;
            pos_ += 2;
            escape.span = {begin, pos_};
            word.parts.push_back(std::move(escape));
            continue;
        }
        pos_ = std::min(source_.find_first_of("$`\\", begin + 1), source_.size());
        append_literal(word, begin, pos_);
    }
    return word;
}

std::vector<Word> Parser::word_list(std::string_view delimiters) {
    std::vector<Word> words;
    Word word;
    const auto finish_word = [&] {
        if (!word.parts.empty()) {
            word.span = {word.parts.front().span.begin, word.parts.back().span.end};
            words.push_back(std::move(word));
            word = Word();
        }
    };
    const std::string stops = std::string("\\'\"`$").append(delimiters);
    while (pos_ < source_.size()) {
        const size_t begin = pos_;
        const char ch = source_[begin];
        if (ch == '\\' && source_.substr(begin + 1, 1) == "\n") {
            pos_ += 2;
        } else if (ch == '\\') {
            WordPart part;
            part.kind = WordPartKind::Escape;
            pos_ = std::min(begin + 2, source_.size());
            part.span = {begin, pos_};
            word.parts.push_back(std::move(part));
        } else if (ch == '\'') {
            word.parts.push_back(scan_single_quoted(begin, WordPartKind::SingleQuoted));
        } else if (ch == '"') {
            word.parts.push_back(scan_double_quoted());
        } else if (ch == '`') {
            word.parts.push_back(scan_backquote(false));
        } else if (delimiters.find(ch) != std::string_view::npos) {
            finish_word();
            ++pos_;
        } else {
            // As in Bash, $ before a quote is literal here.
            const bool before_quote = begin + 1 < source_.size() &&
                                      (source_[begin + 1] == '\'' || source_[begin + 1] == '"');
            auto part = ch == '$' && !before_quote ? scan_dollar(false) : std::nullopt;
            if (part) {
                word.parts.push_back(std::move(*part));
            } else {
                pos_ = std::min(source_.find_first_of(stops, begin + 1), source_.size());
                append_literal(word, begin, pos_);
            }
        }
    }
    finish_word();
    return words;
}

std::vector<WordPart> Parser::prompt_expansions() {
    std::vector<WordPart> parts;
    while ((pos_ = source_.find_first_of("$\\", pos_)) != std::string_view::npos) {
        if (source_[pos_] == '\\') {
            if (source_.substr(pos_, 3) == "\\D{") {
                const auto end = source_.find('}', pos_ + 3);
                if (end != std::string_view::npos) {
                    pos_ = end + 1;
                    continue;
                }
            }
            pos_ += 2;
        } else if (auto part = scan_dollar(true)) {
            parts.push_back(std::move(*part));
        } else {
            ++pos_;
        }
    }
    return parts;
}

// Skip the expansion at BEGIN, a $( ), ${ } or ` ` group. Return BEGIN if there is no closed group.
size_t Parser::skip_expansion_group(size_t begin) const {
    const char first = source_[begin];
    const char open = begin + 1 < source_.size() ? source_[begin + 1] : '\0';
    if (first != '`' && (first != '$' || (open != '(' && open != '{'))) {
        return begin;
    }
    const char close = first == '`' ? '`' : open == '(' ? ')' : '}';
    size_t depth = 1;
    char quote = '\0';
    for (size_t i = begin + (first == '`' ? 1 : 2); i < source_.size(); ++i) {
        const char ch = source_[i];
        if (ch == '\\' && quote != '\'') {
            ++i;
        } else if (quote != '\0') {
            quote = ch == quote ? '\0' : quote;
        } else if (ch == close) {
            if (--depth == 0) {
                return i + 1;
            }
        } else if (ch == '\'' || ch == '"') {
            quote = ch;
        } else if (first == '$' && ch == open) {
            ++depth;
        }
    }
    return begin;
}

std::optional<size_t> Parser::find_subscript_close(size_t open_bracket, bool array_element) const {
    if (open_bracket >= source_.size() || source_[open_bracket] != '[') {
        return std::nullopt;
    }
    int depth = 0;
    char quote = '\0';
    size_t i = open_bracket;
    while (i < source_.size()) {
        const char ch = source_[i];
        if (quote != '\'' && (ch == '$' || ch == '`')) {
            const size_t end = skip_expansion_group(i);
            i = end == i ? i + 1 : end;
            continue;
        }
        if (ch == '\\' && quote != '\'' && i + 1 < source_.size()) {
            i += 2;
            continue;
        }
        if (quote != '\0') {
            if (ch == quote) {
                quote = '\0';
            }
            ++i;
            continue;
        }
        if (ch == '\'' || ch == '"') {
            quote = ch;
            ++i;
            continue;
        }
        if (ch == '\n' && !array_element) {
            return std::nullopt;
        }
        if (ch == '[') {
            ++depth;
        } else if (ch == ']') {
            --depth;
            if (depth == 0) {
                if (array_element) {
                    return i;
                }
                if (i + 1 < source_.size() &&
                    (source_[i + 1] == '=' ||
                     (source_[i + 1] == '+' && i + 2 < source_.size() && source_[i + 2] == '='))) {
                    return i;
                }
                return std::nullopt;
            }
        }
        ++i;
    }
    return std::nullopt;
}

Word Parser::scan_word() {
    Word word;
    word.span.begin = pos_;
    size_t subscript_close = std::string_view::npos;
    if (std::exchange(array_element_, false)) {
        subscript_close = find_subscript_close(pos_, true).value_or(std::string_view::npos);
    }
    while (pos_ < source_.size()) {
        if (subscript_close != std::string_view::npos && pos_ > subscript_close) {
            subscript_close = std::string_view::npos;
        }
        const char ch = source_[pos_];
        if (subscript_close == std::string_view::npos && compact_function_brace_body_ &&
            ch == '}') {
            break;
        }
        if (subscript_close == std::string_view::npos && is_metachar(ch)) {
            if (ch == '<' || ch == '>') {
                const size_t paren = paren_at(pos_ + 1);
                if (paren != std::string_view::npos && rules_.process_substitution) {
                    word.parts.push_back(
                        scan_nested_list(pos_, paren + 1, WordPartKind::ProcessSubstitution));
                    continue;
                }
                break;
            }
            if (ch != '(') {
                break;
            }
            const bool after_literal = !word.parts.empty() &&
                                       word.parts.back().kind == WordPartKind::Literal &&
                                       word.parts.back().span.end == pos_;
            const bool test_negated_group = in_double_bracket_ && !expect_test_pattern_ &&
                                            !rules_.condition_extended_glob &&
                                            word.span.begin + 1 == pos_ && source_[pos_ - 1] == '!';
            if (!test_negated_group && (rules_.extended_glob || expect_test_pattern_) &&
                after_literal &&
                std::string_view("?*+@!").find(source_[pos_ - 1]) != std::string_view::npos) {
                word.parts.push_back(scan_extended_glob(pos_));
                continue;
            }
            if (!in_double_bracket_ && word.parts.size() == 1 && after_literal) {
                const std::string_view text =
                    source_.substr(word.span.begin, pos_ - word.span.begin);
                const auto equals = assignment_equals(text, true);
                if (equals && *equals + 1 == text.size()) {
                    if (!rules_.array_assignment) {
                        if (scan_ != nullptr) {
                            break;  // A tolerant POSIX scan ends the word before (.
                        }
                        not_available("array assignment", word.span.begin);
                    }
                    word.parts.push_back(scan_array_literal(pos_));
                    continue;
                }
            }
            break;
        }
        if (subscript_close == std::string_view::npos && allow_assignment_subscript_spaces_ &&
            rules_.array_assignment && !in_double_bracket_ && ch == '[' && word.parts.size() == 1 &&
            word.parts.front().kind == WordPartKind::Literal &&
            word.parts.front().span.begin == word.span.begin &&
            word.parts.front().span.end == pos_ &&
            is_valid_identifier(source_.substr(word.span.begin, pos_ - word.span.begin))) {
            if (const auto close = find_subscript_close(pos_, false)) {
                subscript_close = *close;
            }
        }
        switch (ch) {
            case '\\':
                record(RegionKind::Escape, {pos_, std::min(pos_ + 2, source_.size())},
                       pos_ + 1 < source_.size());
                if (pos_ + 1 < source_.size() && source_[pos_ + 1] == '\n') {
                    pos_ += 2;
                    continuation_end_ = pos_;
                } else {
                    WordPart part;
                    part.kind = WordPartKind::Escape;
                    part.span = {pos_, std::min(pos_ + 2, source_.size())};
                    pos_ = part.span.end;
                    word.parts.push_back(std::move(part));
                }
                break;
            case '\'':
                word.parts.push_back(scan_single_quoted(pos_, WordPartKind::SingleQuoted));
                break;
            case '"':
                word.parts.push_back(scan_double_quoted());
                break;
            case '`':
                word.parts.push_back(scan_backquote(false));
                break;
            case '$': {
                const size_t begin = pos_;
                if (auto part = scan_dollar(false)) {
                    word.parts.push_back(std::move(*part));
                } else {
                    ++pos_;
                    append_literal(word, begin, pos_);
                }
                break;
            }
            default: {
                const char* const data = source_.data();
                const size_t size = source_.size();
                const size_t begin = pos_;
                size_t pos = begin + 1;
                if (subscript_close != std::string_view::npos) {
                    const size_t limit = std::min(size, subscript_close + 1);
                    while (pos < limit && data[pos] != '\\' && data[pos] != '\'' &&
                           data[pos] != '"' && data[pos] != '`' && data[pos] != '$') {
                        ++pos;
                    }
                } else if (compact_function_brace_body_) {
                    while (pos < size && !is_word_special(data[pos]) && data[pos] != '}') {
                        ++pos;
                    }
                } else {
                    while (pos < size && !is_word_special(data[pos])) {
                        if (allow_assignment_subscript_spaces_ && rules_.array_assignment &&
                            !in_double_bracket_ && data[pos] == '[' && word.parts.empty() &&
                            is_valid_identifier(source_.substr(begin, pos - begin))) {
                            break;
                        }
                        ++pos;
                    }
                }
                pos_ = pos;
                append_literal(word, begin, pos);
                break;
            }
        }
    }
    word.span.end = pos_;
    return word;
}

void Parser::scan_word_discard_ast(Token& token) {
    const size_t word_begin = pos_;
    bool all_literal = true;
    size_t literal_count = 0;
    Span first_literal{0, 0};
    Span last_literal{0, 0};
    std::string* joined_literal = nullptr;
    const auto note_literal = [&](size_t begin, size_t end) {
        if (literal_count > 0 && last_literal.end == begin) {
            last_literal.end = end;
            if (literal_count == 1) {
                first_literal.end = end;
            } else if (joined_literal != nullptr) {
                joined_literal->append(source_.data() + begin, end - begin);
            }
            return;
        }
        ++literal_count;
        last_literal = {begin, end};
        if (literal_count == 1) {
            first_literal = last_literal;
        } else if (all_literal) {
            if (joined_literal == nullptr) {
                joined_literal = &joined_words_.emplace_back();
                joined_literal->append(source_.data() + first_literal.begin,
                                       first_literal.end - first_literal.begin);
            }
            joined_literal->append(source_.data() + begin, end - begin);
        }
    };
    const char* const data = source_.data();
    const size_t size = source_.size();
    while (pos_ < size) {
        const char ch = data[pos_];
        if (compact_function_brace_body_ && ch == '}') {
            break;
        }
        if (is_metachar(ch)) {
            if (ch == '<' || ch == '>') {
                const size_t paren = paren_at(pos_ + 1);
                if (paren != std::string_view::npos && rules_.process_substitution) {
                    all_literal = false;
                    (void)scan_nested_list(pos_, paren + 1, WordPartKind::ProcessSubstitution);
                    continue;
                }
                break;
            }
            if (ch != '(') {
                break;
            }
            const bool after_literal = literal_count > 0 && last_literal.end == pos_;
            const bool test_negated_group = in_double_bracket_ && !expect_test_pattern_ &&
                                            !rules_.condition_extended_glob &&
                                            word_begin + 1 == pos_ && data[pos_ - 1] == '!';
            if (!test_negated_group && (rules_.extended_glob || expect_test_pattern_) &&
                after_literal &&
                std::string_view("?*+@!").find(data[pos_ - 1]) != std::string_view::npos) {
                all_literal = false;
                (void)scan_extended_glob(pos_);
                continue;
            }
            if (!in_double_bracket_ && all_literal && literal_count == 1 && after_literal) {
                const std::string_view text = source_.substr(word_begin, pos_ - word_begin);
                const auto equals = assignment_equals(text, true);
                if (equals && *equals + 1 == text.size()) {
                    if (!rules_.array_assignment) {
                        break;  // A tolerant POSIX scan ends the word before (.
                    }
                    all_literal = false;
                    (void)scan_array_literal(pos_);
                    continue;
                }
            }
            break;
        }
        switch (ch) {
            case '\\':
                record(RegionKind::Escape, {pos_, std::min(pos_ + 2, size)}, pos_ + 1 < size);
                if (pos_ + 1 < size && data[pos_ + 1] == '\n') {
                    pos_ += 2;
                    continuation_end_ = pos_;
                } else {
                    all_literal = false;
                    pos_ = std::min(pos_ + 2, size);
                }
                break;
            case '\'':
                all_literal = false;
                (void)scan_single_quoted(pos_, WordPartKind::SingleQuoted);
                break;
            case '"':
                all_literal = false;
                (void)scan_double_quoted();
                break;
            case '`':
                all_literal = false;
                (void)scan_backquote(false);
                break;
            case '$': {
                const size_t begin = pos_;
                if (scan_dollar(false).has_value()) {
                    all_literal = false;
                } else {
                    ++pos_;
                    note_literal(begin, pos_);
                }
                break;
            }
            default: {
                const size_t begin = pos_;
                size_t pos = begin + 1;
                if (compact_function_brace_body_) {
                    while (pos < size && !is_word_special(data[pos]) && data[pos] != '}') {
                        ++pos;
                    }
                } else {
                    while (pos < size && !is_word_special(data[pos])) {
                        ++pos;
                    }
                }
                pos_ = pos;
                note_literal(begin, pos);
                break;
            }
        }
    }
    token.span = {word_begin, pos_};
    token.word.span = token.span;
    if (all_literal && literal_count > 0) {
        token.literal = true;
        token.text =
            joined_literal != nullptr
                ? std::string_view(*joined_literal)
                : source_.substr(first_literal.begin, first_literal.end - first_literal.begin);
    }
}

WordPart Parser::scan_single_quoted(size_t begin, WordPartKind kind) {
    ++pos_;
    if (kind == WordPartKind::DollarSingleQuoted) {
        while (pos_ < source_.size() && source_[pos_] != '\'') {
            if (source_[pos_] != '\\') {
                ++pos_;
            } else {
                // \c\\ names control-backslash (0x1c). Other \cX take one byte;
                // the rules say if \c' ends the string.
                if (pos_ + 3 < source_.size() && source_[pos_ + 1] == 'c' &&
                    source_[pos_ + 2] == '\\' && source_[pos_ + 3] == '\\') {
                    pos_ += 4;
                } else {
                    const bool control =
                        pos_ + 2 < source_.size() && source_[pos_ + 1] == 'c' &&
                        (source_[pos_ + 2] != '\'' || rules_.control_escape_takes_quote);
                    pos_ += control ? 3 : 2;
                }
            }
        }
    } else {
        pos_ = std::min(source_.find('\'', pos_), source_.size());
    }
    const bool closed = pos_ < source_.size() || !unterminated("unterminated single quote", begin);
    pos_ = std::min(pos_ + 1, source_.size());
    WordPart part;
    part.kind = kind;
    part.span = {begin, pos_};
    record(kind == WordPartKind::SingleQuoted ? RegionKind::SingleQuoted
                                              : RegionKind::DollarSingleQuoted,
           part.span, closed);
    return part;
}

WordPart Parser::scan_double_quoted() {
    WordPart part;
    auto& parts = std::get<WordPart::Parts>(part.payload);
    part.kind = WordPartKind::DoubleQuoted;
    part.span.begin = pos_;
    ++pos_;
    bool closed = true;
    for (;;) {
        pos_ = std::min(source_.find_first_of("\"\\$`", pos_), source_.size());
        if (pos_ >= source_.size()) {
            closed = !unterminated("unterminated double quote", part.span.begin);
            break;
        }
        const char ch = source_[pos_];
        if (ch == '"') {
            ++pos_;
            break;
        }
        if (ch == '\\') {
            // Inside double quotes, a backslash quotes only these characters.
            if (pos_ + 1 >= source_.size() ||
                std::string_view("$`\"\\\n").find(source_[pos_ + 1]) != std::string_view::npos) {
                record(RegionKind::Escape, {pos_, std::min(pos_ + 2, source_.size())},
                       pos_ + 1 < source_.size());
            }
            pos_ = std::min(pos_ + 2, source_.size());
        } else if (ch == '`') {
            auto bq = scan_backquote(true);
            if (!discard_ast_) {
                parts.push_back(std::move(bq));
            }
        } else if (auto expansion = scan_dollar(true)) {
            if (!discard_ast_) {
                parts.push_back(std::move(*expansion));
            }
        } else {
            ++pos_;
        }
    }
    part.span.end = pos_;
    record(RegionKind::DoubleQuoted, part.span, closed);
    return part;
}

namespace {

// True when the parentheses of text balance, outside quotes and escapes.
bool raw_parentheses_balance(std::string_view text) {
    long depth = 0;
    char quote = '\0';
    for (size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        if (ch == '\\' && quote != '\'') {
            ++i;
        } else if (quote != '\0') {
            quote = ch == quote ? '\0' : quote;
        } else if (ch == '\'' || ch == '"') {
            quote = ch;
        } else if (ch == '(') {
            ++depth;
        } else if (ch == ')' && --depth < 0) {
            return false;
        }
    }
    return depth == 0;
}

}  // namespace

std::optional<WordPart> Parser::scan_dollar(bool in_double_quotes) {
    const size_t begin = pos_;
    const size_t after = skip_continuations(pos_ + 1);
    if (after >= source_.size()) {
        return std::nullopt;
    }
    const char ch = source_[after];
    WordPart part;
    if (ch == '(') {
        const size_t second = skip_continuations(after + 1);
        if (second < source_.size() && source_[second] == '(') {
            const DepthGuard guard = enter(begin);
            if (try_arithmetic(begin, second + 1, false,
                               &std::get<WordPart::Parts>(part.payload))) {
                part.kind = WordPartKind::Arithmetic;
                part.span = {begin, pos_};
                record(RegionKind::Arithmetic, part.span);
                return part;
            }
            // Not arithmetic: read $( ( ... ) ... ) again as a command substitution.
            WordPart substitution =
                scan_nested_list(begin, after + 1, WordPartKind::CommandSubstitution);
            // bash 5.3 counts the parentheses of such text raw, also in a here-document
            // body. When they do not balance, it reaches the end of the file.
            if (scan_ == nullptr && !raw_parentheses_balance(source_.substr(after, pos_ - after))) {
                throw FatalSyntaxError("unexpected end of file (expected ')')", begin);
            }
            return substitution;
        }
        return scan_nested_list(begin, after + 1, WordPartKind::CommandSubstitution);
    }
    if (ch == '[' && rules_.bracket_arithmetic) {
        // $[expression] is an old form of $((expression)).
        const DepthGuard guard = enter(begin);
        pos_ = after + 1;
        size_t depth = 1;
        while (pos_ < source_.size() && depth != 0) {
            if (source_[pos_] == '[' || source_[pos_] == ']') {
                depth += source_[pos_++] == '[' ? 1 : -1;
            } else {
                scan_nested_construct(std::get<WordPart::Parts>(part.payload), false);
            }
        }
        const bool closed =
            depth == 0 || !unterminated("unterminated arithmetic expansion: missing ']'", begin);
        part.kind = WordPartKind::Arithmetic;
        part.span = {begin, pos_};
        record(RegionKind::Arithmetic, part.span, closed);
        return part;
    }
    if (ch == '{') {
        const size_t body_start = skip_continuations(after + 1);
        if (rules_.dialect != config::ShellDialect::Posix && body_start < source_.size()) {
            const char lead = source_[body_start];
            if (lead == ' ' || lead == '\t' || lead == '\n' || lead == '|') {
                return scan_nofork_substitution(begin, body_start + 1, lead == '|');
            }
        }
        const DepthGuard guard = enter(begin);
        return scan_braced_parameter(begin, after + 1, in_double_quotes);
    }
    if (ch == '"' && !in_double_quotes && rules_.dialect != config::ShellDialect::Posix) {
        pos_ = after;
        return scan_double_quoted();
    }
    if (ch == '\'' && !in_double_quotes) {
        pos_ = after;
        return scan_single_quoted(begin, WordPartKind::DollarSingleQuoted);
    }
    if (is_valid_identifier_start(ch)) {
        pos_ = after + 1;
        while (pos_ < source_.size() && is_valid_identifier_char(source_[pos_])) {
            ++pos_;
        }
    } else if (is_digit(ch) || std::string_view("@*#?-$!").find(ch) != std::string_view::npos) {
        pos_ = after + 1;
    } else {
        return std::nullopt;
    }
    part.kind = WordPartKind::Parameter;
    part.span = {begin, pos_};
    record(RegionKind::Parameter, part.span);
    return part;
}

void Parser::scan_nested_construct(std::vector<WordPart>& parts, bool in_double_quotes) {
    const char ch = source_[pos_];
    if (ch == '\\') {
        record(RegionKind::Escape, {pos_, std::min(pos_ + 2, source_.size())},
               pos_ + 1 < source_.size());
        pos_ = std::min(pos_ + 2, source_.size());
    } else if (ch == '\'' && !in_double_quotes) {
        auto sq = scan_single_quoted(pos_, WordPartKind::SingleQuoted);
        if (!discard_ast_) {
            parts.push_back(std::move(sq));
        }
    } else if (ch == '"') {
        auto dq = scan_double_quoted();
        if (!discard_ast_) {
            parts.push_back(std::move(dq));
        }
    } else if (ch == '`') {
        auto bq = scan_backquote(in_double_quotes);
        if (!discard_ast_) {
            parts.push_back(std::move(bq));
        }
    } else if (ch == '$') {
        if (auto part = scan_dollar(in_double_quotes)) {
            if (!discard_ast_) {
                parts.push_back(std::move(*part));
            }
        } else {
            ++pos_;
        }
    } else {
        ++pos_;
    }
}

WordPart Parser::scan_braced_parameter(size_t begin, size_t body, bool in_double_quotes) {
    WordPart part;
    auto& parts = std::get<WordPart::Parts>(part.payload);
    part.kind = WordPartKind::Parameter;
    pos_ = body;
    size_t op = skip_continuations(body);
    if (op < source_.size() && is_valid_identifier_char(source_[op])) {
        const auto name_char = is_digit(source_[op]) ? is_digit : is_valid_identifier_char;
        while (op < source_.size() && name_char(source_[op])) {
            op = skip_continuations(op + 1);
        }
    } else {
        op = skip_continuations(op + 1);
    }
    if (!rules_.bash_parameter_operators && scan_ == nullptr) {
        check_posix_parameter(begin, body);
    }
    size_t subscript_depth = 0;
    bool pattern = false;
    bool replacement = false;
    bool closed = true;
    for (;;) {
        if (pos_ >= source_.size()) {
            closed = !unterminated("unterminated parameter expansion: missing '}'", begin);
            break;
        }
        const char ch = source_[pos_];
        if (ch == '}') {
            ++pos_;
            break;
        }
        if (ch == '[' && (pos_ == op || subscript_depth != 0)) {
            ++subscript_depth;
        } else if (ch == ']' && subscript_depth != 0 && --subscript_depth == 0) {
            op = skip_continuations(pos_ + 1);
        } else if (pos_ == op) {
            pattern = ch == '#' || ch == '%' || (ch == '/' && rules_.bash_parameter_operators);
        } else if (pattern && source_[op] == '/' && ch == '/' &&
                   pos_ > op + (source_[op + 1] == '/' ? 2 : 1)) {
            // The replacement has its own quotes, as the pattern has.
            pattern = false;
            replacement = true;
        }
        const bool quoted_value =
            in_double_quotes && !pattern && !replacement && subscript_depth == 0;
        const bool quotes_literal = quoted_value && !rules_.quotes_in_double_quoted_parameter;
        if (ch == '\'' && quoted_value && !quotes_literal) {
            const size_t opening = pos_++;
            while (pos_ < source_.size() && source_[pos_] != '\'') {
                if (source_[pos_] == '$' || source_[pos_] == '`' || source_[pos_] == '\\') {
                    scan_nested_construct(parts, true);
                } else {
                    ++pos_;
                }
            }
            const bool matched =
                pos_ < source_.size() || !unterminated("unterminated single quote", opening);
            pos_ = std::min(pos_ + 1, source_.size());
            record(RegionKind::SingleQuoted, {opening, pos_}, matched);
        } else if (ch == '\'' && !quotes_literal) {
            auto sq = scan_single_quoted(pos_, WordPartKind::SingleQuoted);
            if (!discard_ast_) {
                parts.push_back(std::move(sq));
            }
        } else if (ch == '\'') {
            ++pos_;
        } else {
            scan_nested_construct(parts, quoted_value);
        }
    }
    part.span = {begin, pos_};
    record(RegionKind::Parameter, part.span, closed);
    return part;
}

// Read the text after (( as arithmetic if it ends with )). Remember a failure:
// an enclosing attempt that fails reads the same text again, and without the
// record each nested level would double the time.
bool Parser::try_arithmetic(size_t begin, size_t body, bool command, std::vector<WordPart>* parts) {
    if (not_arithmetic_.count(begin) != 0) {
        return false;
    }
    const size_t pending = pending_here_documents_.size();
    const size_t regions = scan_ != nullptr ? scan_->regions.size() : 0;
    const bool in_double_bracket = in_double_bracket_;
    const bool in_regex_group = in_regex_group_;
    pos_ = body;
    try {
        if (scan_arithmetic(parts, !command)) {
            return true;
        }
    } catch (const SyntaxError&) {
        // Arithmetic has no comments or here-documents, so a quote in one of
        // them can end the attempt with an error. dash reads such a (( command
        // again as subshells. dash and bash reject such a $(( substitution.
        if (!command) {
            throw;
        }
        peeked_.reset();
        in_double_bracket_ = in_double_bracket;
        in_regex_group_ = in_regex_group;
    }
    not_arithmetic_.insert(begin);
    if (scan_ != nullptr) {
        scan_->regions.resize(regions);
    }
    // Remove the here-documents that start inside the attempt. A substitution
    // restores the enclosing list even when it throws, so none is missing.
    pending_here_documents_.truncate(pending);
    return false;
}

bool Parser::scan_arithmetic(std::vector<WordPart>* parts, bool substitution) {
    size_t parens = 0;
    std::vector<WordPart> ignored;
    while (pos_ < source_.size()) {
        const char ch = source_[pos_];
        if (ch == ';' && substitution && rules_.arithmetic_subshell_with_separator) {
            return false;
        }
        if (ch == '(') {
            ++parens;
            ++pos_;
        } else if (ch == ')') {
            if (parens == 0) {
                const size_t second = skip_continuations(pos_ + 1);
                if (second < source_.size() && source_[second] == ')') {
                    pos_ = second + 1;
                    return true;
                }
                return false;
            }
            --parens;
            ++pos_;
        } else {
            scan_nested_construct(parts ? *parts : ignored, false);
        }
    }
    return false;
}

WordPart Parser::scan_backquote(bool in_double_quotes) {
    const size_t begin = pos_;
    ++pos_;
    std::string text;
    bool closed = true;
    for (;;) {
        if (pos_ >= source_.size()) {
            closed = !unterminated("unterminated backquote", begin);
            break;
        }
        const char ch = source_[pos_];
        if (ch == '`') {
            ++pos_;
            break;
        }
        if (ch == '\\' && pos_ + 1 < source_.size()) {
            const char escaped = source_[pos_ + 1];
            if (escaped == '\n') {
                pos_ += 2;
                continue;
            }
            if (escaped == '\\' || escaped == '`' || escaped == '$' ||
                (in_double_quotes && escaped == '"')) {
                text += escaped;
                pos_ += 2;
                continue;
            }
        }
        text += ch;
        ++pos_;
    }

    WordPart part;
    part.kind = WordPartKind::Backquote;
    part.span = {begin, pos_};
    record(RegionKind::Backquote, part.span, closed);
    try {
        if (scan_ != nullptr) {
            // Read the source text of the body, so that its quotes and escapes are
            // regions too.
            // Its offsets are source offsets after the backquote. An escaped
            // backquote inside it reads as an escape, not as a nested substitution.
            auto found = backquote_regions_.find(begin);
            if (found == backquote_regions_.end()) {
                const size_t body = begin + 1;
                WordScan nested;
                Parser inner(source_.substr(body, (closed ? pos_ - 1 : pos_) - body), rules_, {},
                             depth_ + 1);
                inner.scan_ = &nested;
                inner.scan_tokens(nullptr, false);
                std::vector<Region> regions;
                for (Region region : nested.regions) {
                    // An unclosed region would reach past the closing backquote.
                    if (region.closed || !closed) {
                        region.span = {region.span.begin + body, region.span.end + body};
                        regions.push_back(region);
                    }
                }
                found = backquote_regions_.emplace(begin, std::move(regions)).first;
            }
            scan_->regions.insert(scan_->regions.end(), found->second.begin(), found->second.end());
            return part;
        }
        auto body = std::make_shared<List>();
        body->span = {0, text.size()};
        Parser inner(text, rules_, interrupted_, depth_ + 1);
        while (auto command = inner.next_complete_command()) {
            append_items(*body, std::move(*command));
        }
        part.payload = WordPart::Substitution{std::move(body), std::move(text)};
    } catch (const SyntaxError& error) {
        fail(std::string(error.what()) + " in backquote substitution", begin);
    }
    return part;
}

WordPart Parser::scan_nested_list(size_t begin, size_t body_begin, WordPartKind kind) {
    const DepthGuard guard = enter(begin);
    const bool in_double_bracket = std::exchange(in_double_bracket_, false);
    // A ) closes this body, so a } is not the end of a ${ list; } substitution here.
    const RestoreFlag restore_nofork{nofork_body_, std::exchange(nofork_body_, false)};
    // A newline inside the substitution reads only the here-documents that
    // start inside it. The body of an earlier here-document on the enclosing
    // line starts after the line that ends the enclosing command, as in dash.
    auto enclosing = std::exchange(pending_here_documents_, {});
    const size_t regions = scan_ != nullptr ? scan_->regions.size() : 0;
    pos_ = body_begin;
    WordPart part;
    part.kind = kind;
    auto& substitution = part.payload.emplace<WordPart::Substitution>();
    substitution.body = std::make_shared<List>();
    substitution.body_offset = body_begin - begin;
    bool closed = true;
    try {
        // A tolerant scan uses the grammar first, so that a case pattern does
        // not end the substitution. Without the grammar, it reads tokens up to
        // the ) that closes the substitution. A failed offset is not tried again.
        if (scan_ == nullptr || not_list_.count(begin) == 0) {
            struct RestoreDiscardAst {
                bool& flag;
                bool previous;
                ~RestoreDiscardAst() {
                    flag = previous;
                }
            } restore_discard{discard_ast_, std::exchange(discard_ast_, false)};
            try {
                *substitution.body = parse_list(false);
                part.span = {begin, expect_operator(")")};
            } catch (const SyntaxError&) {
                if (scan_ == nullptr || too_deep_) {
                    throw;
                }
                not_list_.insert(begin);
            }
        }
        if (scan_ != nullptr && not_list_.count(begin) != 0) {
            peeked_.reset();
            scan_->regions.resize(regions);
            pending_here_documents_.clear();
            pos_ = body_begin;
            closed = scan_tokens(nullptr, true);
            part.span = {begin, pos_};
        }
    } catch (...) {
        pending_here_documents_ = std::move(enclosing);
        throw;
    }
    record(kind == WordPartKind::CommandSubstitution ? RegionKind::CommandSubstitution
                                                     : RegionKind::ProcessSubstitution,
           part.span, closed);
    in_double_bracket_ = in_double_bracket;
    // A here-document on the last line of the substitution has its body after
    // the enclosing line, too.
    enclosing.append(pending_here_documents_);
    pending_here_documents_ = std::move(enclosing);
    return part;
}

WordPart Parser::scan_nofork_substitution(size_t begin, size_t body_begin, bool reply_capture) {
    const DepthGuard guard = enter(begin);
    const bool in_double_bracket = std::exchange(in_double_bracket_, false);
    const RestoreFlag restore_nofork{nofork_body_, std::exchange(nofork_body_, true)};
    const RestoreFlag restore_reserved{reserved_ok_, std::exchange(reserved_ok_, true)};
    auto enclosing = std::exchange(pending_here_documents_, {});
    const size_t regions = scan_ != nullptr ? scan_->regions.size() : 0;
    pos_ = body_begin;
    WordPart part;
    part.kind = WordPartKind::CommandSubstitution;
    auto& substitution = part.payload.emplace<WordPart::Substitution>();
    substitution.body = std::make_shared<List>();
    substitution.body_offset = body_begin - begin;
    substitution.no_fork = true;
    substitution.reply_capture = reply_capture;
    bool closed = true;
    try {
        if (scan_ == nullptr || not_list_.count(begin) == 0) {
            struct RestoreDiscardAst {
                bool& flag;
                bool previous;
                ~RestoreDiscardAst() {
                    flag = previous;
                }
            } restore_discard{discard_ast_, std::exchange(discard_ast_, false)};
            try {
                *substitution.body = parse_list(false);
                part.span = {begin, expect_keyword("}")};
            } catch (const SyntaxError&) {
                if (scan_ == nullptr || too_deep_) {
                    throw;
                }
                not_list_.insert(begin);
            }
        }
        if (scan_ != nullptr && not_list_.count(begin) != 0) {
            peeked_.reset();
            scan_->regions.resize(regions);
            pending_here_documents_.clear();
            pos_ = body_begin;
            size_t brace_depth = 1;
            closed = false;
            while (pos_ < source_.size()) {
                const char ch = source_[pos_];
                if (ch == '\\') {
                    pos_ = std::min(pos_ + 2, source_.size());
                } else if (ch == '\'') {
                    (void)scan_single_quoted(pos_, WordPartKind::SingleQuoted);
                } else if (ch == '"') {
                    (void)scan_double_quoted();
                } else if (ch == '{') {
                    ++brace_depth;
                    ++pos_;
                } else if (ch == '}') {
                    ++pos_;
                    if (--brace_depth == 0) {
                        closed = true;
                        break;
                    }
                } else {
                    ++pos_;
                }
            }
            part.span = {begin, pos_};
        }
    } catch (...) {
        pending_here_documents_ = std::move(enclosing);
        throw;
    }
    record(RegionKind::CommandSubstitution, part.span, closed);
    in_double_bracket_ = in_double_bracket;
    enclosing.append(pending_here_documents_);
    pending_here_documents_ = std::move(enclosing);
    return part;
}

WordPart Parser::scan_array_literal(size_t begin) {
    const DepthGuard guard = enter(begin);
    WordPart part;
    part.kind = WordPartKind::ArrayLiteral;
    auto& elements = part.payload.emplace<WordPart::Elements>();
    ++pos_;
    bool closed = true;
    for (;;) {
        skip_blanks();
        if (pos_ >= source_.size()) {
            closed = !unterminated("unterminated array assignment: missing ')'", begin);
            break;
        }
        const char ch = source_[pos_];
        if (ch == '\n') {
            ++pos_;
        } else if (ch == '#') {
            const size_t comment = pos_;
            pos_ = std::min(source_.find('\n', pos_), source_.size());
            record(RegionKind::Comment, {comment, pos_});
        } else if (ch == ')') {
            ++pos_;
            break;
        } else if (is_metachar(ch)) {
            if (scan_ != nullptr) {
                closed = false;  // A tolerant scan ends the array before the operator.
                break;
            }
            fail(std::string("unexpected token '") + ch + "' in array assignment", pos_);
        } else if (discard_ast_ && ch != '[') {
            Token ignored;
            scan_word_discard_ast(ignored);
        } else {
            // A subscript is one text, with its blanks and newlines.
            array_element_ = true;
            elements.push_back(scan_word());
            if (scan_ == nullptr) {
                reject_array_literal(elements.back());
            }
        }
    }
    part.span = {begin, pos_};
    record(RegionKind::ArrayLiteral, part.span, closed);
    return part;
}

WordPart Parser::scan_extended_glob(size_t begin) {
    WordPart part;
    auto& parts = std::get<WordPart::Parts>(part.payload);
    part.kind = WordPartKind::ExtendedGlob;
    size_t parens = 0;
    while (pos_ < source_.size()) {
        const char ch = source_[pos_];
        if (ch == '(') {
            ++parens;
            ++pos_;
        } else if (ch == ')') {
            ++pos_;
            if (--parens == 0) {
                part.span = {begin, pos_};
                record(RegionKind::ExtendedGlob, part.span);
                return part;
            }
        } else {
            scan_nested_construct(parts, false);
        }
    }
    unterminated("unterminated extended glob: missing ')'", begin);
    part.span = {begin, pos_};
    record(RegionKind::ExtendedGlob, part.span, false);
    return part;
}

void Parser::add_here_document(std::string_view op, const Word& target) {
    auto document = std::make_shared<HereDocument>();
    document->strip_tabs = op == "<<-";
    const Span span = target.span;
    document->delimiter = here_document_delimiter(source_.substr(span.begin, span.end - span.begin),
                                                  document->quoted);
    pending_here_documents_.push_back(std::move(document));
    record(RegionKind::HereDocumentDelimiter, span);
}

void Parser::read_here_documents() {
    auto pending = std::move(pending_here_documents_);
    pending_here_documents_.clear();
    bool recorded = false;
    for (size_t i = 0; i < pending.size(); ++i) {
        std::optional<std::string> partial_line;
        if (!read_here_document(*pending[i], partial_line) && !recorded) {
            open_body_line_ = std::move(partial_line);
            // A new batch replaces the record, so a parse that reads a batch again
            // does not add the same here-documents twice.
            recorded = true;
            open_bodies_.clear();
            for (size_t open = i; open < pending.size(); ++open) {
                open_bodies_.push_back(*pending[open]);
            }
        }
    }
}

// Return false when the body ends at the end of the source, without its delimiter.
bool Parser::read_here_document(HereDocument& document, std::optional<std::string>& partial_line) {
    document.body.begin = pos_;
    size_t lines = 0;
    std::string joined;
    while (pos_ < source_.size()) {
        if (++lines % kInterruptInterval == 0) {
            check_interrupt();
        }
        const size_t line_begin = pos_;
        size_t segment = pos_;
        size_t line_end = 0;
        bool continued = false;
        for (;;) {
            line_end = std::min(source_.find('\n', segment), source_.size());
            size_t backslashes = 0;
            while (line_end - backslashes > segment &&
                   source_[line_end - backslashes - 1] == '\\') {
                ++backslashes;
            }
            // In an unquoted body, a backslash-newline joins two lines before the delimiter check.
            if (document.quoted || backslashes % 2 == 0 || line_end >= source_.size()) {
                break;
            }
            if (!continued) {
                joined.clear();
                continued = true;
            }
            joined.append(source_.substr(segment, line_end - 1 - segment));
            segment = line_end + 1;
        }
        // In a completeness check, a line continuation at the end of the text waits for
        // its next line, so the joined line cannot be the delimiter yet. At the true end
        // of the input, bash 5.3 compares the joined line with the delimiter.
        if (continued && segment >= source_.size() && resume_ != nullptr) {
            partial_line = std::move(joined);
            pos_ = source_.size();
            break;
        }
        std::string_view line = source_.substr(line_begin, line_end - line_begin);
        if (continued) {
            joined.append(source_.substr(segment, line_end - segment));
            line = joined;
        }
        if (document.strip_tabs) {
            line.remove_prefix(std::min(line.find_first_not_of('\t'), line.size()));
        }
        pos_ = line_end < source_.size() ? line_end + 1 : source_.size();
        if (line == document.delimiter) {
            document.body.end = line_begin;
            record(RegionKind::HereDocumentBody, document.body, true, document.quoted);
            size_t marker = line_begin;
            while (document.strip_tabs && marker < line_end && source_[marker] == '\t') {
                ++marker;
            }
            record(RegionKind::HereDocumentDelimiter, {marker, line_end});
            return true;
        }
    }
    // dash and bash accept a body that ends at the end of the input.
    open_here_document_ = true;
    document.body.end = pos_;
    record(RegionKind::HereDocumentBody, document.body, false, document.quoted);
    return false;
}

// ---------------------------------------------------------------------------
// Tolerant scan

void Parser::record(RegionKind kind, Span span, bool closed, bool literal) {
    if (scan_ != nullptr) {
        scan_->regions.push_back({kind, span, closed, literal});
    }
}

// The source ends inside a construct. A strict parse fails. A tolerant scan ends
// the construct at the end of the source and returns true.
bool Parser::unterminated(const std::string& message, size_t begin) {
    if (scan_ == nullptr) {
        fail(message, begin);
    }
    return true;
}

// Read tokens with the tolerant lexer and add them to tokens when it is not null.
// In a substitution, stop after the ) that closes it and return true. Return false
// at the end of the source.
bool Parser::scan_tokens(std::vector<ScanToken>* tokens, bool substitution) {
    struct RestoreDiscardAst {
        bool& flag;
        bool previous;
        ~RestoreDiscardAst() {
            flag = previous;
        }
    } restore_discard{discard_ast_, std::exchange(discard_ast_, true)};
    size_t parens = 0;
    size_t cases = 0;  // A ) after a case pattern does not close the substitution.
    std::string_view here_document_op;
    bool command_start = true;  // a case or esac word here is a reserved word
    for (;;) {
        Token token = lex();
        if (token.kind == TokenKind::End) {
            return false;
        }
        // A delimiter with an unclosed quote starts no here-document.
        // The regions of the word are the last ones that the lexer recorded.
        const auto open_quote = [&] {
            const auto& regions = scan_->regions;
            for (auto it = regions.rbegin(); it != regions.rend(); ++it) {
                if (it->span.begin < token.span.begin) {
                    return false;
                }
                if (!it->closed) {
                    return true;
                }
            }
            return false;
        };
        if (!here_document_op.empty() && token.kind == TokenKind::Word && !open_quote()) {
            add_here_document(here_document_op, token.word);
        }
        here_document_op = {};
        ScanToken scanned;
        scanned.span = token.span;
        if (token.kind == TokenKind::Newline) {
            scanned.kind = ScanTokenKind::Newline;
        } else if (token.kind == TokenKind::Word) {
            if (command_start && token.literal && token.text == "case") {
                ++cases;
            } else if (command_start && token.literal && token.text == "esac" && cases > 0) {
                --cases;
            }
        } else {
            scanned.kind = ScanTokenKind::Operator;
            if (token.text == "<<" || token.text == "<<-") {
                here_document_op = token.text;
            } else if (token.text == "(") {
                const size_t second = paren_at(token.span.end);
                if (second != std::string_view::npos &&
                    try_arithmetic(token.span.begin, second + 1, true)) {
                    scanned.kind = ScanTokenKind::Arithmetic;
                    scanned.span.end = pos_;
                    record(RegionKind::Arithmetic, scanned.span);
                } else {
                    pos_ = token.span.end;
                    ++parens;
                }
            } else if (token.text == ")") {
                if (substitution && parens == 0 && cases == 0) {
                    return true;
                }
                parens -= parens > 0 ? 1 : 0;
            }
        }
        // The next word starts a command after a newline, a control operator, or a
        // reserved word that a command follows.
        command_start =
            scanned.kind == ScanTokenKind::Newline ||
            (scanned.kind == ScanTokenKind::Operator && !is_redirection_operator(token.text)) ||
            (scanned.kind == ScanTokenKind::Word && token.literal &&
             is_scan_command_start_keyword(token.text));
        if (tokens != nullptr) {
            tokens->push_back(scanned);
        }
    }
}

WordScan Parser::scan(std::string_view source, const GrammarRules& rules) {
    WordScan result;
    result.tokens.reserve(std::min<size_t>(source.size() / 4 + 4, 256));
    try {
        Parser parser(source, rules);
        parser.scan_ = &result;
        parser.scan_tokens(&result.tokens, false);
    } catch (const SyntaxError&) {
        result.complete = false;  // For example, the input nests too deeply.
    }
    sort_regions(result.regions);
    return result;
}

std::vector<Region> Parser::scan_here_document(std::string_view body, const GrammarRules& rules) {
    WordScan result;
    try {
        Parser parser(body, rules);
        parser.scan_ = &result;
        (void)parser.here_document_word();
    } catch (const SyntaxError&) {
        // The regions before the error stay.
    }
    sort_regions(result.regions);
    return std::move(result.regions);
}

// The lexer records a region when the region ends, so inner regions come first.
void Parser::sort_regions(std::vector<Region>& regions) {
    const auto region_order = [](const Region& left, const Region& right) {
        return left.span.begin != right.span.begin ? left.span.begin < right.span.begin
                                                   : left.span.end > right.span.end;
    };
    if (!std::is_sorted(regions.begin(), regions.end(), region_order)) {
        std::stable_sort(regions.begin(), regions.end(), region_order);
    }
}

// ---------------------------------------------------------------------------
// Parser

std::optional<List> Parser::next_complete_command() {
    skip_newlines();
    if (peek().kind == TokenKind::End) {
        return std::nullopt;
    }
    List list = parse_list(true);
    const Token& token = peek();
    if (token.kind == TokenKind::Newline) {
        next();
    } else if (token.kind != TokenKind::End) {
        unexpected(token);
    }
    joined_words_.clear();
    return list;
}

void Parser::skip_newlines() {
    while (peek().kind == TokenKind::Newline) {
        next();
    }
}

bool Parser::peek_keyword(std::string_view keyword) {
    const Token& token = peek();
    return token.kind == TokenKind::Word && token.literal && token.text == keyword;
}

bool Parser::peek_operator(std::string_view op) {
    const Token& token = peek();
    return token.kind == TokenKind::Operator && token.text == op;
}

size_t Parser::expect_keyword(std::string_view keyword) {
    if (!peek_keyword(keyword)) {
        unexpected(peek(), "'" + std::string(keyword) + "'");
    }
    return next().span.end;
}

size_t Parser::expect_operator(std::string_view op) {
    if (!peek_operator(op)) {
        unexpected(peek(), "'" + std::string(op) + "'");
    }
    return next().span.end;
}

bool Parser::at_list_end() {
    const Token& token = peek();
    switch (token.kind) {
        case TokenKind::End:
            return true;
        case TokenKind::Newline:
            return false;
        case TokenKind::Operator:
            return token.text == ")" ||
                   (!token.text.empty() && token.text[0] == ';' &&
                    (token.text == ";;" || token.text == ";&" || token.text == ";;&"));
        case TokenKind::Word:
            return token.literal && !closing_word_opener(token.text).empty();
    }
    return false;
}

bool Parser::at_redirection() {
    const Token& token = peek();
    if (token.kind == TokenKind::Operator) {
        return is_redirection_operator(token.text);
    }
    if (token.kind != TokenKind::Word || !token.literal || token.span.end >= source_.size() ||
        (source_[token.span.end] != '<' && source_[token.span.end] != '>')) {
        return false;
    }
    const std::string_view text = token.text;
    if (is_digits(text)) {
        return true;
    }
    if (!rules_.named_descriptor || text.size() <= 2 || text.front() != '{' || text.back() != '}') {
        return false;
    }
    std::string_view name = text.substr(1, text.size() - 2);
    const size_t open = name.find('[');
    if (open != std::string_view::npos && open + 2 < name.size() &&
        name.find(']') == name.size() - 1) {
        name = name.substr(0, open);  // {array[index]}
    }
    return is_valid_identifier(name);
}

void Parser::unexpected(const Token& token, const std::string& expected) {
    std::string message;
    switch (token.kind) {
        case TokenKind::End:
            message = "unexpected end of file";
            break;
        case TokenKind::Newline:
            message = "unexpected newline";
            break;
        case TokenKind::Operator:
            message = "unexpected token '" + std::string(token.text) + "'";
            break;
        case TokenKind::Word: {
            const std::string_view opener = token.literal ? closing_word_opener(token.text) : "";
            if (!opener.empty() && expected.empty()) {
                message = "'" + std::string(token.text) + "' without matching '" +
                          std::string(opener) + "'";
                break;
            }
            std::string text(source_.substr(token.span.begin, token.span.end - token.span.begin));
            if (text.size() > kMaxTokenTextInMessage) {
                text.resize(kMaxTokenTextInMessage);
                text += "...";
            }
            message = "unexpected token '" + text + "'";
            break;
        }
    }
    if (!expected.empty()) {
        message += " (expected " + expected + ")";
    }
    if (token.kind == TokenKind::Word && token.literal && token.text == "then" &&
        expected == "'done'") {
        const size_t line_begin = source_.rfind('\n', token.span.begin);
        const size_t begin = line_begin == std::string_view::npos ? 0 : line_begin + 1;
        const auto line = source_.substr(begin, token.span.begin - begin);
        const size_t first = line.find_first_not_of(" \t");
        if (first != std::string_view::npos && line.substr(first, 2) == "f ") {
            message += "; possible typo 'f' instead of 'if'";
        }
    }
    if (token.kind == TokenKind::Newline) {
        newline_error_ = token.span.begin;
    }
    const size_t opener =
        opener_offsets_.empty() ? static_cast<size_t>(-1) : opener_offsets_.back();
    if (in_double_bracket_) {
        throw FatalSyntaxError(message, token.span.begin, expected, opener);
    }
    throw SyntaxError(message, token.span.begin, expected, opener);
}

List Parser::parse_list(bool top_level) {
    List list;
    if (!top_level) {
        skip_newlines();
    }
    list.span = {peek().span.begin, peek().span.begin};
    // A completeness check does not read the complete lines of this list again.
    // It does not use the tree, so the list gets one empty item for those lines.
    const size_t key = list.span.begin;
    if (!top_level && resume_at(key, ResumeKind::List)) {
        list.items.emplace_back();
        skip_newlines();
    }
    while ((!top_level || peek().kind != TokenKind::Newline) && !at_list_end()) {
        ListItem item;
        item.and_or = parse_and_or();
        item.span = item.and_or.span;
        bool more = false;
        if (peek_operator(";") || peek_operator("&") || peek_operator("&^") ||
            peek_operator("&^!")) {
            const auto terminator = next();
            item.background = terminator.text == "&";
            item.span.end = terminator.span.end;
            if (rules_.background_separator && terminator.text != ";" && peek_operator(";")) {
                item.span.end = next().span.end;
            }
            more = true;
        }
        list.span.end = item.span.end;
        list.items.push_back(std::move(item));
        if (!top_level && peek().kind == TokenKind::Newline) {
            // The lexer read the newline and its here-document bodies. More text
            // cannot change the lines before pos_, unless a body is still open.
            save_resume(key, ResumeKind::List, pos_, pending_here_documents_);
            skip_newlines();
            more = true;
        }
        if (!more) {
            break;
        }
    }
    return list;
}

List Parser::parse_compound_list(std::string_view closer) {
    List list = parse_list(false);
    // Execution accepts an empty then or do body, as the legacy executor did.
    const bool empty_body_allowed =
        (function_body_group_ ||
         (rules_.empty_compound_list && (closer == "fi" || closer == "done"))) &&
        peek_keyword(closer);
    if (list.items.empty() && !empty_body_allowed) {
        const Token& token = peek();
        unexpected(token,
                   token.kind == TokenKind::End ? "'" + std::string(closer) + "'" : "a command");
    }
    return list;
}

AndOr Parser::parse_and_or() {
    AndOr and_or;
    const size_t key = peek().span.begin;
    if (resume_at(key, ResumeKind::AndOr)) {
        // A completeness check jumps over the pipelines before the last && or ||.
        and_or.pipelines.emplace_back();
        and_or.operators.emplace_back("&&");
        skip_newlines();
    }
    and_or.pipelines.push_back(parse_pipeline());
    while (peek_operator("&&") || peek_operator("||")) {
        const size_t end = and_or.pipelines.back().span.end;
        and_or.operators.emplace_back(next().text);
        skip_newlines();
        save_resume_after_continuation(key, ResumeKind::AndOr, end);
        and_or.pipelines.push_back(parse_pipeline());
    }
    and_or.span = {and_or.pipelines.front().span.begin, and_or.pipelines.back().span.end};
    return and_or;
}

Pipeline Parser::parse_pipeline() {
    Pipeline pipeline;
    pipeline.span.begin = peek().span.begin;
    const size_t key = pipeline.span.begin;
    const bool resumed = resume_at(key, ResumeKind::Pipeline);
    if (resumed) {
        // A completeness check jumps over the commands before the last |.
        pipeline.commands.emplace_back();
        pipeline.operators.emplace_back("|");
        skip_newlines();
    }
    // Like Bash, accept time and ! in any order. The pipeline has one timer.
    size_t bangs = 0;
    while (true) {
        if (rules_.time_keyword && !resumed && peek_keyword("time")) {
            pipeline.timed = true;
            pipeline.span.end = next().span.end;
            if (peek_keyword("-p")) {
                pipeline.time_posix = true;
                pipeline.span.end = next().span.end;
            }
            // Like Bash, -- also selects the POSIX format.
            if (peek_keyword("--")) {
                pipeline.time_posix = true;
                pipeline.span.end = next().span.end;
            }
        } else if (peek_keyword("!")) {
            if (bangs > 0 && !rules_.repeated_bang) {
                unexpected(peek());
            }
            ++bangs;
            pipeline.span.end = next().span.end;
        } else {
            break;
        }
    }
    pipeline.negated = bangs % 2 == 1;
    // Bash accepts time or ! without a command only at the end of a list item, as in
    // "time; echo". The cjsh terminators &^ and &^! end an item, too.
    if (pipeline.timed || (bangs > 0 && !resumed && rules_.repeated_bang)) {
        const TokenKind kind = peek().kind;
        if (kind == TokenKind::End || kind == TokenKind::Newline || peek_operator(";") ||
            (pipeline.timed &&
             (peek_operator("&") || peek_operator("&^") || peek_operator("&^!")))) {
            return pipeline;
        }
    }
    pipeline.commands.push_back(parse_command());
    parse_pipeline_tail(pipeline);
    if (rules_.background_separator && (peek_operator("&^") || peek_operator("&^!"))) {
        // A logical operator tests the status of the preceding auto-background job.
        skip_blanks();
        size_t end = pos_;
        const auto op = match_operator(end);
        if (op == "&&" || op == "||") {
            pipeline.auto_background =
                next().text == "&^" ? AutoBackground::Notify : AutoBackground::Silent;
        }
    }
    return pipeline;
}

void Parser::parse_pipeline_tail(Pipeline& pipeline) {
    const size_t key = pipeline.span.begin;
    while (peek_operator("|") || peek_operator("|&")) {
        const size_t end = pipeline.commands.back().span.end;
        pipeline.operators.emplace_back(next().text);
        skip_newlines();
        save_resume_after_continuation(key, ResumeKind::Pipeline, end);
        pipeline.commands.push_back(parse_command());
    }
    pipeline.span.end = pipeline.commands.back().span.end;
}

Command Parser::parse_command() {
    const Token& token = peek();
    const DepthGuard guard = enter(token.span.begin);
    std::optional<Command> command;
    if (token.kind == TokenKind::Word && token.literal && !token.text.empty()) {
        const std::string_view word = token.text;
        switch (word[0]) {
            case 'c':
                if (word == "coproc" && rules_.coprocess) {
                    return parse_coprocess();
                }
                if (word == "case") {
                    command = parse_case();
                }
                break;
            case '{':
                if (word.size() == 1) {
                    command = parse_group();
                }
                break;
            case 'i':
                if (word == "if") {
                    command = parse_if();
                }
                break;
            case 'w':
                if (word == "while") {
                    command = parse_loop(CommandKind::While);
                }
                break;
            case 'u':
                if (word == "until") {
                    command = parse_loop(CommandKind::Until);
                }
                break;
            case 'f':
                if (word == "for") {
                    command = parse_for(CommandKind::For);
                } else if (word == "function") {
                    if (!rules_.function_keyword) {
                        not_available("'function'", token.span.begin);
                    }
                    const size_t begin = next().span.begin;
                    return parse_function(begin, next(), true);
                } else if (word == "fi") {
                    unexpected(token);
                }
                break;
            case 's': {
                bool is_select_loop = (word == "select");
                if (is_select_loop && rules_.dialect == config::ShellDialect::Posix) {
                    size_t look = token.span.end;
                    while (look < source_.size() &&
                           (source_[look] == ' ' || source_[look] == '\t')) {
                        ++look;
                    }
                    is_select_loop = false;
                    if (look < source_.size() && is_valid_identifier_start(source_[look])) {
                        ++look;
                        while (look < source_.size() && is_valid_identifier_char(source_[look])) {
                            ++look;
                        }
                        while (look < source_.size() &&
                               (source_[look] == ' ' || source_[look] == '\t')) {
                            ++look;
                        }
                        if (look + 2 <= source_.size() && source_.compare(look, 2, "in") == 0 &&
                            (look + 2 == source_.size() || is_metachar(source_[look + 2]))) {
                            is_select_loop = true;
                        } else if (look < source_.size() &&
                                   (source_[look] == ';' || source_[look] == '\n')) {
                            ++look;
                            while (look < source_.size() &&
                                   (source_[look] == ' ' || source_[look] == '\t' ||
                                    source_[look] == '\n')) {
                                ++look;
                            }
                            if (look + 2 <= source_.size() && source_.compare(look, 2, "do") == 0 &&
                                (look + 2 == source_.size() || is_metachar(source_[look + 2]))) {
                                is_select_loop = true;
                            }
                        }
                    }
                }
                if (is_select_loop) {
                    if (!rules_.select_loop) {
                        not_available("'select'", token.span.begin);
                    }
                    command = parse_for(CommandKind::Select);
                }
                break;
            }
            case '[':
                if (word == "[[") {
                    if (!rules_.double_bracket_test) {
                        not_available("'[['", token.span.begin);
                    }
                    command = parse_test();
                }
                break;
            case '!':
                if (word.size() == 1) {
                    unexpected(token);
                }
                break;
            case '}':
            case 'd':
            case 'e':
            case 't':
                if (!closing_word_opener(word).empty()) {
                    unexpected(token);
                }
                break;
            default:
                break;
        }
    } else if (token.kind == TokenKind::Operator && token.text == "(") {
        if (paren_at(token.span.end) != std::string_view::npos) {
            command = parse_arithmetic_command();
            if (command && !rules_.arithmetic_command) {
                not_available("the (( )) command", command->span.begin);
            }
        }
        if (!command) {
            command = parse_subshell();
        }
    }
    if (command) {
        while (at_redirection()) {
            command->redirections.push_back(parse_redirection());
            command->span.end = command->redirections.back().span.end;
        }
        return std::move(*command);
    }
    return parse_simple_command();
}

bool Parser::at_compound_command() {
    if (peek_operator("(")) {
        return true;
    }
    const auto& token = peek();
    if (token.kind != TokenKind::Word || !token.literal) {
        return false;
    }
    const auto word = token.text;
    return word == "{" || word == "if" || word == "for" || word == "while" || word == "until" ||
           word == "select" || word == "case" || word == "[[" || word == "function";
}

Command Parser::parse_coprocess() {
    Token keyword = next();
    if (peek_keyword("--help") || at_list_end() || peek().kind == TokenKind::Newline ||
        peek_operator(";") || peek_operator("&") || peek_operator("&&") || peek_operator("||")) {
        return parse_simple_command(std::move(keyword.word));
    }
    Command command;
    command.kind = CommandKind::Coprocess;
    command.name = "COPROC";
    Pipeline pipeline;
    if (peek().kind == TokenKind::Word && peek().literal && is_valid_identifier(peek().text) &&
        !at_compound_command() && !peek_keyword("time") && !peek_keyword("coproc")) {
        Token first = next();
        if (at_compound_command()) {
            command.name = std::string(first.text);
        } else {
            pipeline.span.begin = first.span.begin;
            pipeline.commands.push_back(parse_simple_command(std::move(first.word)));
            parse_pipeline_tail(pipeline);
        }
    }
    if (pipeline.commands.empty()) {
        pipeline = parse_pipeline();
    }
    command.span = {keyword.span.begin, pipeline.span.end};
    auto& body = command.lists.emplace_back();
    auto& item = body.items.emplace_back();
    body.span = item.span = item.and_or.span = pipeline.span;
    item.and_or.pipelines.push_back(std::move(pipeline));
    return command;
}

Command Parser::parse_simple_command(std::optional<Word> first) {
    Command command;
    if (first) {
        command.span = first->span;
        command.words.push_back(std::move(*first));
    } else {
        command.span = {peek().span.begin, peek().span.begin};
    }
    const size_t key = command.span.begin;
    if (resume_at(key, ResumeKind::Command)) {
        // A completeness check jumps over the elements before the last continuation.
        command = resume_->commands[key];
    }
    bool declaration_command =
        !command.words.empty() && is_declaration_command(command.words.front(), source_);
    // One word can still start a function definition, so it gets no resume point.
    const auto save_command = [&] {
        if (resume_ != nullptr &&
            (command.words.size() != 1 || !command.assignments.empty() ||
             !command.redirections.empty()) &&
            save_resume_after_continuation(key, ResumeKind::Command, command.span.end)) {
            Command state;
            state.span = command.span;
            if (!command.words.empty()) {
                state.words.push_back(command.words.front());
            }
            if (!command.assignments.empty()) {
                state.assignments.emplace_back();
            }
            if (!command.redirections.empty()) {
                state.redirections.emplace_back();
            }
            resume_->commands[key] = std::move(state);
        }
    };
    struct SubscriptSpaceGuard {
        bool& flag;
        bool saved;
        ~SubscriptSpaceGuard() {
            flag = saved;
        }
    } subscript_guard{allow_assignment_subscript_spaces_, allow_assignment_subscript_spaces_};
    for (;;) {
        allow_assignment_subscript_spaces_ = command.words.empty() && rules_.array_assignment;
        if (at_redirection()) {
            command.redirections.push_back(parse_redirection());
            command.span.end = command.redirections.back().span.end;
            save_command();
            continue;
        }
        if (command.words.empty() && rules_.array_assignment && peek().kind == TokenKind::Word) {
            const Token& initial = peek();
            if (!initial.word.parts.empty() &&
                initial.word.parts.front().kind == WordPartKind::Literal) {
                const std::string_view raw =
                    source_.substr(initial.span.begin, initial.span.end - initial.span.begin);
                const size_t bracket = raw.find('[');
                if (bracket != std::string_view::npos &&
                    is_valid_identifier(raw.substr(0, bracket))) {
                    if (const auto close =
                            find_subscript_close(initial.span.begin + bracket, false);
                        close && *close >= initial.span.end) {
                        pos_ = initial.span.begin;
                        peeked_.reset();
                    }
                }
            }
        }
        const Token& token = peek();
        if (compact_function_brace_body_ && peek_keyword("}")) {
            break;
        }
        if (token.kind != TokenKind::Word) {
            break;
        }
        if (command.words.empty() && !rules_.array_assignment && !token.word.parts.empty() &&
            token.word.parts.front().kind == WordPartKind::Literal) {
            const Span first = token.word.parts.front().span;
            const std::string_view text = source_.substr(first.begin, first.end - first.begin);
            const auto equals = assignment_equals(text, true);
            if (equals && !assignment_equals(text, false)) {
                not_available("'" + std::string(text.substr(0, *equals + 1)) + "'", first.begin);
            }
        }
        if (command.words.empty() && is_assignment(token.word)) {
            command.assignments.push_back(next().word);
            command.span.end = command.assignments.back().span.end;
            save_command();
            continue;
        }
        Token word = next();
        allow_assignment_subscript_spaces_ = false;
        if (command.words.empty() && command.assignments.empty() && command.redirections.empty() &&
            peek_operator("(")) {
            return parse_function(word.span.begin, word, false);
        }
        if (command.words.empty()) {
            if (!word.literal) {
                reject_array_literal(word.word);
            }
            declaration_command = is_declaration_command(word.word, source_);
        } else if (!declaration_command && !word.literal) {
            reject_array_literal(word.word);
        }
        if (command.words.size() == 1) {
            if (rules_.reject_local_options &&
                is_one_of(source_.substr(word.span.begin, 1), {"-", "+"}) &&
                source_.substr(command.words[0].span.begin,
                               command.words[0].span.end - command.words[0].span.begin) ==
                    "local") {
                not_available("'local' with an option", word.span.begin);
            }
            command.words.reserve(4);
        }
        command.span.end = word.span.end;
        command.words.push_back(std::move(word.word));
        save_command();
    }
    if (command.words.empty() && command.assignments.empty() && command.redirections.empty()) {
        unexpected(peek());
    }
    return command;
}

// bash reads name=( words ) only where an assignment can be.
void Parser::reject_array_literal(const Word& word) const {
    if (rules_.array_literal_operand) {
        return;
    }
    for (const WordPart& part : word.parts) {
        if (part.kind == WordPartKind::ArrayLiteral) {
            fail("unexpected token '(' outside an assignment", part.span.begin);
        }
    }
}

bool Parser::is_assignment(const Word& word) const {
    const auto text = source_.substr(word.span.begin, word.span.end - word.span.begin);
    if (text.find('=') == std::string_view::npos) {
        return false;
    }
    if (text.find("\\\n") != std::string_view::npos) {
        return assignment_equals(join_word_prefix(word, source_, word.span.end),
                                 rules_.array_assignment)
            .has_value();
    }
    return assignment_equals(text, rules_.array_assignment).has_value();
}

Redirection Parser::parse_redirection() {
    Redirection redirection;
    redirection.span.begin = peek().span.begin;
    if (peek().kind == TokenKind::Word) {
        const std::string_view text = next().text;
        if (text.front() == '{') {
            redirection.fd_variable = std::string(text.substr(1, text.size() - 2));
        } else {
            int fd = 0;
            for (const char digit : text) {
                fd = fd > (INT_MAX - 9) / 10 ? INT_MAX : fd * 10 + (digit - '0');
            }
            redirection.fd = fd;
        }
    }
    const Token op = next();
    redirection.op = std::string(op.text);
    Token target = next();
    if (target.kind != TokenKind::Word) {
        unexpected(target, "a word after '" + redirection.op + "'");
    }
    reject_array_literal(target.word);
    redirection.target = std::move(target.word);
    redirection.span.end = redirection.target.span.end;
    if (redirection.op == "<<" || redirection.op == "<<-") {
        add_here_document(redirection.op, redirection.target);
        redirection.here_document = pending_here_documents_.back();
    }
    return redirection;
}

Command Parser::parse_function(size_t begin, const Token& name, bool keyword) {
    if (name.kind != TokenKind::Word) {
        unexpected(name, "a function name");
    }
    if (!keyword || peek_operator("(")) {
        expect_operator("(");
        expect_operator(")");
    }
    const std::string text(source_.substr(name.span.begin, name.span.end - name.span.begin));
    if (!name.literal || is_reserved_word(name.text, rules_) ||
        (!rules_.any_function_name && !is_valid_identifier(name.text)) ||
        (rules_.reject_special_builtin_function && is_special_builtin(name.text))) {
        // Native mode accepts any other name, also a special builtin.
        fail("invalid function name '" + text + "'", name.span.begin);
    }
    Command function;
    function.kind = CommandKind::Function;
    function.name = std::string(name.text);  // without line continuations
    skip_newlines();
    const Token& body = peek();
    const bool compact_brace = rules_.dialect == config::ShellDialect::Cjsh &&
                               body.kind == TokenKind::Word && body.literal &&
                               body.text.size() > 1 && body.text.front() == '{';
    const bool compound = compact_brace || (body.kind == TokenKind::Operator && body.text == "(") ||
                          (body.kind == TokenKind::Word && body.literal &&
                           (is_one_of(body.text, {"{", "if", "while", "until", "for", "case"}) ||
                            (rules_.select_loop && body.text == "select") ||
                            (rules_.double_bracket_test && body.text == "[[")));
    if (!compound) {
        unexpected(body, "a compound command for the function body");
    }
    const bool was_compact_brace = compact_function_brace_body_;
    const bool was_function_group = function_body_group_;
    if (compact_brace) {
        const size_t opening = body.span.begin;
        pos_ = opening + 1;
        peeked_.reset();
        compact_function_brace_body_ = true;
        Token open;
        open.kind = TokenKind::Word;
        open.text = "{";
        open.literal = true;
        open.span = {opening, opening + 1};
        open.word.span = open.span;
        WordPart part;
        part.kind = WordPartKind::Literal;
        part.span = open.span;
        open.word.parts.push_back(std::move(part));
        peeked_ = std::move(open);
    }
    function_body_group_ = true;
    try {
        function.children.push_back(parse_command());
    } catch (...) {
        compact_function_brace_body_ = was_compact_brace;
        function_body_group_ = was_function_group;
        throw;
    }
    compact_function_brace_body_ = was_compact_brace;
    function_body_group_ = was_function_group;
    function.span = {begin, function.children.back().span.end};
    return function;
}

Command Parser::parse_subshell() {
    Command command;
    command.kind = CommandKind::Subshell;
    command.span.begin = next().span.begin;
    command.lists.push_back(parse_compound_list(")"));
    command.span.end = expect_operator(")");
    return command;
}

Command Parser::parse_group() {
    Command command;
    command.kind = CommandKind::Group;
    command.span.begin = next().span.begin;
    command.lists.push_back(parse_compound_list("}"));
    // A completeness check can wait for } without throwing on every line of a function.
    if (resume_ != nullptr && peek().kind == TokenKind::End) {
        open_group_ = true;
        command.span.end = pos_;
        return command;
    }
    command.span.end = expect_keyword("}");
    return command;
}

Command Parser::begin_keyword_command(CommandKind kind) {
    Command command;
    command.kind = kind;
    command.span.begin = next().span.begin;
    opener_offsets_.push_back(command.span.begin);
    return command;
}

Command Parser::parse_if() {
    const size_t opener_count = opener_offsets_.size();
    Command command = begin_keyword_command(CommandKind::If);
    // A completeness check does not read the branches before the last elif again.
    const size_t key = command.span.begin;
    if (!resume_at(key, ResumeKind::IfBranches)) {
        if (peek_keyword("then")) {
            fail("if missing condition expression", peek().span.begin);
        }
        command.lists.push_back(parse_compound_list("then"));
        expect_keyword("then");
        command.lists.push_back(parse_compound_list("fi"));
    }
    while (peek_keyword("elif")) {
        next();
        command.lists.push_back(parse_compound_list("then"));
        expect_keyword("then");
        command.lists.push_back(parse_compound_list("fi"));
        if (peek_keyword("elif")) {
            save_resume_after_continuation(key, ResumeKind::IfBranches,
                                           command.lists.back().span.end);
        }
    }
    if (peek_keyword("else")) {
        next();
        command.lists.push_back(parse_compound_list("fi"));
    }
    command.span.end = expect_keyword("fi");
    opener_offsets_.resize(opener_count);
    return command;
}

void Parser::parse_do_group(Command& command) {
    if (rules_.brace_loop_body && command.kind != CommandKind::While &&
        command.kind != CommandKind::Until && peek_keyword("{")) {
        next();
        command.lists.push_back(parse_compound_list("}"));
        command.span.end = expect_keyword("}");
        return;
    }
    if (!peek_keyword("do")) {
        const std::string kind = command.kind == CommandKind::Select ? "select"
                                 : command.kind == CommandKind::For  ? "for"
                                                                     : "loop";
        fail("'" + kind + "' statement missing 'do' keyword", peek().span.begin);
    }
    expect_keyword("do");
    command.lists.push_back(parse_compound_list("done"));
    if (peek().kind == TokenKind::End) {
        const std::string kind = command.kind == CommandKind::Select ? "select"
                                 : command.kind == CommandKind::For  ? "for"
                                                                     : "loop";
        const bool conditional_loop =
            command.kind == CommandKind::While || command.kind == CommandKind::Until;
        fail(conditional_loop ? "'" + kind + "' statement missing 'done'"
                              : "'" + kind + "' statement missing closing 'done'",
             peek().span.begin);
    }
    command.span.end = expect_keyword("done");
}

Command Parser::parse_loop(CommandKind kind) {
    const size_t opener_count = opener_offsets_.size();
    Command command = begin_keyword_command(kind);
    if (peek_keyword("do")) {
        fail("loop missing condition expression", peek().span.begin);
    }
    command.lists.push_back(parse_compound_list("do"));
    parse_do_group(command);
    opener_offsets_.resize(opener_count);
    return command;
}

Command Parser::parse_for(CommandKind kind) {
    const size_t opener_count = opener_offsets_.size();
    Command command = begin_keyword_command(kind);
    if (resume_at(command.span.begin, ResumeKind::ForWords)) {
        // A completeness check jumps over the words before the last continuation.
        command.has_in = true;
        read_for_words(command);
        skip_newlines();
        parse_do_group(command);
        opener_offsets_.resize(opener_count);
        return command;
    }

    if (kind == CommandKind::For && peek_operator("(") &&
        paren_at(peek().span.end) != std::string_view::npos) {
        if (!rules_.arithmetic_command) {
            not_available("the for (( )) loop", peek().span.begin);
        }
        const Token open = next();
        const size_t begin = paren_at(open.span.end) + 1;
        pos_ = begin;
        std::vector<WordPart> expansions;
        if (!scan_arithmetic(&expansions)) {
            fail("unterminated arithmetic for loop: missing '))'", open.span.begin);
        }
        command.kind = CommandKind::ArithmeticFor;
        const size_t end = source_.rfind(')', pos_ - 2);
        command.words.push_back({{begin, end}, {}});
        size_t expansion = 0;
        size_t nested_parens = 0;
        for (size_t i = begin; i < end;) {
            if (expansion < expansions.size() && expansions[expansion].span.begin == i) {
                i = expansions[expansion].span.end;
                command.words.back().parts.push_back(std::move(expansions[expansion++]));
                continue;
            }
            const char ch = source_[i];
            if (ch == '(') {
                ++nested_parens;
            } else if (ch == ')') {
                --nested_parens;
            } else if (ch == ';' && nested_parens == 0) {
                command.words.back().span.end = i;
                command.words.push_back({{i + 1, end}, {}});
            }
            ++i;
        }
        if (command.words.size() != 3) {
            fail("invalid C-style loop header: expected two semicolons", open.span.begin);
        }
        if (peek_operator(";")) {
            next();
        }
        skip_newlines();
        if (peek().kind == TokenKind::Word && !peek_keyword("do") && !peek_keyword("{")) {
            fail("invalid C-style loop header: unexpected text after '))'", peek().span.begin);
        }
        parse_do_group(command);
        opener_offsets_.resize(opener_count);
        return command;
    }

    const Token name = next();
    if (name.kind != TokenKind::Word) {
        unexpected(name, "a loop variable");
    }
    if (rules_.reject_in_loop_variable && name.literal && name.text == "in") {
        fail("unexpected 'in' where a loop variable was expected", name.span.begin);
    }
    if (!name.literal || !is_valid_identifier(name.text)) {
        fail("invalid loop variable '" +
                 std::string(source_.substr(name.span.begin, name.span.end - name.span.begin)) +
                 "'",
             name.span.begin);
    }
    command.name = std::string(name.text);  // without line continuations

    if (peek_operator(";")) {
        next();
    } else {
        skip_newlines();
        if (peek_keyword("in")) {
            next();
            command.has_in = true;
            read_for_words(command);
            if (kind == CommandKind::Select && command.words.empty()) {
                fail("'select' requires a list after 'in'", peek().span.begin);
            }
        } else if (peek().kind == TokenKind::Word && !peek_keyword("do")) {
            unexpected(peek(), "'do'");
        }
    }
    skip_newlines();
    parse_do_group(command);
    opener_offsets_.resize(opener_count);
    return command;
}

void Parser::read_for_words(Command& command) {
    while (peek().kind == TokenKind::Word) {
        if (peek_keyword("do") && !command.words.empty()) {
            fail("'" + std::string(command.kind == CommandKind::Select ? "select" : "for") +
                     "' statement missing 'do' keyword",
                 command.span.begin);
        }
        command.words.push_back(next().word);
        reject_array_literal(command.words.back());
        save_resume_after_continuation(command.span.begin, ResumeKind::ForWords,
                                       command.words.back().span.end);
    }
    if (peek().kind == TokenKind::End) {
        const std::string kind = command.kind == CommandKind::Select ? "select" : "for";
        fail("'" + kind + "' statement missing 'do' keyword", command.span.begin);
    }
    if (peek_operator(";")) {
        next();
    } else if (peek().kind != TokenKind::Newline) {
        unexpected(peek(), "'do'");
    }
}

Command Parser::parse_case() {
    const size_t opener_count = opener_offsets_.size();
    Command command = begin_keyword_command(CommandKind::Case);
    Token subject = next();
    if (subject.kind != TokenKind::Word) {
        unexpected(subject, "a word after 'case'");
    }
    reject_array_literal(subject.word);
    command.words.push_back(std::move(subject.word));
    skip_newlines();
    expect_keyword("in");
    // A saved item can end before a blank or comment on the next line.
    const size_t key = command.span.begin;
    (void)resume_at(key, ResumeKind::CaseItems);
    const size_t before_newlines = peek().span.begin;
    skip_newlines();
    save_resume_after_continuation(key, ResumeKind::CaseItems, before_newlines);
    while (!peek_keyword("esac")) {
        if (peek().kind == TokenKind::End) {
            fail("'case' statement missing 'esac'", command.span.begin);
        }
        CaseItem item;
        if (peek_operator("(")) {
            next();
        }
        for (;;) {
            Token pattern = next();
            if (pattern.kind != TokenKind::Word) {
                unexpected(pattern, "a pattern or 'esac'");
            }
            reject_array_literal(pattern.word);
            item.patterns.push_back(std::move(pattern.word));
            if (!peek_operator("|")) {
                break;
            }
            next();
        }
        expect_operator(")");
        item.body = std::make_shared<List>(parse_list(false));
        if (peek_operator(";;") || peek_operator(";&") || peek_operator(";;&")) {
            const Token terminator = next();
            item.terminator = std::string(terminator.text);
            skip_newlines();
            (void)peek();
            save_resume_after_continuation(key, ResumeKind::CaseItems, terminator.span.end);
        } else if (!peek_keyword("esac")) {
            unexpected(peek(), "';;' or 'esac'");
        }
        command.items.push_back(std::move(item));
    }
    command.span.end = next().span.end;
    opener_offsets_.resize(opener_count);
    return command;
}

Command Parser::parse_test() {
    Command command;
    command.kind = CommandKind::Test;
    command.span.begin = next().span.begin;
    // In [[ ]], a=(x) is a word or a regular expression, not an array.
    struct DoubleBracketScope {
        bool& in_bracket;
        bool& expect_pattern;
        bool prev_in_bracket;
        bool prev_expect_pattern;
        DoubleBracketScope(bool& bracket, bool& pattern)
            : in_bracket(bracket),
              expect_pattern(pattern),
              prev_in_bracket(bracket),
              prev_expect_pattern(pattern) {
            in_bracket = true;
            expect_pattern = false;
        }
        ~DoubleBracketScope() {
            in_bracket = prev_in_bracket;
            expect_pattern = prev_expect_pattern;
        }
    } scope(in_double_bracket_, expect_test_pattern_);
    const bool in_regex_group = std::exchange(in_regex_group_, false);
    const Token end = parse_condition(command);
    in_regex_group_ = in_regex_group;
    if (!is_condition_end(end)) {
        unexpected(end, "']]'");
    }
    command.span.end = end.span.end;
    return command;
}

bool Parser::is_condition_end(const Token& token) {
    return token.kind == TokenKind::Word && token.literal && token.text == "]]";
}

Parser::Token Parser::next_after_newlines() {
    skip_newlines();
    return next();
}

// Read the terms of a condition into the words of COMMAND. Return the token after them.
Parser::Token Parser::parse_condition(Command& command) {
    for (;;) {
        Token token = parse_condition_term(command);
        if (token.kind != TokenKind::Operator || (token.text != "&&" && token.text != "||")) {
            return token;
        }
        add_condition_word(command, std::move(token));
    }
}

void Parser::add_condition_word(Command& command, Token token) {
    // Operator spans distinguish shell syntax from equal text in an operand.
    token.word.span = token.span;
    command.words.push_back(std::move(token.word));
}

Parser::Token Parser::parse_condition_term(Command& command) {
    const auto is_operator = [](const Token& token, std::string_view text) {
        return token.kind == TokenKind::Operator && token.text == text;
    };
    expect_test_pattern_ = false;
    Token first = next_after_newlines();
    while (first.kind == TokenKind::Word && first.literal && first.text == "!") {
        add_condition_word(command, std::move(first));
        first = next_after_newlines();
    }
    if (is_operator(first, "(")) {
        const DepthGuard guard = enter(first.span.begin);
        add_condition_word(command, std::move(first));
        Token close = parse_condition(command);
        if (!is_operator(close, ")")) {
            unexpected(close, "')'");
        }
        add_condition_word(command, std::move(close));
        return next_after_newlines();
    }
    if (first.kind != TokenKind::Word || is_condition_end(first)) {
        unexpected(first, "a condition");
    }
    const bool unary = first.literal && is_condition_unary_operator(first.text);
    add_condition_word(command, std::move(first));
    Token second = next();
    if (!unary) {
        if (is_condition_end(second) || is_operator(second, "&&") || is_operator(second, "||") ||
            is_operator(second, ")")) {
            return second;
        }
        const bool binary = second.kind == TokenKind::Operator
                                ? second.text == "<" || second.text == ">"
                                : second.kind == TokenKind::Word && second.literal &&
                                      is_condition_binary_operator(second.text);
        if (!binary) {
            unexpected(second, "a binary operator");
        }
        const bool regular_expression = second.text == "=~";
        expect_test_pattern_ = second.text.find('=') != std::string_view::npos;
        add_condition_word(command, std::move(second));
        second = regular_expression ? next_regular_expression() : next();
        expect_test_pattern_ = false;
    }
    if (second.kind != TokenKind::Word || is_condition_end(second)) {
        unexpected(second, "an operand");
    }
    add_condition_word(command, std::move(second));
    return next_after_newlines();
}

// Read a regular expression as one word. It can contain | and balanced parentheses, and a
// blank or an operator inside the parentheses. The text between its parts is literal.
Parser::Token Parser::next_regular_expression() {
    Token result = next();
    const auto starts_part = [](const Token& token) {
        return token.kind == TokenKind::Word ||
               (token.kind == TokenKind::Operator &&
                (token.text == "(" || token.text == "|" || token.text == "||"));
    };
    if (!starts_part(result) || is_condition_end(result)) {
        return result;
    }
    std::vector<WordPart> parts;
    // Add the text of an operator or a blank as literal parts, without line continuations.
    const auto add_literal = [&](size_t begin, size_t end) {
        while (begin < end) {
            const size_t stop = std::min(source_.find("\\\n", begin), end);
            if (stop > begin) {
                WordPart part;
                part.span = {begin, stop};
                parts.push_back(std::move(part));
            }
            begin = stop + 2;
        }
    };
    const auto add_token = [&](Token& token) {
        if (token.kind == TokenKind::Word) {
            std::move(token.word.parts.begin(), token.word.parts.end(), std::back_inserter(parts));
        } else {
            add_literal(token.span.begin, token.span.end);
        }
    };
    add_token(result);
    size_t depth = result.kind == TokenKind::Operator && result.text == "(" ? 1 : 0;
    result.kind = TokenKind::Word;
    result.literal = false;
    for (;;) {
        in_regex_group_ = depth != 0;
        if (depth == 0 && (peek().span.begin != result.span.end || !starts_part(peek()))) {
            break;
        }
        Token part = next();
        in_regex_group_ = false;
        if (part.kind == TokenKind::End) {
            unexpected(part, "')'");
        }
        if (part.kind == TokenKind::Operator && part.text == "(") {
            ++depth;
        } else if (part.kind == TokenKind::Operator && part.text == ")") {
            --depth;
        }
        add_literal(result.span.end, part.span.begin);
        add_token(part);
        result.span.end = part.span.end;
    }
    result.word.parts = std::move(parts);
    return result;
}

std::optional<Command> Parser::parse_arithmetic_command() {
    Token open = std::move(*peeked_);
    peeked_.reset();
    WordPart expression;
    expression.kind = WordPartKind::Arithmetic;
    if (try_arithmetic(open.span.begin, paren_at(open.span.end) + 1, true,
                       &std::get<WordPart::Parts>(expression.payload))) {
        Command command;
        command.kind = CommandKind::Arithmetic;
        command.span = expression.span = {open.span.begin, pos_};
        command.words.push_back({expression.span, {std::move(expression)}});
        return command;
    }
    // Not arithmetic: read (( ... ) ... ) again as nested subshells.
    pos_ = open.span.end;
    peeked_ = std::move(open);
    return std::nullopt;
}

namespace {

// True when an unquoted here-document line ends with a line continuation: an odd
// number of backslashes before the newline.
bool ends_with_continuation(std::string_view text, bool quoted) {
    if (quoted || text.empty() || text.back() != '\n') {
        return false;
    }
    size_t backslashes = 0;
    while (backslashes + 1 < text.size() && text[text.size() - 2 - backslashes] == '\\') {
        ++backslashes;
    }
    return backslashes % 2 == 1;
}

}  // namespace

bool CompletenessCheck::complete(std::string_view text, const GrammarRules& rules) {
    if (rules_ && std::memcmp(&*rules_, &rules, sizeof(GrammarRules)) != 0) {
        reset();
    }
    rules_ = rules;
    // Inside an open here-document body, only the delimiter line can end the body.
    if (open_document_ && text.size() > open_document_->size) {
        OpenDocument& open = *open_document_;
        const HereDocument& body = open.bodies[open.index];
        std::string_view line = text.substr(open.size);
        if (line.find('\n') == line.size() - 1) {
            const bool continued = ends_with_continuation(line, body.quoted);
            line.remove_suffix(continued ? 2 : 1);
            if (continued) {
                if (!open.partial_line) {
                    open.partial_line.emplace();
                }
                open.partial_line->append(line);
                open.size = text.size();
                return false;
            }
            if (open.partial_line) {
                open.partial_line->append(line);
                line = *open.partial_line;
            }
            if (body.strip_tabs) {
                line.remove_prefix(std::min(line.find_first_not_of('\t'), line.size()));
            }
            const bool delimiter = line == body.delimiter;
            open.partial_line.reset();
            if (!delimiter || ++open.index < open.bodies.size()) {
                open.size = text.size();
                return false;
            }
        }
    }
    open_document_.reset();
    Parser parser(text, with_runtime_extensions(rules));
    parser.resume_ = &resume_;
    empty_ = true;
    try {
        while (parser.next_complete_command()) {
            empty_ = false;
        }
    } catch (const SyntaxError& error) {
        empty_ = false;
        // An error before the end of the text stays when more lines come. An
        // unexpected newline is such an error, also when it ends the text.
        const bool stays = parser.pos_ < text.size() || parser.newline_error_ == error.offset();
        // A resume point can split an operator across a line continuation, as in
        // |\<newline>|. Read the whole text again before such an error decides.
        if (stays && !fresh_parse_) {
            resume_ = {};
            fresh_parse_ = true;
            const bool result = complete(text, rules);
            fresh_parse_ = false;
            return result;
        }
        return stays;
    }
    if (parser.open_group_) {
        return false;
    }
    if (parser.open_here_document_) {
        if (!parser.open_bodies_.empty() && !text.empty() && text.back() == '\n') {
            open_document_ = OpenDocument{text.size(), std::move(parser.open_bodies_), 0,
                                          std::move(parser.open_body_line_)};
        }
        return false;
    }
    // A line continuation at the end joins the next line to this one.
    return parser.continuation_end_ != text.size();
}

List parse_program(std::string_view source, const GrammarRules& rules) {
    Parser parser(source, rules);
    List program;
    program.span = {0, source.size()};
    while (auto command = parser.next_complete_command()) {
        append_items(program, std::move(*command));
    }
    return program;
}

}  // namespace syntax

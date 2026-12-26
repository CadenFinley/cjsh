/*
  parser.cpp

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

#include "parser.h"

#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "grammar_rules.h"
#include "history_expansion.h"
#include "parser_utils.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "syntax_tree.h"
#include "variable_expander.h"
#include "word_scanner.h"

size_t Command::collect_env_assignments(
    std::vector<std::pair<std::string, std::string>>& assignments) const {
    size_t i = 0;
    for (; i < assignment_word_count; ++i) {
        std::string name;
        std::string value;
        if (!parse_env_assignment(args[i], name, value)) {
            break;
        }
        assignments.emplace_back(std::move(name), std::move(value));
    }
    return i;
}

// Preserve every redirection in source order.
void Command::add_redirection(CommandRedirectionType type, std::string value, int fd,
                              int target_fd) {
    redirection_order.push_back(CommandRedirection{type, fd, target_fd, std::move(value)});
}

int CommandRedirection::destination_fd() const {
    switch (type) {
        case CommandRedirectionType::Input:
        case CommandRedirectionType::HereDoc:
        case CommandRedirectionType::HereString:
            return fd >= 0 ? fd : STDIN_FILENO;
        case CommandRedirectionType::Output:
        case CommandRedirectionType::BothOutput:
            return STDOUT_FILENO;
        case CommandRedirectionType::Append:
        case CommandRedirectionType::ForceOutput:
            return fd >= 0 ? fd : STDOUT_FILENO;
        case CommandRedirectionType::StderrOutput:
            return STDERR_FILENO;
        default:
            return fd;
    }
}

bool Command::redirects_fd(int fd) const {
    return std::any_of(
        redirection_order.begin(), redirection_order.end(),
        [fd](const CommandRedirection& redirection) {
            return redirection.destination_fd() == fd ||
                   (redirection.type == CommandRedirectionType::BothOutput && fd == STDERR_FILENO);
        });
}

// history substitution is an input-stage operation, not ordinary variable
// expansion. leave text unchanged when disabled or stdin is not a terminal.
Parser::HistoryExpansionResult Parser::perform_history_expansion(const std::string& command) const {
    HistoryExpansionResult result;
    result.expanded_command = command;

    if (command.empty()) {
        return result;
    }

    if (!config::history_expansion_enabled) {
        return result;
    }

    if (isatty(STDIN_FILENO) == 0) {
        return result;
    }

    if (!HistoryExpansion::contains_history_expansion(command)) {
        return result;
    }
    auto history_entries = HistoryExpansion::read_history_entries();
    // the interactive loop records commands after execution; the current input is not staged.
    auto expansion = HistoryExpansion::expand(command, history_entries);

    if (expansion.has_error) {
        result.has_error = true;
        result.error_message = expansion.error_message;
        return result;
    }

    if (expansion.was_expanded) {
        result.was_expanded = true;
        result.expanded_command = expansion.expanded_command;
        result.print_only = expansion.print_only;
    }

    result.should_echo = expansion.should_echo;
    return result;
}

void Parser::ensure_parsers_initialized() {
    if (!variableExpander) {
        variableExpander = std::make_unique<VariableExpander>(shell, cjsh_env::env_vars());
    }
}

void Parser::set_aliases(const std::unordered_map<std::string, std::string>& new_aliases) {
    aliases = new_aliases;
}

std::unordered_map<std::string, std::string>& Parser::get_aliases() {
    return aliases;
}

void Parser::set_shell(Shell* new_shell) {
    shell = new_shell;
    ensure_parsers_initialized();
}

namespace {

bool is_blank(char ch) {
    return ch == ' ' || ch == '\t';
}

// The word has a quote character or a backslash that is not a line continuation.
bool has_quote(std::string_view raw) {
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\'' || raw[i] == '"') {
            return true;
        }
        if (raw[i] == '\\') {
            if (i + 1 == raw.size() || raw[i + 1] != '\n') {
                return true;
            }
            ++i;
        }
    }
    return false;
}

std::string without_line_continuations(std::string_view raw) {
    std::string text;
    text.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 1 < raw.size() && raw[i + 1] == '\n') {
            ++i;
        } else {
            text += raw[i];
        }
    }
    return text;
}

bool is_redirection(std::string_view op) {
    return op.find_first_of("<>") != std::string_view::npos;
}

// Return the command text of a backquote body, as the parser reads it.
std::string backquote_command(std::string_view body, bool in_double_quotes) {
    std::string text;
    text.reserve(body.size());
    for (size_t i = 0; i < body.size(); ++i) {
        if (body[i] == '\\' && i + 1 < body.size()) {
            const char escaped = body[i + 1];
            if (escaped == '\n') {
                ++i;
                continue;
            }
            if (escaped == '\\' || escaped == '`' || escaped == '$' ||
                (in_double_quotes && escaped == '"')) {
                text += escaped;
                ++i;
                continue;
            }
        }
        text += body[i];
    }
    return text;
}

// Return a backquote body that gives the command text.
std::string backquote_body(std::string_view command, bool in_double_quotes) {
    std::string body;
    body.reserve(command.size());
    for (const char ch : command) {
        if (ch == '\\' || ch == '`' || (in_double_quotes && ch == '"')) {
            body += '\\';
        }
        body += ch;
    }
    return body;
}

// Replace each alias in a text, as the lexer of bash and dash does. The expander reads
// the tokens of the parser and follows the grammar, so it knows which words are in a
// command position and which words are reserved there.
class AliasExpander {
   public:
    // With substitutions set, the expander also replaces the aliases in each command
    // substitution of the text.
    AliasExpander(const std::unordered_map<std::string, std::string>& aliases,
                  const syntax::GrammarRules& rules, bool substitutions)
        : aliases_(aliases), rules_(rules), substitutions_(substitutions) {
    }

    std::string run(const std::string& source);

   private:
    // The part of a for or select loop that comes next.
    enum class Loop : std::uint8_t {
        None,
        Name,
        InOrDo,
        Words,
        Do
    };
    // The part of a case command that comes next.
    enum class Case : std::uint8_t {
        Word,
        In,
        Item,
        Pattern,
        AfterPattern,
        Body
    };
    // The grammar position of a word.
    enum class Slot : std::uint8_t {
        Operand,
        Condition,
        FunctionName,
        LoopName,
        LoopInOrDo,
        LoopWords,
        LoopDo,
        CaseWord,
        CaseIn,
        CaseItem,
        CasePattern,
        CaseAfterPattern,
        Command,
        Argument,
    };
    // An alias whose value is not read to its end.
    struct Active {
        std::string name;
        size_t end = 0;      // the offset after the value
        bool blank = false;  // the value ends in a blank
    };

    Slot slot() const;
    bool is_active(const std::string& name) const;
    const std::string* word(std::string_view raw, std::string* name);
    void pass_word(Slot at, std::string_view raw, const std::string& name, bool quoted);
    void pass_command_word(std::string_view raw, const std::string& name, bool quoted);
    void pass_operator(std::string_view op);
    void pass_newline();
    bool expand_line(size_t line_begin, size_t line_end, const syntax::ScanToken* tokens,
                     size_t count);
    bool line_is_separate(const syntax::WordScan& scan, std::string_view line,
                          const std::string& value) const;
    void append(std::string_view text, size_t from, size_t to,
                const std::vector<syntax::Region>& regions, size_t shift, bool in_line,
                bool quoted = false);

    // The end of a value that is active in all of a substitution body.
    static constexpr size_t kWholeBody = static_cast<size_t>(-1) / 2;

    const std::unordered_map<std::string, std::string>& aliases_;
    const syntax::GrammarRules rules_;

    const bool substitutions_;
    std::string text_;                     // the text that the scan reads
    std::vector<syntax::Region> regions_;  // the regions of that scan
    std::string output_;                   // the expanded text
    size_t done_ = 0;                      // the text before this offset is in the output
    // The values that end after the current line, with the outer value first. The
    // offsets are offsets of text_.
    std::vector<Active> outer_;
    // The values that end in the current line, with offsets of the line.
    std::vector<Active> inner_;

    bool command_ = true;         // the next word can be a command name or a reserved word
    bool operand_ = false;        // the next word is the operand of a redirection
    bool check_next_ = false;     // the value of the last alias ended in a blank
    bool condition_ = false;      // the next word is in [[ ]]
    bool function_name_ = false;  // the next word is the name after the function keyword
    Loop loop_ = Loop::None;
    std::vector<Case> cases_;
};

AliasExpander::Slot AliasExpander::slot() const {
    if (operand_) {
        return Slot::Operand;
    }
    if (condition_) {
        return Slot::Condition;
    }
    if (function_name_) {
        return Slot::FunctionName;
    }
    switch (loop_) {
        case Loop::Name:
            return Slot::LoopName;
        case Loop::InOrDo:
            return Slot::LoopInOrDo;
        case Loop::Words:
            return Slot::LoopWords;
        case Loop::Do:
            return Slot::LoopDo;
        case Loop::None:
            break;
    }
    if (!cases_.empty()) {
        switch (cases_.back()) {
            case Case::Word:
                return Slot::CaseWord;
            case Case::In:
                return Slot::CaseIn;
            case Case::Item:
                return Slot::CaseItem;
            case Case::Pattern:
                return Slot::CasePattern;
            case Case::AfterPattern:
                return Slot::CaseAfterPattern;
            case Case::Body:
                break;
        }
    }
    return command_ ? Slot::Command : Slot::Argument;
}

bool AliasExpander::is_active(const std::string& name) const {
    const auto same = [&](const Active& active) { return active.name == name; };
    return std::any_of(inner_.begin(), inner_.end(), same) ||
           std::any_of(outer_.begin(), outer_.end(), same);
}

// Return the value that replaces the word and set name. If no alias applies, move
// the position after the word and return null.
const std::string* AliasExpander::word(std::string_view raw, std::string* name) {
    const Slot at = slot();
    const bool checked = std::exchange(check_next_, false);
    const bool has_keywords = at == Slot::Command || at == Slot::LoopInOrDo || at == Slot::LoopDo ||
                              at == Slot::CaseIn || at == Slot::CaseItem || at == Slot::Condition;
    if (!has_keywords && !checked) {
        pass_word(at, raw, {}, true);
        return nullptr;
    }
    const bool quoted = has_quote(raw);
    *name = quoted ? std::string() : without_line_continuations(raw);
    // A reserved word in its position is not an alias. In the other positions, only
    // the blank at the end of an alias value lets an alias apply.
    bool reserved = false;
    bool by_position = false;
    switch (at) {
        case Slot::Command:
            reserved = syntax::is_reserved_word(*name, rules_);
            by_position = true;
            break;
        case Slot::LoopInOrDo:
            reserved = *name == "in" || *name == "do" || *name == "{";
            by_position = true;
            break;
        case Slot::LoopDo:
            reserved = *name == "do" || *name == "{";
            by_position = true;
            break;
        case Slot::CaseIn:
            reserved = *name == "in";
            by_position = true;
            break;
        case Slot::CaseItem:
            reserved = *name == "esac";
            break;
        default:
            break;
    }
    if (!quoted && !reserved && (by_position || checked)) {
        const auto alias = aliases_.find(*name);
        if (alias != aliases_.end() && !is_active(*name)) {
            // The first word of the value has the same position as this word.
            check_next_ = checked;
            return &alias->second;
        }
    }
    pass_word(at, raw, *name, quoted);
    return nullptr;
}

void AliasExpander::pass_word(Slot at, std::string_view raw, const std::string& name, bool quoted) {
    const bool is_do = !quoted && (name == "do" || name == "{");
    switch (at) {
        case Slot::Operand:
            operand_ = false;
            break;
        case Slot::Condition:
            condition_ = quoted || name != "]]";
            break;
        case Slot::FunctionName:
            function_name_ = false;
            command_ = true;
            break;
        case Slot::LoopName:
            loop_ = Loop::InOrDo;
            break;
        case Slot::LoopInOrDo:
            if (!quoted && name == "in") {
                loop_ = Loop::Words;
            } else {
                loop_ = Loop::None;
                command_ = is_do;
            }
            break;
        case Slot::LoopDo:
            loop_ = Loop::None;
            if (is_do) {
                command_ = true;
            } else {
                // This text is not a loop. Read the word as the start of a command.
                command_ = true;
                pass_command_word(raw, name, quoted);
            }
            break;
        case Slot::CaseWord:
            cases_.back() = Case::In;
            break;
        case Slot::CaseIn:
            if (!quoted && name == "in") {
                cases_.back() = Case::Item;
            }
            break;
        case Slot::CaseItem:
            if (!quoted && name == "esac") {
                cases_.pop_back();
                command_ = false;
            } else {
                cases_.back() = Case::AfterPattern;
            }
            break;
        case Slot::CasePattern:
            cases_.back() = Case::AfterPattern;
            break;
        case Slot::Command:
            pass_command_word(raw, name, quoted);
            break;
        case Slot::LoopWords:
        case Slot::CaseAfterPattern:
        case Slot::Argument:
            break;
    }
}

void AliasExpander::pass_command_word(std::string_view raw, const std::string& name, bool quoted) {
    // A command name can follow an assignment.
    if (looks_like_assignment(std::string(raw))) {
        return;
    }
    command_ = false;
    if (quoted) {
        return;
    }
    if (name == "if" || name == "then" || name == "elif" || name == "else" || name == "while" ||
        name == "until" || name == "do" || name == "!" || name == "{" ||
        (rules_.time_keyword && name == "time") || (rules_.coprocess && name == "coproc")) {
        command_ = true;
    } else if (name == "for" || (name == "select" && syntax::is_reserved_word(name, rules_))) {
        loop_ = Loop::Name;
    } else if (name == "case") {
        cases_.push_back(Case::Word);
    } else if (name == "esac") {
        if (!cases_.empty()) {
            cases_.pop_back();
        }
    } else if (name == "function" && rules_.function_keyword) {
        function_name_ = true;
    } else if (name == "[[" && rules_.double_bracket_test) {
        condition_ = true;
    }
}

void AliasExpander::pass_operator(std::string_view op) {
    check_next_ = false;
    if (condition_) {
        return;
    }
    if (is_redirection(op)) {
        operand_ = true;
        return;
    }
    operand_ = false;
    function_name_ = false;
    if (op == ";;" || op == ";&" || op == ";;&") {
        loop_ = Loop::None;
        if (cases_.empty()) {
            command_ = true;
        } else {
            // A pattern comes next. It is not in a command position.
            cases_.back() = Case::Item;
            command_ = false;
        }
        return;
    }
    if (loop_ == Loop::None && !cases_.empty()) {
        Case& part = cases_.back();
        if (op == "(" && part == Case::Item) {
            part = Case::Pattern;
            return;
        }
        if (op == "|" && part == Case::AfterPattern) {
            part = Case::Pattern;
            return;
        }
        if (op == ")" && part != Case::Body && part != Case::Word && part != Case::In) {
            part = Case::Body;
            command_ = true;
            return;
        }
    }
    if (op == ";" && (loop_ == Loop::InOrDo || loop_ == Loop::Words || loop_ == Loop::Do)) {
        loop_ = Loop::Do;
        return;
    }
    loop_ = Loop::None;
    command_ = true;
}

void AliasExpander::pass_newline() {
    check_next_ = false;
    operand_ = false;
    function_name_ = false;
    if (condition_) {
        return;
    }
    if (loop_ == Loop::Words) {
        loop_ = Loop::Do;
    } else if (loop_ == Loop::Name) {
        loop_ = Loop::None;
    }
    command_ = true;
}

// True when a new scan of the line alone gives its tokens: the value did not open a
// quote, a substitution, or a here-document that continues after the line.
bool AliasExpander::line_is_separate(const syntax::WordScan& scan, std::string_view line,
                                     const std::string& value) const {
    if (!scan.complete || value.find('\n') != std::string::npos ||
        value.find("<<") != std::string::npos || (!line.empty() && line.back() == '\\')) {
        return false;
    }
    for (const auto& token : scan.tokens) {
        if (token.kind == syntax::ScanTokenKind::Newline) {
            return false;
        }
    }
    return std::all_of(scan.regions.begin(), scan.regions.end(), [](const auto& region) {
        return region.closed || region.kind == syntax::RegionKind::HereDocumentBody ||
               region.kind == syntax::RegionKind::HereDocumentDelimiter;
    });
}

// Expand the aliases of one line of text_: the count tokens before its newline. Return
// false when a value changes how the scan reads the next lines. text_ then starts with
// this line, and done_ is the offset where the expansion continues after a new scan.
bool AliasExpander::expand_line(size_t line_begin, size_t line_end, const syntax::ScanToken* tokens,
                                size_t count) {
    if (line_begin > done_) {
        append(text_, done_, line_begin, regions_, 0, false);
        done_ = line_begin;
    }
    std::string_view line = std::string_view(text_).substr(line_begin, line_end - line_begin);
    std::string changed;                       // the line after a substitution
    std::vector<syntax::ScanToken> rescanned;  // its tokens
    std::vector<syntax::Region> rescanned_regions;
    const std::vector<syntax::Region>* regions = &regions_;
    size_t shift = line_begin;        // the offset of the line in the token and region spans
    size_t pos = done_ - line_begin;  // the line before pos is in the output

    // The values that end in this line get offsets of the line.
    size_t keep = outer_.size();
    while (keep > 0 && outer_[keep - 1].end <= line_end) {
        --keep;
    }
    inner_.clear();
    for (size_t i = keep; i < outer_.size(); ++i) {
        Active active = std::move(outer_[i]);
        active.end = active.end > line_begin ? active.end - line_begin : 0;
        inner_.push_back(std::move(active));
    }
    outer_.resize(keep);

    for (size_t i = 0; i < count; ++i) {
        const auto kind = tokens[i].kind;
        const size_t begin = tokens[i].span.begin - shift;
        const size_t end = tokens[i].span.end - shift;
        if (end <= pos) {
            continue;  // an earlier scan read this token
        }
        while (!inner_.empty() && inner_.back().end <= begin) {
            check_next_ = inner_.back().blank;
            inner_.pop_back();
        }
        const std::string_view raw = line.substr(begin, end - begin);
        if (kind == syntax::ScanTokenKind::Word && begin >= pos) {
            // A number or {name} before a redirection operator is a descriptor.
            const bool before_redirection =
                i + 1 < count && tokens[i + 1].kind == syntax::ScanTokenKind::Operator &&
                tokens[i + 1].span.begin == tokens[i].span.end &&
                is_redirection(line.substr(end, tokens[i + 1].span.end - tokens[i + 1].span.begin));
            const bool descriptor =
                before_redirection &&
                (raw.find_first_not_of("0123456789") == std::string_view::npos ||
                 (rules_.named_descriptor && raw.size() > 2 && raw.front() == '{' &&
                  raw.back() == '}'));
            std::string name;
            const std::string* value = descriptor ? nullptr : word(raw, &name);
            if (value != nullptr) {
                output_.append(line, pos, begin - pos);
                pos = begin;
                std::string next;
                next.reserve(line.size() - raw.size() + value->size());
                next.append(line, 0, begin).append(*value).append(line, end);
                const size_t value_end = begin + value->size();
                for (auto& active : inner_) {
                    active.end =
                        active.end >= end ? active.end - raw.size() + value->size() : value_end;
                }
                inner_.push_back(
                    {std::move(name), value_end, !value->empty() && is_blank(value->back())});
                changed = std::move(next);
                line = changed;
                syntax::WordScan scan = syntax::scan_words(line, rules_);
                if (!line_is_separate(scan, line, *value)) {
                    // Read this line and the rest of the text again as one text.
                    for (auto& active : outer_) {
                        active.end = active.end - line_end + changed.size();
                    }
                    outer_.insert(outer_.end(), std::make_move_iterator(inner_.begin()),
                                  std::make_move_iterator(inner_.end()));
                    inner_.clear();
                    changed.append(text_, line_end);
                    text_ = std::move(changed);
                    done_ = pos;
                    return false;
                }
                rescanned = std::move(scan.tokens);
                rescanned_regions = std::move(scan.regions);
                regions = &rescanned_regions;
                tokens = rescanned.data();
                count = rescanned.size();
                shift = 0;
                i = static_cast<size_t>(-1);
                continue;
            }
        } else if (kind == syntax::ScanTokenKind::Operator) {
            pass_operator(raw);
        } else if (kind == syntax::ScanTokenKind::Arithmetic) {
            // A (( )) command, or the (( )) of a for loop.
            check_next_ = false;
            if (loop_ == Loop::Name) {
                loop_ = Loop::Do;
            } else {
                command_ = false;
            }
        }
        append(line, pos, end, *regions, shift, true);
        pos = end;
    }
    output_.append(line, pos);
    inner_.clear();
    done_ = line_end;
    return true;
}

// Append text[from, to) to the output. With substitutions_ set, replace the aliases in each
// command substitution of that range. A region has the offset of the text plus shift. The
// values of inner_ can end in a range of a line. The values of outer_ end after that line.
// With quoted set, the range is in a here-document body.
void AliasExpander::append(std::string_view text, size_t from, size_t to,
                           const std::vector<syntax::Region>& regions, size_t shift, bool in_line,
                           bool quoted) {
    size_t pos = from;
    // The end of the double quotes or here-document body that are open.
    size_t quotes_end = quoted ? to : 0;
    size_t read_end = 0;  // the end of the last substitution, as a region offset
    for (const auto& region : regions) {
        if (!substitutions_) {
            break;
        }
        if (region.span.begin < shift + from || region.span.begin < read_end) {
            continue;  // before the range, or inside a substitution that a child expander reads
        }
        if (region.span.begin >= shift + to) {
            break;
        }
        const size_t begin = region.span.begin - shift;
        const size_t end = region.span.end - shift;
        if (region.kind == syntax::RegionKind::HereDocumentBody) {
            // The scan of the text does not read a body. Read the expansions of the body here.
            read_end = region.span.end;
            if (!region.literal && end <= to) {
                std::vector<syntax::Region> nested =
                    syntax::scan_here_document(text.substr(begin, end - begin), rules_);
                for (auto& inner : nested) {
                    inner.span = {inner.span.begin + begin, inner.span.end + begin};
                }
                output_.append(text, pos, begin - pos);
                append(text, begin, end, nested, 0, in_line, true);
                pos = end;
            }
            continue;
        }
        if (region.kind == syntax::RegionKind::DoubleQuoted) {
            quotes_end = std::max(quotes_end, end);
            continue;
        }
        const bool backquote = region.kind == syntax::RegionKind::Backquote;
        if (!backquote && region.kind != syntax::RegionKind::CommandSubstitution &&
            region.kind != syntax::RegionKind::ProcessSubstitution) {
            continue;
        }
        read_end = region.span.end;
        const size_t body_begin = begin + (backquote ? 1 : 2);
        if (!region.closed || end > to || end <= body_begin) {
            continue;  // the text does not complete this substitution
        }
        const size_t body_end = end - 1;
        const bool in_double_quotes = begin < quotes_end;
        const std::string_view raw = text.substr(body_begin, body_end - body_begin);
        std::string command =
            backquote ? backquote_command(raw, in_double_quotes) : std::string(raw);

        // An alias does not apply in a part of the body that is in its own value.
        AliasExpander child(aliases_, rules_, true);
        const auto inherit = [&](const Active& active) {
            if (active.end >= body_end) {
                child.outer_.push_back({active.name, kWholeBody, false});
            } else if (active.end > body_begin) {
                const size_t length = active.end - body_begin;
                child.outer_.push_back(
                    {active.name,
                     backquote ? backquote_command(raw.substr(0, length), in_double_quotes).size()
                               : length,
                     false});
            }
        };
        if (in_line) {
            for (const auto& active : outer_) {
                child.outer_.push_back({active.name, kWholeBody, false});
            }
        }
        std::for_each(in_line ? inner_.begin() : outer_.begin(),
                      in_line ? inner_.end() : outer_.end(), inherit);

        std::string expanded = child.run(command);
        output_.append(text, pos, body_begin - pos);
        if (expanded == command) {
            output_.append(raw);
        } else {
            output_.append(backquote ? backquote_body(expanded, in_double_quotes) : expanded);
        }
        pos = body_end;
    }
    output_.append(text, pos, to - pos);
}

std::string AliasExpander::run(const std::string& source) {
    text_ = source;
    for (bool again = true; again;) {
        again = false;
        syntax::WordScan scan = syntax::scan_words(text_, rules_);
        regions_ = std::move(scan.regions);
        const auto& tokens = scan.tokens;
        for (size_t first = 0; first < tokens.size() && !again;) {
            size_t last = first;
            while (last < tokens.size() && tokens[last].kind != syntax::ScanTokenKind::Newline) {
                ++last;
            }
            const size_t line_end = last < tokens.size() ? tokens[last].span.begin : text_.size();
            if (last > first && tokens[last - 1].span.end > done_) {
                // A scan can start at the start of the line that has the first token.
                const size_t at = tokens[first].span.begin;
                const size_t line_begin = at == 0 ? 0 : text_.rfind('\n', at - 1) + 1;
                again = !expand_line(line_begin, line_end, &tokens[first], last - first);
            }
            if (!again && last < tokens.size() && tokens[last].span.end > done_) {
                append(text_, done_, tokens[last].span.end, regions_, 0, false);
                done_ = tokens[last].span.end;
                pass_newline();
            }
            first = last + 1;
        }
    }
    append(text_, done_, text_.size(), regions_, 0, false);
    return std::move(output_);
}

}  // namespace

std::string Parser::expand_aliases(const std::string& source, bool require_option) const {
    if (aliases.empty() ||
        (require_option && shell && !shell->get_shell_option(ShellOption::ExpandAliases))) {
        return source;
    }
    // Bash reads the body of a command substitution again when the body runs, so the bash
    // dialect expands the aliases of a body then. POSIX mode does the same.
    return AliasExpander(aliases, syntax::current_grammar_rules(),
                         !config::is_bash_mode() && !config::is_posix_mode())
        .run(source);
}

void Parser::expand_env_vars(std::string& arg, const PromptLiterals* literals) {
    if (!variableExpander) {
        variableExpander = std::make_unique<VariableExpander>(shell, cjsh_env::env_vars());
    }
    variableExpander->expand_env_vars(arg, literals);
}

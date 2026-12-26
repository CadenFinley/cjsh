/*
  syntax_printer.cpp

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

#include "syntax_printer.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "parser_utils.h"
#include "syntax_tree.h"

namespace syntax {

namespace {

constexpr size_t kIndentWidth = 4;

class Printer {
   public:
    // An inline printer writes a command substitution: it starts at the left margin and
    // separates commands with "; ".
    Printer(std::string_view source, bool inline_text) : source_(source), inline_(inline_text) {
    }

    void function(const std::string& name, const Command& body) {
        out_ += name + " () \n";
        const bool was_inline = inline_;
        inline_ = false;
        indent();
        out_ += "{ \n";
        indent_ += kIndentWidth;
        indent();
        if (body.kind == CommandKind::Group) {
            list(body.lists.front());
        } else {
            command(body);
        }
        flush_documents();
        end_block("}");
        if (body.kind == CommandKind::Group) {
            redirections(body);
        }
        after_document_ = false;
        inline_ = was_inline;
    }

    void list(const List& commands) {
        for (size_t i = 0; i < commands.items.size(); ++i) {
            const ListItem& item = commands.items[i];
            and_or(item.and_or);
            const bool last = i + 1 == commands.items.size();
            const AutoBackground automatic = item.and_or.pipelines.back().auto_background;
            if (item.background || automatic != AutoBackground::None) {
                out_ += automatic == AutoBackground::Notify   ? " &^"
                        : automatic == AutoBackground::Silent ? " &^!"
                                                              : " &";
                if (!last) {
                    out_ += flush_documents() ? "  " : " ";
                }
            } else if (!last) {
                separator(item, commands.items[i + 1]);
            }
        }
    }

    std::string finish() {
        flush_documents();
        return std::move(out_);
    }

    // The text without the here-documents that wait for the end of the line.
    std::string line() {
        return std::move(out_);
    }

    std::string word(const Word& value) {
        std::string text;
        parts(value.parts, value.span, text, false);
        return text;
    }

    void head(const Command& value) {
        if (value.kind == CommandKind::Case) {
            out_ += "case " + word(value.words.front()) + " in ";
            return;
        }
        out_ += value.kind == CommandKind::For ? "for " : "select ";
        out_ += value.name + " in";
        if (!value.has_in) {
            out_ += " \"$@\"";
            return;
        }
        words(value.words);
        if (value.words.empty()) {
            out_ += ' ';
        }
    }

    std::string loop_expression(const Word& value) {
        std::string text = word(value);
        (void)text.erase(0, std::min(text.find_first_not_of(" \t\n"), text.size()));
        return text.empty() ? "1" : text;
    }

   private:
    void indent() {
        out_.append(indent_, ' ');
    }

    // Write the here-documents that wait for the end of the line.
    bool flush_documents() {
        if (documents_.empty()) {
            return false;
        }
        out_ += '\n';
        const auto documents = std::move(documents_);
        documents_.clear();
        for (const HereDocument* document : documents) {
            std::string_view body =
                source_.substr(document->body.begin, document->body.end - document->body.begin);
            while (!body.empty()) {
                const size_t end = std::min(body.find('\n'), body.size() - 1) + 1;
                std::string_view line = body.substr(0, end);
                if (document->strip_tabs) {
                    line.remove_prefix(std::min(line.find_first_not_of('\t'), line.size()));
                }
                out_ += line;
                body.remove_prefix(end);
            }
            if (out_.back() != '\n') {
                out_ += '\n';
            }
            out_ += document->delimiter + '\n';
        }
        after_document_ = true;
        return true;
    }

    void separator(const ListItem& item, const ListItem& next) {
        const bool has_documents = flush_documents();
        if (inline_) {
            const size_t begin = item.span.end;
            const std::string_view gap =
                source_.substr(begin, next.span.begin > begin ? next.span.begin - begin : 0);
            out_ += gap.find('\n') != std::string_view::npos ? "\n" : "; ";
            return;
        }
        if (!has_documents) {
            if (!after_document_) {
                out_ += ';';
            }
            after_document_ = false;
        }
        out_ += '\n';
        indent();
    }

    // A semicolon after the last command of a block, unless a here-document or & ends it.
    void semicolon() {
        flush_documents();
        if (out_.back() != '\n' && out_.back() != '&') {
            out_ += ';';
        }
    }

    void end_block(const char* text) {
        out_ += '\n';
        indent_ -= kIndentWidth;
        indent();
        out_ += text;
    }

    // The keyword "then" or "do" after a condition.
    void condition(const List& commands, const char* keyword) {
        list(commands);
        semicolon();
        if (after_document_) {
            indent();
            after_document_ = false;
        } else {
            out_ += ' ';
        }
        out_ += keyword;
    }

    void block(const List& commands, const char* end) {
        out_ += '\n';
        indent_ += kIndentWidth;
        indent();
        list(commands);
        semicolon();
        end_block(end);
    }

    void and_or(const AndOr& value) {
        for (size_t i = 0; i < value.pipelines.size(); ++i) {
            if (i > 0) {
                out_ += ' ' + value.operators[i - 1] + ' ';
                if (flush_documents()) {
                    out_ += ' ';
                }
            }
            pipeline(value.pipelines[i]);
            if (i + 1 < value.pipelines.size()) {
                const AutoBackground automatic = value.pipelines[i].auto_background;
                if (automatic != AutoBackground::None) {
                    out_ += automatic == AutoBackground::Notify ? " &^" : " &^!";
                }
            }
        }
    }

    void pipeline(const Pipeline& value) {
        if (value.timed) {
            out_ += value.time_posix ? "time -p " : "time ";
        }
        if (value.negated) {
            out_ += "! ";
        }
        for (size_t i = 0; i < value.commands.size(); ++i) {
            if (i > 0) {
                out_ += value.operators[i - 1] == "|&" ? " 2>&1 |" : " |";
                out_ += flush_documents() ? "  " : " ";
            }
            command(value.commands[i]);
        }
    }

    void words(const std::vector<Word>& values) {
        for (const Word& value : values) {
            out_ += ' ';
            out_ += word(value);
        }
    }

   public:
    void command(const Command& value) {
        switch (value.kind) {
            case CommandKind::Simple:
                simple(value);
                return;
            case CommandKind::Coprocess: {
                out_ += "coproc ";
                const Pipeline& body = value.lists.front().items.front().and_or.pipelines.front();
                if (body.commands.empty() || body.commands.front().kind != CommandKind::Simple) {
                    out_ += value.name + ' ';
                }
                pipeline(body);
                break;
            }
            case CommandKind::Subshell:
                out_ += "( ";
                list(value.lists.front());
                flush_documents();
                out_ += " )";
                after_document_ = false;
                break;
            case CommandKind::Group:
                group(value.lists.front());
                break;
            case CommandKind::If:
                conditional(value, 0);
                break;
            case CommandKind::While:
            case CommandKind::Until:
                out_ += value.kind == CommandKind::While ? "while " : "until ";
                condition(value.lists.front(), "do");
                block(value.lists.back(), "done");
                break;
            case CommandKind::For:
            case CommandKind::Select:
                head(value);
                out_ += ";\n";
                indent();
                out_ += "do";
                block(value.lists.front(), "done");
                break;
            case CommandKind::ArithmeticFor:
                out_ += "for ((";
                for (size_t i = 0; i < value.words.size(); ++i) {
                    out_ += (i > 0 ? "; " : "") + loop_expression(value.words[i]);
                }
                out_ += "))\n";
                indent();
                out_ += "do";
                block(value.lists.front(), "done");
                break;
            case CommandKind::Case:
                cases(value);
                break;
            case CommandKind::Function:
                out_ += "function ";
                function(value.name, value.children.front());
                break;
            case CommandKind::Arithmetic:
                out_ += word(value.words.front());
                break;
            case CommandKind::Test:
                test(value.words);
                break;
        }
        redirections(value);
    }

   private:
    void simple(const Command& value) {
        const size_t begin = out_.size();
        words(value.assignments);
        words(value.words);
        redirections(value);
        if (out_.size() > begin) {
            (void)out_.erase(begin, 1);  // the blank before the first element
        }
    }

    void group(const List& commands) {
        if (inline_) {
            out_ += "{ ";
            list(commands);
            semicolon();
            out_ += " }";
            return;
        }
        out_ += "{ \n";
        indent_ += kIndentWidth;
        indent();
        list(commands);
        flush_documents();
        end_block("}");
        after_document_ = false;
    }

    // The lists of an if command from INDEX. An elif becomes a nested if, as in Bash.
    void conditional(const Command& value, size_t index) {
        out_ += "if ";
        condition(value.lists[index], "then");
        const size_t left = value.lists.size() - index - 2;
        block(value.lists[index + 1], left == 0 ? "fi" : "else");
        if (left == 1) {
            block(value.lists[index + 2], "fi");
        } else if (left > 1) {
            out_ += '\n';
            indent_ += kIndentWidth;
            indent();
            conditional(value, index + 2);
            semicolon();
            end_block("fi");
        }
    }

    void cases(const Command& value) {
        head(value);
        indent_ += kIndentWidth;
        bool first = true;
        for (const CaseItem& item : value.items) {
            if (!inline_ || !first) {
                out_ += '\n';
                indent();
            }
            first = false;
            for (size_t i = 0; i < item.patterns.size(); ++i) {
                out_ += (i > 0 ? " | " : "") + word(item.patterns[i]);
            }
            out_ += ")\n";
            if (item.body && !item.body->items.empty()) {
                indent_ += kIndentWidth;
                indent();
                list(*item.body);
                flush_documents();
                indent_ -= kIndentWidth;
            }
            out_ += '\n';
            indent();
            out_ += item.terminator.empty() ? ";;" : item.terminator;
        }
        end_block("esac");
    }

    // Bash writes the implied -n of a condition with one word.
    void test(const std::vector<Word>& values) {
        out_ += "[[";
        bool start = true;
        for (size_t i = 0; i < values.size(); ++i) {
            const std::string text = word(values[i]);
            const auto ends_condition = [&](size_t index) {
                if (index >= values.size()) {
                    return true;
                }
                const std::string next = span_text(values[index].span);
                return next == "&&" || next == "||" || next == ")";
            };
            const bool prefix = text == "!" || text == "(";
            if (start && !prefix && ends_condition(i + 1)) {
                out_ += " -n";
            }
            out_ += ' ' + text;
            start = (start && prefix) || text == "&&" || text == "||";
        }
        out_ += " ]]";
    }

    void redirections(const Command& value) {
        for (const Redirection& redirection : value.redirections) {
            out_ += ' ';
            this->redirection(redirection);
        }
    }

    void redirection(const Redirection& value) {
        const std::string target = word(value.target);
        const bool duplicate = value.op == "<&" || value.op == ">&";
        const size_t digits = target.find_first_not_of("0123456789");
        const bool descriptor =
            duplicate && !target.empty() &&
            (target == "-" || digits == std::string::npos ||
             (digits > 0 && digits + 1 == target.size() && target.back() == '-'));
        if (!value.fd_variable.empty()) {
            out_ += '{' + value.fd_variable + '}';
        } else if (value.fd >= 0 && (duplicate || value.fd != (value.op.front() == '<' ? 0 : 1))) {
            out_ += std::to_string(value.fd);
        } else if (descriptor) {
            out_ += value.op == "<&" ? '0' : '1';
        }
        if (value.here_document) {
            out_ += value.op;
            out_ += value.here_document->quoted ? '\'' + value.here_document->delimiter + '\''
                                                : value.here_document->delimiter;
            documents_.push_back(value.here_document.get());
            return;
        }
        // Bash closes a descriptor with >& for each operator.
        out_ += target == "-" && duplicate ? ">&" : value.op;
        if (!duplicate) {
            out_ += ' ';
        }
        out_ += target;
    }

    std::string span_text(const Span& span) const {
        return std::string(source_.substr(span.begin, span.end - span.begin));
    }

    // Copy the text between the parts without its line continuations.
    void gap(size_t begin, size_t end, std::string& text) const {
        while (begin < end) {
            if (source_[begin] == '\\' && begin + 1 < end) {
                if (source_[begin + 1] != '\n') {
                    text.append(source_, begin, 2);
                }
                begin += 2;
            } else {
                text += source_[begin++];
            }
        }
    }

    void parts(const std::vector<WordPart>& values, const Span& span, std::string& text,
               bool quoted) {
        size_t position = span.begin;
        for (const WordPart& value : values) {
            gap(position, value.span.begin, text);
            // $"text" loses its $, because the shell translated it.
            if (value.kind == WordPartKind::DoubleQuoted && !text.empty() && text.back() == '$' &&
                source_[value.span.begin - 1] == '$') {
                text.pop_back();
            }
            part(value, text, quoted);
            position = value.span.end;
        }
        gap(position, span.end, text);
    }

    void part(const WordPart& value, std::string& text, bool quoted) {
        switch (value.kind) {
            case WordPartKind::Literal:
            case WordPartKind::Escape:
                gap(value.span.begin, value.span.end, text);
                return;
            case WordPartKind::DoubleQuoted:
                parts(value.parts(), value.span, text, true);
                return;
            case WordPartKind::Arithmetic:
            case WordPartKind::Parameter:
                parts(value.parts(), value.span, text, quoted);
                return;
            case WordPartKind::DollarSingleQuoted:
                if (!quoted) {
                    text += '\'';
                    for (const char byte : decode_ansi_c_escapes(
                             source_.substr(value.span.begin + 2,
                                            value.span.end - value.span.begin - 3),
                             true)) {
                        text +=
                            byte == '\'' ? std::string_view("'\\''") : std::string_view(&byte, 1);
                    }
                    text += '\'';
                    return;
                }
                break;
            case WordPartKind::CommandSubstitution:
            case WordPartKind::ProcessSubstitution:
                substitution(value, text);
                return;
            case WordPartKind::ArrayLiteral: {
                text += '(';
                const auto* elements = std::get_if<WordPart::Elements>(&value.payload);
                if (elements != nullptr) {
                    for (const Word& element : *elements) {
                        if (text.back() != '(' || &element != &elements->front()) {
                            text += ' ';
                        }
                        parts(element.parts, element.span, text, false);
                    }
                }
                text += ')';
                return;
            }
            default:
                break;
        }
        text += span_text(value.span);
    }

    void substitution(const WordPart& value, std::string& text) {
        const std::string raw = span_text(value.span);
        const auto* payload = std::get_if<WordPart::Substitution>(&value.payload);
        if (payload == nullptr || !payload->body || raw.size() < 3 || raw[1] != '(') {
            text += raw;
            return;
        }
        Printer printer(source_, true);
        printer.list(*payload->body);
        // Keep the source of a here-document and of $( (, which must not become $((.
        if (printer.after_document_ || !printer.documents_.empty() ||
            (!printer.out_.empty() && printer.out_.front() == '(')) {
            text += raw;
            return;
        }
        text += raw.substr(0, 2) + printer.out_ + ')';
    }

    std::string_view source_;
    std::string out_;
    std::vector<const HereDocument*> documents_;
    size_t indent_ = 0;
    bool inline_ = false;
    bool after_document_ = false;
};

}  // namespace

std::string print_command(const Command& command, std::string_view source) {
    Printer printer(source, true);
    printer.command(command);
    return printer.finish();
}

std::string print_command_line(const Command& command, std::string_view source) {
    Printer printer(source, true);
    printer.command(command);
    return printer.line();
}

std::string print_command_head(const Command& command, std::string_view source) {
    Printer printer(source, true);
    printer.head(command);
    return printer.finish();
}

std::string print_loop_expression(const Word& expression, std::string_view source) {
    return "((" + Printer(source, true).loop_expression(expression) + "))";
}

std::string print_function(const std::string& name, const Command& body, std::string_view source) {
    Printer printer(source, false);
    printer.function(name, body);
    return printer.finish();
}

}  // namespace syntax

/*
  syntax_tree.h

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

#ifndef CJSH_CORE_SRC_PARSING_SYNTAX_TREE_H
#define CJSH_CORE_SRC_PARSING_SYNTAX_TREE_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace syntax {

// A byte range [begin, end) in the parsed source.
struct Span {
    size_t begin = 0;
    size_t end = 0;
};

struct List;
struct Word;

enum class WordPartKind : std::uint8_t {
    Literal,              // unquoted characters
    Escape,               // backslash and the next character
    SingleQuoted,         // '...'
    DollarSingleQuoted,   // $'...'
    DoubleQuoted,         // "..." (parts holds its expansions)
    Parameter,            // $name, $1, $@, and ${...} (parts holds nested expansions)
    CommandSubstitution,  // $( list )
    Backquote,            // `list`
    Arithmetic,           // $(( expression ))
    ProcessSubstitution,  // <( list ) and >( list )
    ArrayLiteral,         // ( words ) after name= (elements holds the words)
    ExtendedGlob,         // @( patterns ) and the other extglob groups
};

struct WordPart {
    using Parts = std::vector<WordPart>;
    using Elements = std::vector<Word>;

    struct Substitution {
        std::shared_ptr<List> body;
        // Backquote body spans index this text.
        std::string text;
        // The count of characters before the body of the other forms. A line continuation
        // can stand in the characters that open the substitution, so the count is not a constant.
        size_t body_offset = 0;
        bool no_fork = false;
        bool reply_capture = false;
    };

    WordPartKind kind = WordPartKind::Literal;
    Span span;
    std::variant<Parts, Elements, Substitution, std::string> payload;

    const Parts& parts() const {
        static const Parts empty;
        const auto* parts = std::get_if<Parts>(&payload);
        return parts ? *parts : empty;
    }

    std::string_view generated_text() const {
        const auto* text = std::get_if<std::string>(&payload);
        return text ? std::string_view(*text) : std::string_view{};
    }
};

struct Word {
    Span span;
    std::vector<WordPart> parts;
};

struct HereDocument {
    std::string delimiter;
    bool quoted = false;      // the delimiter has a quote, so the body is not expanded
    bool strip_tabs = false;  // <<- removes leading tabs
    Span body;                // the body lines, without the delimiter line
};

struct Redirection {
    Span span;
    int fd = -1;              // -1 when the operator has no descriptor number
    std::string fd_variable;  // the name in {name}>file or {name[index]}>file
    std::string op;           // <, >, >>, <&, >&, <>, >|, <<, <<-, <<<, &>, &>>
    Word target;              // file, descriptor, word, or here-document delimiter
    std::shared_ptr<HereDocument> here_document;
};

enum class CommandKind : std::uint8_t {
    Simple,
    Coprocess,      // name, lists: child pipeline
    Subshell,       // ( list )
    Group,          // { list; }
    If,             // lists: condition, body, [condition, body]..., [else body]
    While,          // lists: condition, body
    Until,          // lists: condition, body
    For,            // name, words, lists: body
    ArithmeticFor,  // arithmetic, lists: body
    Select,         // name, words, lists: body
    Case,           // words: subject, items
    Function,       // name, children: body
    Arithmetic,     // (( expression ))
    Test,           // [[ words ]]
};

struct CaseItem {
    std::vector<Word> patterns;
    std::shared_ptr<List> body;
    std::string terminator;  // ;;, ;&, ;;&, or empty before esac
};

struct Command {
    CommandKind kind = CommandKind::Simple;
    Span span;
    std::string name;     // loop variable or function name
    bool has_in = false;  // for and select: the words come from an in clause
    std::vector<Word> assignments;
    std::vector<Word> words;
    std::vector<Redirection> redirections;
    std::vector<List> lists;
    std::vector<CaseItem> items;
    std::vector<Command> children;
};

enum class AutoBackground : std::uint8_t {
    None,
    Notify,
    Silent
};

struct Pipeline {
    Span span;
    bool negated = false;
    bool timed = false;
    bool time_posix = false;
    AutoBackground auto_background = AutoBackground::None;
    std::vector<Command> commands;       // empty for a time keyword without a command
    std::vector<std::string> operators;  // | or |& between commands
};

struct AndOr {
    Span span;
    std::vector<Pipeline> pipelines;
    std::vector<std::string> operators;  // && or || between pipelines
};

struct ListItem {
    Span span;
    AndOr and_or;
    bool background = false;
};

struct List {
    Span span;
    std::vector<ListItem> items;
};

// The output of a tolerant scan. A tolerant scan reads tokens without the grammar and
// accepts unfinished input, as in the line editor.

enum class RegionKind : std::uint8_t {
    Escape,                 // a backslash and the next character, or a line continuation
    SingleQuoted,           // '...'
    DollarSingleQuoted,     // $'...'
    DoubleQuoted,           // "..."
    Parameter,              // $name and ${...}
    CommandSubstitution,    // $( list )
    Backquote,              // `list`
    Arithmetic,             // $(( expression )) and the (( )) command
    ProcessSubstitution,    // <( list ) and >( list )
    ArrayLiteral,           // ( words ) after name=
    ExtendedGlob,           // @( patterns ) and the other extglob groups
    Comment,                // # to the end of the line
    HereDocumentDelimiter,  // the word after << or <<-, and the line that ends the body
    HereDocumentBody,       // the body lines
};

// One construct at any nesting level. A construct that the input does not close has
// closed = false and ends at the end of the source.
struct Region {
    RegionKind kind = RegionKind::Escape;
    Span span;
    bool closed = true;
    bool literal = false;  // a here-document body with a quoted delimiter has no expansions
};

enum class ScanTokenKind : std::uint8_t {
    Word,
    Operator,
    Newline,
    Arithmetic,  // a (( )) command or the (( )) of a for loop
};

struct ScanToken {
    ScanTokenKind kind = ScanTokenKind::Word;
    Span span;
};

struct WordScan {
    std::vector<ScanToken> tokens;  // the tokens that are not inside a substitution
    std::vector<Region> regions;    // ordered by begin, and the outer region first
    bool complete = true;           // false when the scan stopped at an error, such as deep nesting
};

}  // namespace syntax

#endif

/*
  word_scanner.h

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

#ifndef CJSH_CORE_SRC_PARSING_WORD_SCANNER_H
#define CJSH_CORE_SRC_PARSING_WORD_SCANNER_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "grammar_rules.h"
#include "syntax_tree.h"

namespace syntax {

// Read text as shell tokens with the lexer of the parser. The scan accepts
// unfinished input: an unclosed quote or substitution ends at the end of the text.
WordScan scan_words(std::string_view text, const GrammarRules& rules);
// The same, with the rules of the current dialect.
WordScan scan_words(std::string_view text);
// Read the body of a here-document that has an unquoted delimiter. Return the regions of
// its expansions, with offsets of the body.
std::vector<Region> scan_here_document(std::string_view body, const GrammarRules& rules);

// The quote that contains a byte.
enum class Quote : std::uint8_t {
    None,          // shell syntax, also the body of a $( ) or backquote substitution
    Single,        // '...'
    DollarSingle,  // $'...'
    Double,        // "..."
    Comment,       // # to the end of the line
    HereDocument,  // a here-document body
};

// The quoting of each byte of a text, from one scan. The consumers of the editor
// and of validation read quotes here, and keep no quote state of their own.
class QuoteMap {
   public:
    QuoteMap(std::string_view text, const GrammarRules& rules);
    explicit QuoteMap(std::string_view text);

    // The quote around byte i. At or after the end of the text, the quote that is
    // open at the end.
    Quote quote(size_t i) const {
        return at(i).quote();
    }
    // Byte i is a quote character that starts or ends a quote, or a backslash that escapes.
    bool mark(size_t i) const {
        return at(i).mark();
    }
    // A backslash escapes byte i. At the end of the text: the text ends with a
    // backslash that escapes nothing yet.
    bool escaped(size_t i) const {
        return at(i).escaped();
    }
    // Byte i is shell syntax: not quoted, not escaped, not a quote mark, and not in a comment.
    bool plain(size_t i) const {
        return at(i).bits == 0;
    }
    // Byte i is in quotes or escaped, or is a quote mark.
    bool quoted(size_t i) const {
        const Byte byte = at(i);
        const Quote q = byte.quote();
        return (q != Quote::None && q != Quote::Comment) || byte.mark() || byte.escaped();
    }
    size_t size() const {
        return bytes_.size() - 1;
    }
    const WordScan& scan() const {
        return scan_;
    }

   private:
    struct Byte {
        static constexpr std::uint8_t kQuoteMask = 0x07U;
        static constexpr std::uint8_t kMarkBit = 0x08U;
        static constexpr std::uint8_t kEscapedBit = 0x10U;

        std::uint8_t bits = 0;

        Quote quote() const {
            return static_cast<Quote>(bits & kQuoteMask);
        }
        void set_quote(Quote value) {
            bits =
                static_cast<std::uint8_t>((bits & ~kQuoteMask) | static_cast<std::uint8_t>(value));
        }
        bool mark() const {
            return (bits & kMarkBit) != 0;
        }
        void set_mark() {
            bits |= kMarkBit;
        }
        bool escaped() const {
            return (bits & kEscapedBit) != 0;
        }
        void set_escaped() {
            bits |= kEscapedBit;
        }
    };
    static_assert(sizeof(Byte) == 1);
    const Byte& at(size_t i) const {
        return bytes_[i < bytes_.size() ? i : bytes_.size() - 1];
    }
    void paint(std::string_view text);

    WordScan scan_;
    std::vector<Byte> bytes_;  // one entry for each byte, and one for the end
};

// The text of each word in text, split at unquoted blanks and newlines. A
// substitution is part of one word. Operators stay in the word next to them:
// "a|b c" gives "a|b" and "c". Comments and here-document bodies are not words.
// When remove_quotes is true, remove the quote marks and the escaping backslashes.
std::vector<std::string> split_words(std::string_view text, bool remove_quotes);

}  // namespace syntax

#endif

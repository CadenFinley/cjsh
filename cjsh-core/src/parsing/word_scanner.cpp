/*
  word_scanner.cpp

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

#include "word_scanner.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "grammar_rules.h"
#include "syntax_parser.h"
#include "syntax_tree.h"

namespace syntax {

WordScan scan_words(std::string_view text, const GrammarRules& rules) {
    return Parser::scan(text, rules);
}

WordScan scan_words(std::string_view text) {
    return scan_words(text, current_grammar_rules());
}

std::vector<Region> scan_here_document(std::string_view body, const GrammarRules& rules) {
    return Parser::scan_here_document(body, rules);
}

QuoteMap::QuoteMap(std::string_view text, const GrammarRules& rules)
    : scan_(scan_words(text, rules)) {
    paint(text);
}

QuoteMap::QuoteMap(std::string_view text) : QuoteMap(text, current_grammar_rules()) {
}

// The regions come outer first, so an inner region paints over its parent.
void QuoteMap::paint(std::string_view text) {
    bytes_.assign(text.size() + 1, Byte{});
    if (scan_.regions.empty()) {
        return;
    }
    const size_t limit = bytes_.size();
    const auto fill = [&](size_t begin, size_t end, Quote quote) {
        const size_t stop = std::min(end, limit);
        for (size_t i = begin; i < stop; ++i) {
            bytes_[i].set_quote(quote);
        }
    };
    const auto set_mark = [&](size_t i) {
        if (i < limit) {
            bytes_[i].set_mark();
        }
    };
    for (const Region& region : scan_.regions) {
        const size_t begin = region.span.begin;
        // An unclosed region also covers the entry for the end of the text.
        const size_t end = region.closed ? region.span.end : limit;
        switch (region.kind) {
            case RegionKind::Escape:
                set_mark(begin);
                if (begin + 1 < limit) {
                    bytes_[begin + 1].set_escaped();
                }
                break;
            case RegionKind::SingleQuoted:
            case RegionKind::DollarSingleQuoted:
            case RegionKind::DoubleQuoted:
            case RegionKind::Backquote: {
                // A backquote body is shell syntax, as the body of $( ).
                const Quote quote = region.kind == RegionKind::SingleQuoted ? Quote::Single
                                    : region.kind == RegionKind::DollarSingleQuoted
                                        ? Quote::DollarSingle
                                    : region.kind == RegionKind::DoubleQuoted ? Quote::Double
                                                                              : Quote::None;
                const size_t opener = region.kind == RegionKind::DollarSingleQuoted ? 2 : 1;
                for (size_t i = begin; i < begin + opener; ++i) {
                    set_mark(i);
                }
                fill(begin + opener, region.closed ? end - 1 : end, quote);
                if (region.closed) {
                    set_mark(end - 1);
                }
                break;
            }
            case RegionKind::CommandSubstitution:
            case RegionKind::ProcessSubstitution: {
                // The body is shell syntax, also inside double quotes.
                const size_t body = text.find('(', begin);
                fill(body == std::string_view::npos ? limit : body + 1,
                     region.closed ? end - 1 : end, Quote::None);
                break;
            }
            case RegionKind::Comment:
                fill(begin, end, Quote::Comment);
                break;
            case RegionKind::HereDocumentBody:
                // Before the newline of the command line, no body has started yet.
                if (region.closed || begin < text.size() ||
                    (!text.empty() && text.back() == '\n')) {
                    fill(begin, end, Quote::HereDocument);
                }
                break;
            default:
                break;
        }
    }
}

std::vector<std::string> split_words(std::string_view text, bool remove_quotes) {
    if (!remove_quotes) {
        const WordScan scanned = scan_words(text);
        std::vector<std::string> words;
        words.reserve(std::min<size_t>(scanned.tokens.size(), 16));
        size_t previous_end = std::string_view::npos;
        for (const ScanToken& token : scanned.tokens) {
            if (token.kind == ScanTokenKind::Newline) {
                previous_end = std::string_view::npos;
                continue;
            }
            if (token.span.begin != previous_end) {
                words.emplace_back();
            }
            words.back().append(text.data() + token.span.begin, token.span.end - token.span.begin);
            previous_end = token.span.end;
        }
        return words;
    }

    const QuoteMap map(text);
    const auto& tokens = map.scan().tokens;
    const bool has_regions = !map.scan().regions.empty();
    std::vector<std::string> words;
    // Adjacent tokens can share a word. Limit excess capacity for long inputs.
    words.reserve(std::min<size_t>(tokens.size(), 16));
    size_t previous_end = std::string_view::npos;
    for (const ScanToken& token : tokens) {
        if (token.kind == ScanTokenKind::Newline) {
            previous_end = std::string_view::npos;
            continue;
        }
        // Tokens with no blank between them are one word.
        if (token.span.begin != previous_end) {
            words.emplace_back();
        }
        std::string& current = words.back();
        if (!has_regions) {
            current.append(text.data() + token.span.begin, token.span.end - token.span.begin);
        } else {
            size_t run_begin = token.span.begin;
            for (size_t i = token.span.begin; i < token.span.end; ++i) {
                if (map.mark(i)) {
                    if (i > run_begin) {
                        current.append(text.data() + run_begin, i - run_begin);
                    }
                    run_begin = i + 1;
                }
            }
            if (token.span.end > run_begin) {
                current.append(text.data() + run_begin, token.span.end - run_begin);
            }
        }
        previous_end = token.span.end;
    }
    return words;
}

}  // namespace syntax

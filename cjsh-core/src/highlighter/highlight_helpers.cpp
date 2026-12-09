/*
  highlight_helpers.cpp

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

#include "highlight_helpers.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "isocline.h"
#include "syntax_tree.h"
#include "token_classifier.h"
#include "word_scanner.h"

namespace highlight_helpers {

namespace {

void highlight_assignment_value(ic_highlight_env_t* henv, const syntax::QuoteMap& quotes,
                                size_t absolute_start, const std::string& value) {
    if (value.empty()) {
        return;
    }

    ic_highlight(henv, static_cast<long>(absolute_start), static_cast<long>(value.length()),
                 "cjsh-assignment-value");

    char quote_type = 0;
    if (token_classifier::is_quoted_string(value, quote_type)) {
        ic_highlight(henv, static_cast<long>(absolute_start), static_cast<long>(value.length()),
                     "cjsh-string");
        return;
    }

    if (token_classifier::is_numeric_literal(value)) {
        ic_highlight(henv, static_cast<long>(absolute_start), static_cast<long>(value.length()),
                     "cjsh-number");
        return;
    }

    if (value[0] == '$') {
        ic_highlight(henv, static_cast<long>(absolute_start), static_cast<long>(value.length()),
                     "cjsh-variable");
        highlight_quotes_and_variables(henv, quotes, absolute_start, value.length());
        return;
    }

    if (value.find('$') != std::string::npos || value.find('`') != std::string::npos) {
        highlight_quotes_and_variables(henv, quotes, absolute_start, value.length());
    }
}

}  // namespace

static size_t parse_history_modifier(const char* input, size_t pos, size_t len) {
    if (pos >= len) {
        return pos;
    }

    if (input[pos] == 'h' || input[pos] == 't' || input[pos] == 'r' || input[pos] == 'e' ||
        input[pos] == 'p' || input[pos] == 'q' || input[pos] == 'x' || input[pos] == 'u' ||
        input[pos] == 'l') {
        return pos + 1;
    }

    if (input[pos] == 's' || (input[pos] == 'g' && pos + 1 < len && input[pos + 1] == 's')) {
        if (input[pos] == 'g') {
            pos++;
        }
        if (pos < len && input[pos] == 's') {
            pos++;
        }
        if (pos < len && (input[pos] == '/' || input[pos] == ':' || input[pos] == ';')) {
            char delim = input[pos];
            pos++;
            int delim_count = 1;
            while (pos < len && delim_count < 3) {
                if (input[pos] == delim) {
                    delim_count++;
                }
                pos++;
            }
        }
    }

    return pos;
}

static size_t parse_history_modifiers(const char* input, size_t start, size_t len) {
    size_t pos = start;

    if (pos < len && input[pos] == ':') {
        pos++;
        size_t designator_start = pos;
        while (pos < len && (std::isdigit(input[pos]) || input[pos] == '-' || input[pos] == '^' ||
                             input[pos] == '$' || input[pos] == '*')) {
            pos++;
        }
        bool has_designator = pos > designator_start;

        if (pos < len && input[pos] == ':') {
            pos++;
            pos = parse_history_modifier(input, pos, len);
        } else if (!has_designator) {
            pos = parse_history_modifier(input, pos, len);
        }
    }

    return pos;
}

void highlight_variable_assignment(ic_highlight_env_t* henv, const syntax::QuoteMap& quotes,
                                   size_t absolute_start, const std::string& token,
                                   size_t& next_region) {
    if (!token.empty() && token[0] == '$') {
        highlight_quotes_and_variables(henv, quotes, absolute_start, token.length(), &next_region);
        return;
    }
    size_t eq_pos = token.find('=');
    if (eq_pos == std::string::npos) {
        highlight_quotes_and_variables(henv, quotes, absolute_start, token.length(), &next_region);
        return;
    }

    if (eq_pos == 0) {
        ic_highlight(henv, static_cast<long>(absolute_start), static_cast<long>(token.length()),
                     "cjsh-variable");
        return;
    }

    ic_highlight(henv, static_cast<long>(absolute_start), static_cast<long>(eq_pos),
                 "cjsh-variable");
    ic_highlight(henv, static_cast<long>(absolute_start + eq_pos), 1L, "cjsh-operator");

    if (eq_pos + 1 >= token.length()) {
        return;
    }

    std::string value = token.substr(eq_pos + 1);
    highlight_assignment_value(henv, quotes, absolute_start + eq_pos + 1, value);
}

// Highlight the closed quotes, substitutions, and parameters that the lexer found in
// [start, start + length). A region inside a highlighted region keeps the outer style.
void highlight_quotes_and_variables(ic_highlight_env_t* henv, const syntax::QuoteMap& quotes,
                                    size_t start, size_t length, size_t* next_region) {
    using syntax::RegionKind;
    const size_t end = start + length;
    size_t covered = 0;
    // The regions are ordered by begin, so start at the first one in the range.
    const auto& regions = quotes.scan().regions;
    auto it = regions.begin();
    if (next_region != nullptr && *next_region < regions.size() &&
        regions[*next_region].span.begin == start) {
        it += static_cast<std::ptrdiff_t>(*next_region);
    } else {
        it = std::lower_bound(
            it, regions.end(), start,
            [](const syntax::Region& region, size_t offset) { return region.span.begin < offset; });
    }
    for (; it != regions.end() && it->span.begin < end; ++it) {
        const syntax::Region& region = *it;
        const syntax::Span span = region.span;
        if (span.begin < start || span.end > end || span.begin < covered || !region.closed) {
            continue;
        }
        const char* style = nullptr;
        switch (region.kind) {
            case RegionKind::SingleQuoted:
            case RegionKind::DollarSingleQuoted:
            case RegionKind::DoubleQuoted:
                style = "cjsh-string";
                break;
            case RegionKind::CommandSubstitution:
            case RegionKind::Backquote:
                style = "cjsh-command-substitution";
                break;
            case RegionKind::Arithmetic:
                style = "cjsh-arithmetic";
                break;
            case RegionKind::Parameter:
                style = "cjsh-variable";
                break;
            default:
                continue;
        }
        ic_highlight(henv, static_cast<long>(span.begin), static_cast<long>(span.end - span.begin),
                     style);
        covered = span.end;
    }
    if (next_region != nullptr) {
        *next_region = static_cast<size_t>(it - regions.begin());
    }
}

void highlight_compound_redirections(ic_highlight_env_t* henv, const char* input,
                                     const syntax::QuoteMap& quotes, size_t start, size_t length) {
    if (std::string_view(input + start, length).find('&') == std::string_view::npos) {
        return;
    }
    const size_t end = start + length;
    for (size_t i = start; i < end; ++i) {
        char c = input[i];
        if (!quotes.plain(i)) {
            continue;
        }

        if (std::isdigit(static_cast<unsigned char>(c)) == 0) {
            continue;
        }

        size_t fd_start = i;
        size_t fd_end = i;
        while (fd_end < end && (std::isdigit(static_cast<unsigned char>(input[fd_end])) != 0)) {
            fd_end++;
        }

        if (fd_end >= end) {
            i = fd_end - 1;
            continue;
        }

        char op = input[fd_end];
        if (op != '>' && op != '<') {
            i = fd_end - 1;
            continue;
        }

        size_t pos = fd_end + 1;
        if (pos >= end || input[pos] != '&') {
            i = fd_end - 1;
            continue;
        }

        pos++;
        if (pos >= end) {
            i = fd_end - 1;
            continue;
        }

        if (input[pos] == '-') {
            pos++;
        } else {
            if (std::isdigit(static_cast<unsigned char>(input[pos])) == 0) {
                i = fd_end - 1;
                continue;
            }
            while (pos < end && (std::isdigit(static_cast<unsigned char>(input[pos])) != 0)) {
                pos++;
            }
        }

        size_t highlight_len = pos - fd_start;
        if (highlight_len > 0) {
            ic_highlight(henv, static_cast<long>(fd_start), static_cast<long>(highlight_len),
                         "cjsh-operator");
            i = pos - 1;
        }
    }
}

std::vector<HeredocRange> find_heredoc_ranges(const syntax::QuoteMap& quotes) {
    std::vector<HeredocRange> ranges;
    for (const syntax::Region& region : quotes.scan().regions) {
        const bool delimiter = region.kind == syntax::RegionKind::HereDocumentDelimiter;
        if ((delimiter || region.kind == syntax::RegionKind::HereDocumentBody) &&
            region.span.end > region.span.begin) {
            ranges.push_back({region.span.begin, region.span.end, delimiter});
        }
    }
    return ranges;
}

void highlight_history_expansions(ic_highlight_env_t* henv, const char* input,
                                  const syntax::QuoteMap& quotes, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        char c = input[i];
        if (!quotes.plain(i)) {
            continue;
        }

        if (c == '^' && i == 0) {
            size_t end = i + 1;
            int caret_count = 1;
            while (end < len) {
                if (input[end] == '^') {
                    caret_count++;
                    if (caret_count >= 2) {
                        size_t highlight_len = end - i + 1;
                        if (caret_count == 3 || end == len - 1) {
                            ic_highlight(henv, static_cast<long>(i),
                                         static_cast<long>(highlight_len),
                                         "cjsh-history-expansion");
                            i = end;
                            break;
                        }
                    }
                }
                end++;
            }
            continue;
        }

        if (c == '!') {
            bool at_word_boundary =
                (i == 0) || std::isspace(static_cast<unsigned char>(input[i - 1])) ||
                input[i - 1] == ';' || input[i - 1] == '|' || input[i - 1] == '&' ||
                input[i - 1] == '(' || input[i - 1] == ')';

            if (!at_word_boundary) {
                continue;
            }

            size_t start = i;
            size_t end = i + 1;

            if (end >= len) {
                continue;
            }

            auto highlight_range = [&](size_t highlight_end) {
                ic_highlight(henv, static_cast<long>(start),
                             static_cast<long>(highlight_end - start), "cjsh-history-expansion");
                i = highlight_end - 1;
            };

            auto highlight_with_modifiers = [&](size_t highlight_end) {
                highlight_range(parse_history_modifiers(input, highlight_end, len));
            };

            char next = input[end];

            if (next == '!') {
                highlight_with_modifiers(end + 1);
                continue;
            }

            if (next == '#') {
                highlight_range(end + 1);
                continue;
            }

            if (next == '?') {
                ++end;
                while (end < len && input[end] != '?' &&
                       std::isspace(static_cast<unsigned char>(input[end])) == 0) {
                    ++end;
                }
                if (end < len && input[end] == '?') {
                    ++end;
                }
                highlight_range(end);
                continue;
            }

            if (next == '$' || next == '^' || next == '*') {
                highlight_with_modifiers(end + 1);
                continue;
            }

            if (std::isdigit(static_cast<unsigned char>(next)) || next == '-') {
                ++end;
                while (end < len && std::isdigit(static_cast<unsigned char>(input[end]))) {
                    ++end;
                }
                highlight_with_modifiers(end);
                continue;
            }

            if (std::isalpha(static_cast<unsigned char>(next)) || next == '_') {
                ++end;
                while (end < len && (std::isalnum(static_cast<unsigned char>(input[end])) ||
                                     input[end] == '_' || input[end] == '-' || input[end] == '.')) {
                    ++end;
                }
                highlight_with_modifiers(end);
                continue;
            }
        }
    }
}

}  // namespace highlight_helpers

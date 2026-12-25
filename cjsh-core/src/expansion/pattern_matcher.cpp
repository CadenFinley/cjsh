/*
  pattern_matcher.cpp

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

#include "pattern_matcher.h"

#include <fnmatch.h>
#include <langinfo.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "shell.h"
#include "shell_env.h"

namespace {

enum class PatternNodeKind : std::uint8_t {
    Literal,
    AnyCharacter,
    AnyString,
    CharacterClass,
    ExtendedGroup
};

struct PatternNode {
    PatternNodeKind kind = PatternNodeKind::Literal;
    char value = '\0';
    bool has_class_bitmap = false;
    bool has_class_range = false;
    std::array<std::uint64_t, 2> ascii_bitmap{};
    std::string character_class;
    std::vector<std::vector<PatternNode>> alternatives;
};

bool try_build_ascii_class_bitmap(const std::string& pattern, std::array<std::uint64_t, 2>& bitmap,
                                  bool& has_range) {
    has_range = false;
    if (pattern.size() < 3 || pattern.front() != '[' || pattern.back() != ']') {
        return false;
    }
    static const bool kCaretNegates = (fnmatch("[^a]", "b", 0) == 0);
    size_t i = 1;
    const size_t end = pattern.size() - 1;
    bool negated = false;
    if (pattern[i] == '!' || (pattern[i] == '^' && kCaretNegates)) {
        negated = true;
        ++i;
    }
    if (i >= end) {
        return false;
    }
    bitmap = {};
    auto set_bit = [&](unsigned char ch) { bitmap[ch >> 6U] |= (std::uint64_t{1} << (ch & 63U)); };
    bool after_range = false;
    while (i < end) {
        const unsigned char c = static_cast<unsigned char>(pattern[i]);
        if (c == 0 || c >= 128 || c == '\\') {
            return false;
        }
        if (c == '[' && i + 1 < end &&
            (pattern[i + 1] == ':' || pattern[i + 1] == '.' || pattern[i + 1] == '=')) {
            return false;
        }
        if (after_range && c == '-') {
            return false;
        }
        if (i + 2 < end && pattern[i + 1] == '-') {
            const unsigned char hi = static_cast<unsigned char>(pattern[i + 2]);
            if (hi == 0 || hi >= 128 || hi == '\\' || hi == '-' || c > hi) {
                return false;
            }
            if (hi == '[' && i + 3 < end &&
                (pattern[i + 3] == ':' || pattern[i + 3] == '.' || pattern[i + 3] == '=')) {
                return false;
            }
            for (unsigned int ch = c; ch <= hi; ++ch) {
                set_bit(static_cast<unsigned char>(ch));
            }
            has_range = true;
            i += 3;
            after_range = true;
            continue;
        }
        set_bit(c);
        ++i;
        after_range = false;
    }
    if (negated) {
        bitmap[0] = (~bitmap[0]) & ~std::uint64_t{1};
        bitmap[1] = ~bitmap[1];
    }
    return true;
}

void append_unique(std::vector<size_t>& values, size_t value) {
    if (std::find(values.begin(), values.end(), value) == values.end()) {
        values.push_back(value);
    }
}

class GlobPatternParser {
   public:
    explicit GlobPatternParser(const std::string& pattern, bool top_level_alternatives)
        : pattern_(pattern),
          top_level_alternatives_(top_level_alternatives),
          unclosed_groups_(pattern.size(), false) {
    }

    std::vector<std::vector<PatternNode>> parse() {
        return parse_alternatives(false);
    }

   private:
    const std::string& pattern_;
    bool top_level_alternatives_ = false;
    size_t position_ = 0;
    // A group that has no closing ')' stays unclosed, so the parser does not parse it again.
    std::vector<bool> unclosed_groups_;

    static bool is_extglob_operator(char ch) {
        return ch == '?' || ch == '*' || ch == '+' || ch == '@' || ch == '!';
    }

    std::vector<std::vector<PatternNode>> parse_alternatives(bool stop_at_close) {
        std::vector<std::vector<PatternNode>> alternatives;
        alternatives.emplace_back();

        while (position_ < pattern_.size()) {
            char ch = pattern_[position_];
            if ((ch == '|' && (stop_at_close || top_level_alternatives_)) ||
                (stop_at_close && ch == ')')) {
                if (ch == '|') {
                    ++position_;
                    alternatives.emplace_back();
                    continue;
                }
                break;
            }

            PatternNode node;
            if (ch == '\\' && position_ + 1 < pattern_.size()) {
                node.kind = PatternNodeKind::Literal;
                node.value = pattern_[position_ + 1];
                position_ += 2;
            } else if (config::extglob_enabled && is_extglob_operator(ch) &&
                       position_ + 1 < pattern_.size() && pattern_[position_ + 1] == '(' &&
                       !unclosed_groups_[position_]) {
                const size_t group_start = position_;
                node.kind = PatternNodeKind::ExtendedGroup;
                node.value = ch;
                position_ += 2;
                node.alternatives = parse_alternatives(true);
                if (position_ < pattern_.size() && pattern_[position_] == ')') {
                    ++position_;
                } else {
                    unclosed_groups_[group_start] = true;
                    node.kind = PatternNodeKind::Literal;
                    node.value = ch;
                    node.alternatives.clear();
                    position_ = group_start + 1;
                }
            } else if (ch == '*') {
                node.kind = PatternNodeKind::AnyString;
                ++position_;
            } else if (ch == '?') {
                node.kind = PatternNodeKind::AnyCharacter;
                ++position_;
            } else if (ch == '[') {
                size_t close = position_ + 1;
                if (close < pattern_.size() && (pattern_[close] == '!' || pattern_[close] == '^')) {
                    ++close;
                }
                if (close < pattern_.size() && pattern_[close] == ']') {
                    ++close;
                }
                for (; close < pattern_.size(); ++close) {
                    if (pattern_[close] == '[' && close + 1 < pattern_.size() &&
                        (pattern_[close + 1] == ':' || pattern_[close + 1] == '.' ||
                         pattern_[close + 1] == '=')) {
                        const char marker = pattern_[close + 1];
                        size_t nested_close = pattern_.find(std::string{marker, ']'}, close + 2);
                        if (nested_close == std::string::npos) {
                            close = pattern_.size();
                            break;
                        }
                        close = nested_close + 1;
                        continue;
                    }
                    if (pattern_[close] == ']') {
                        break;
                    }
                }
                if (close >= pattern_.size()) {
                    close = std::string::npos;
                }
                if (close != std::string::npos) {
                    node.kind = PatternNodeKind::CharacterClass;
                    node.character_class = pattern_.substr(position_, close - position_ + 1);
                    node.has_class_bitmap = try_build_ascii_class_bitmap(
                        node.character_class, node.ascii_bitmap, node.has_class_range);
                    position_ = close + 1;
                } else {
                    node.kind = PatternNodeKind::Literal;
                    node.value = ch;
                    ++position_;
                }
            } else {
                node.kind = PatternNodeKind::Literal;
                node.value = ch;
                ++position_;
            }
            alternatives.back().push_back(std::move(node));
        }

        return alternatives;
    }
};

bool character_class_matches(char character, const PatternNode& node) {
    const unsigned char uc = static_cast<unsigned char>(character);
    if (node.has_class_bitmap && uc < 128) {
        return (node.ascii_bitmap[uc >> 6U] & (std::uint64_t{1} << (uc & 63U))) != 0;
    }
    const std::string& pattern = node.character_class;
    if (pattern.size() < 3 || pattern.front() != '[' || pattern.back() != ']') {
        return false;
    }
    const char candidate[2] = {character, '\0'};
    return fnmatch(pattern.c_str(), candidate, 0) == 0;
}

bool matches_simple_sequence(const std::vector<PatternNode>& sequence, const std::string& text,
                             bool has_any_string) {
    if (sequence.size() != text.size() && !has_any_string) {
        return false;
    }
    size_t node_index = 0;
    size_t text_index = 0;
    size_t star_index = sequence.size();
    size_t star_text_index = 0;

    // Ordinary globs need only a full match, not every possible endpoint. On a
    // mismatch, extend the most recent star by one byte and retry its suffix.
    while (text_index < text.size()) {
        if (node_index < sequence.size()) {
            const auto& node = sequence[node_index];
            if (node.kind == PatternNodeKind::AnyString) {
                star_index = node_index++;
                star_text_index = text_index;
                continue;
            }
            if ((node.kind == PatternNodeKind::Literal && node.value == text[text_index]) ||
                node.kind == PatternNodeKind::AnyCharacter ||
                (node.kind == PatternNodeKind::CharacterClass &&
                 character_class_matches(text[text_index], node))) {
                ++node_index;
                ++text_index;
                continue;
            }
        }
        if (star_index == sequence.size()) {
            return false;
        }
        node_index = star_index + 1;
        text_index = ++star_text_index;
    }
    while (node_index < sequence.size() &&
           sequence[node_index].kind == PatternNodeKind::AnyString) {
        ++node_index;
    }
    return node_index == sequence.size();
}

std::vector<size_t> match_sequence(const std::vector<PatternNode>& sequence, size_t node_index,
                                   const std::string& text, size_t text_index);

std::vector<size_t> match_alternatives(const std::vector<std::vector<PatternNode>>& alternatives,
                                       const std::string& text, size_t text_index) {
    if (alternatives.size() == 1) {
        return match_sequence(alternatives.front(), 0, text, text_index);
    }
    std::vector<size_t> endpoints;
    std::vector<bool> seen(text.size() + 1, false);
    for (const auto& alternative : alternatives) {
        for (size_t endpoint : match_sequence(alternative, 0, text, text_index)) {
            if (!seen[endpoint]) {
                seen[endpoint] = true;
                endpoints.push_back(endpoint);
            }
        }
    }
    return endpoints;
}

std::vector<size_t> repeat_group(const PatternNode& node, const std::string& text,
                                 const std::vector<size_t>& initial) {
    std::vector<size_t> endpoints = initial;
    std::vector<bool> seen(text.size() + 1, false);
    for (size_t endpoint : endpoints) {
        seen[endpoint] = true;
    }
    // Visit each reachable offset once, including for overlapping or empty alternatives.
    // This worklist grows while matching, so iterators would be invalidated.
    // NOLINTNEXTLINE(modernize-loop-convert)
    for (size_t cursor = 0; cursor < endpoints.size(); ++cursor) {
        size_t begin = endpoints[cursor];
        for (size_t endpoint : match_alternatives(node.alternatives, text, begin)) {
            if (!seen[endpoint]) {
                seen[endpoint] = true;
                endpoints.push_back(endpoint);
            }
        }
    }
    return endpoints;
}

std::vector<size_t> match_node(const PatternNode& node, const std::string& text,
                               size_t text_index) {
    switch (node.kind) {
        case PatternNodeKind::Literal:
            return text_index < text.size() && text[text_index] == node.value
                       ? std::vector<size_t>{text_index + 1}
                       : std::vector<size_t>{};
        case PatternNodeKind::AnyCharacter:
            return text_index < text.size() ? std::vector<size_t>{text_index + 1}
                                            : std::vector<size_t>{};
        case PatternNodeKind::AnyString: {
            std::vector<size_t> endpoints;
            endpoints.reserve(text.size() - text_index + 1);
            for (size_t endpoint = text_index; endpoint <= text.size(); ++endpoint) {
                endpoints.push_back(endpoint);
            }
            return endpoints;
        }
        case PatternNodeKind::CharacterClass:
            return text_index < text.size() && character_class_matches(text[text_index], node)
                       ? std::vector<size_t>{text_index + 1}
                       : std::vector<size_t>{};
        case PatternNodeKind::ExtendedGroup:
            break;
    }

    std::vector<size_t> direct = match_alternatives(node.alternatives, text, text_index);
    if (node.value == '@') {
        return direct;
    }
    if (node.value == '?') {
        append_unique(direct, text_index);
        return direct;
    }
    if (node.value == '*') {
        return repeat_group(node, text, {text_index});
    }
    if (node.value == '+') {
        return repeat_group(node, text, direct);
    }
    if (node.value == '!') {
        std::vector<bool> excluded(text.size() + 1, false);
        for (size_t endpoint : direct) {
            excluded[endpoint] = true;
        }
        std::vector<size_t> endpoints;
        for (size_t endpoint = text_index; endpoint <= text.size(); ++endpoint) {
            if (!excluded[endpoint]) {
                endpoints.push_back(endpoint);
            }
        }
        return endpoints;
    }
    return {};
}

std::vector<size_t> match_sequence(const std::vector<PatternNode>& sequence, size_t node_index,
                                   const std::string& text, size_t text_index) {
    // All paths reaching the same offset at a node have the same remaining work.
    // Advance a unique frontier instead of recursively exploring every star split.
    // Memory is bounded by input length; recursion is only needed for nested groups.
    std::vector<size_t> positions{text_index};
    std::vector<size_t> next;
    std::vector<bool> seen;
    for (; node_index < sequence.size() && !positions.empty(); ++node_index) {
        const auto& node = sequence[node_index];
        if (node.kind == PatternNodeKind::AnyString) {
            const size_t begin = *std::min_element(positions.begin(), positions.end());
            positions.clear();
            for (size_t pos = begin; pos <= text.size(); ++pos) {
                positions.push_back(pos);
            }
            continue;
        }
        if (node.kind == PatternNodeKind::ExtendedGroup && positions.size() == 1) {
            positions = match_node(node, text, positions.front());
            continue;
        }
        next.clear();
        if (node.kind == PatternNodeKind::ExtendedGroup) {
            seen.assign(text.size() + 1, false);
            for (size_t pos : positions) {
                for (size_t endpoint : match_node(node, text, pos)) {
                    if (!seen[endpoint]) {
                        seen[endpoint] = true;
                        next.push_back(endpoint);
                    }
                }
            }
        } else {
            // Literal, '?' and character-class transitions are one-to-one, so
            // unique input offsets remain unique without a membership table.
            for (size_t pos : positions) {
                if (pos < text.size() &&
                    (node.kind == PatternNodeKind::AnyCharacter ||
                     (node.kind == PatternNodeKind::Literal && node.value == text[pos]) ||
                     (node.kind == PatternNodeKind::CharacterClass &&
                      character_class_matches(text[pos], node)))) {
                    next.push_back(pos + 1);
                }
            }
        }
        positions.swap(next);
    }
    return positions;
}

enum class SimplePatternKind : std::uint8_t {
    General,
    MatchAny,
    ExactLiteral,
    Prefix,
    Suffix,
};

struct CompiledAlternative {
    std::vector<PatternNode> nodes;
    std::string locale_pattern;
    std::string simple_literal;
    SimplePatternKind simple_kind = SimplePatternKind::General;
    bool has_extended_group = false;
    bool has_character_class = false;
    bool has_locale_sensitive_class = false;
    bool has_non_ascii_bitmap_class = false;
    bool has_any_string = false;
};

struct CompiledPattern {
    std::string pattern;
    bool extglob_enabled = false;
    bool top_level_alternatives = false;
    bool supported_singlebyte = false;
    bool supported_multibyte = false;
    std::vector<CompiledAlternative> alternatives;
};

bool is_supported_endpoint_sequence(const std::vector<PatternNode>& sequence, bool multibyte) {
    for (const auto& node : sequence) {
        if (multibyte &&
            (node.kind == PatternNodeKind::CharacterClass ||
             node.kind == PatternNodeKind::ExtendedGroup ||
             (node.kind == PatternNodeKind::Literal &&
              (node.value == '\0' || static_cast<unsigned char>(node.value) >= 128)))) {
            return false;
        }
        if (node.kind != PatternNodeKind::ExtendedGroup) {
            continue;
        }
        if (node.value != '@' && node.value != '?') {
            return false;
        }
        for (const auto& alternative : node.alternatives) {
            if (!is_supported_endpoint_sequence(alternative, multibyte)) {
                return false;
            }
        }
    }
    return true;
}

CompiledAlternative compile_alternative(std::vector<PatternNode> nodes) {
    CompiledAlternative alt;
    alt.nodes = std::move(nodes);
    bool all_literals = true;
    for (const auto& node : alt.nodes) {
        switch (node.kind) {
            case PatternNodeKind::Literal:
                break;
            case PatternNodeKind::AnyString:
                alt.has_any_string = true;
                all_literals = false;
                break;
            case PatternNodeKind::AnyCharacter:
                all_literals = false;
                break;
            case PatternNodeKind::CharacterClass:
                alt.has_character_class = true;
                if (!node.has_class_bitmap) {
                    alt.has_non_ascii_bitmap_class = true;
                }
                if (!node.has_class_bitmap || node.has_class_range) {
                    alt.has_locale_sensitive_class = true;
                }
                all_literals = false;
                break;
            case PatternNodeKind::ExtendedGroup:
                alt.has_extended_group = true;
                all_literals = false;
                break;
        }
    }
    if (!alt.has_extended_group) {
        if (alt.nodes.size() == 1 && alt.nodes[0].kind == PatternNodeKind::AnyString) {
            alt.simple_kind = SimplePatternKind::MatchAny;
        } else if (all_literals) {
            alt.simple_kind = SimplePatternKind::ExactLiteral;
            alt.simple_literal.reserve(alt.nodes.size());
            for (const auto& node : alt.nodes) {
                alt.simple_literal.push_back(node.value);
            }
        } else if (!alt.has_character_class && alt.has_any_string && alt.nodes.size() >= 2) {
            const bool leading_star = alt.nodes.front().kind == PatternNodeKind::AnyString;
            const bool trailing_star = alt.nodes.back().kind == PatternNodeKind::AnyString;
            if (leading_star && !trailing_star &&
                std::all_of(alt.nodes.begin() + 1, alt.nodes.end(), [](const PatternNode& n) {
                    return n.kind == PatternNodeKind::Literal;
                })) {
                alt.simple_kind = SimplePatternKind::Suffix;
                alt.simple_literal.reserve(alt.nodes.size() - 1);
                for (size_t i = 1; i < alt.nodes.size(); ++i) {
                    alt.simple_literal.push_back(alt.nodes[i].value);
                }
            } else if (trailing_star && !leading_star &&
                       std::all_of(alt.nodes.begin(), alt.nodes.end() - 1,
                                   [](const PatternNode& n) {
                                       return n.kind == PatternNodeKind::Literal;
                                   })) {
                alt.simple_kind = SimplePatternKind::Prefix;
                alt.simple_literal.reserve(alt.nodes.size() - 1);
                for (size_t i = 0; i + 1 < alt.nodes.size(); ++i) {
                    alt.simple_literal.push_back(alt.nodes[i].value);
                }
            }
        }
        alt.locale_pattern.reserve(alt.nodes.size() + 4);
        for (const auto& node : alt.nodes) {
            switch (node.kind) {
                case PatternNodeKind::Literal:
                    if (node.value == '\\' || node.value == '*' || node.value == '?' ||
                        node.value == '[') {
                        alt.locale_pattern.push_back('\\');
                    }
                    alt.locale_pattern.push_back(node.value);
                    break;
                case PatternNodeKind::AnyCharacter:
                    alt.locale_pattern.push_back('?');
                    break;
                case PatternNodeKind::AnyString:
                    alt.locale_pattern.push_back('*');
                    break;
                case PatternNodeKind::CharacterClass:
                    alt.locale_pattern += node.character_class;
                    break;
                case PatternNodeKind::ExtendedGroup:
                    break;
            }
        }
    }
    return alt;
}

const CompiledPattern& compiled_pattern_for(const std::string& pattern,
                                            bool top_level_alternatives) {
    auto sanitize_quotes = [](const std::string& raw_pattern) {
        if (raw_pattern.find_first_of("'\"") == std::string::npos) {
            return raw_pattern;
        }
        std::string cleaned;
        cleaned.reserve(raw_pattern.size());
        char quote = '\0';

        for (size_t i = 0; i < raw_pattern.size(); ++i) {
            char ch = raw_pattern[i];

            if (ch == '\\' && quote != '\'' && i + 1 < raw_pattern.size()) {
                cleaned += ch;
                cleaned += raw_pattern[i + 1];
                ++i;
                continue;
            }

            if (ch == '\'' || ch == '"') {
                if (quote == '\0') {
                    quote = ch;
                } else if (quote == ch) {
                    quote = '\0';
                } else {
                    cleaned += ch;
                }
                continue;
            }

            if (quote != '\0' && (ch == '*' || ch == '?' || ch == '[' || ch == '|' || ch == '\\')) {
                cleaned += '\\';
            }
            cleaned += ch;
        }

        return cleaned;
    };

    // Case arms and repeated expansions reuse a small working set of patterns.
    // Keep a 64-entry direct-mapped cache per thread with all parse options in the key.
    constexpr size_t kCacheSize = 64;
    thread_local std::array<std::optional<CompiledPattern>, kCacheSize> cache;
    const size_t len = pattern.size();
    size_t h = len * 131U + static_cast<size_t>(config::extglob_enabled) * 17U +
               static_cast<size_t>(top_level_alternatives) * 31U;
    if (len > 0) {
        const char* const d = pattern.data();
        h = h * 31U + static_cast<unsigned char>(d[0]);
        h = h * 31U + static_cast<unsigned char>(d[len - 1]);
        h = h * 31U + static_cast<unsigned char>(d[len >> 1U]);
        if (len > 3) {
            h = h * 31U + static_cast<unsigned char>(d[len >> 2U]);
            h = h * 31U + static_cast<unsigned char>(d[len - 2]);
        }
    }
    auto& slot = cache[h & (kCacheSize - 1)];
    if (!slot || slot->pattern != pattern || slot->extglob_enabled != config::extglob_enabled ||
        slot->top_level_alternatives != top_level_alternatives) {
        const std::string sanitized_pattern = sanitize_quotes(pattern);
        GlobPatternParser parser(sanitized_pattern, top_level_alternatives);
        auto parsed = parser.parse();
        CompiledPattern compiled;
        compiled.pattern = pattern;
        compiled.extglob_enabled = config::extglob_enabled;
        compiled.top_level_alternatives = top_level_alternatives;
        compiled.supported_singlebyte = true;
        compiled.supported_multibyte = true;
        compiled.alternatives.reserve(parsed.size());
        for (auto& seq : parsed) {
            if (compiled.supported_singlebyte && !is_supported_endpoint_sequence(seq, false)) {
                compiled.supported_singlebyte = false;
            }
            if (compiled.supported_multibyte && !is_supported_endpoint_sequence(seq, true)) {
                compiled.supported_multibyte = false;
            }
            compiled.alternatives.push_back(compile_alternative(std::move(seq)));
        }
        slot = std::move(compiled);
    }
    return *slot;
}

}  // namespace

bool PatternMatcher::can_match_substitution(const std::string& pattern) {
    if (pattern.find("[!]") == std::string::npos && pattern.find("[^]") == std::string::npos) {
        return true;
    }
    // Bash counts the first ] after negation as the class end when it computes a fixed width.
    // The matcher consumes the full class, so a fixed-width substitution cannot match it.
    const auto& compiled = compiled_pattern_for(pattern, false);
    for (const auto& alt : compiled.alternatives) {
        bool width_mismatch = false;
        for (const auto& node : alt.nodes) {
            if (node.kind == PatternNodeKind::AnyString ||
                node.kind == PatternNodeKind::ExtendedGroup) {
                return true;
            }
            if (node.kind == PatternNodeKind::CharacterClass &&
                (node.character_class.compare(0, 3, "[!]") == 0 ||
                 node.character_class.compare(0, 3, "[^]") == 0)) {
                width_mismatch = true;
            }
        }
        if (!width_mismatch) {
            return true;
        }
    }
    return false;
}

bool PatternMatcher::matches_pattern(const std::string& text, const std::string& pattern,
                                     bool top_level_alternatives) const {
    const auto& compiled = compiled_pattern_for(pattern, top_level_alternatives);
    // Compute multibyte and ASCII status lazily only for general patterns.
    int multibyte_state = -1;
    int ascii_state = -1;
    const auto is_multibyte = [&] {
        if (multibyte_state < 0) {
            multibyte_state = MB_CUR_MAX > 1 ? 1 : 0;
        }
        return multibyte_state == 1;
    };
    const auto is_ascii_text = [&] {
        if (ascii_state < 0) {
            ascii_state = std::all_of(text.begin(), text.end(),
                                      [](char ch) {
                                          return ch != '\0' && static_cast<unsigned char>(ch) < 128;
                                      })
                              ? 1
                              : 0;
        }
        return ascii_state == 1;
    };
    for (const auto& alternative : compiled.alternatives) {
        if (!alternative.has_extended_group) {
            switch (alternative.simple_kind) {
                case SimplePatternKind::MatchAny:
                    return true;
                case SimplePatternKind::ExactLiteral:
                    if (text == alternative.simple_literal) {
                        return true;
                    }
                    continue;
                case SimplePatternKind::Prefix:
                    if (text.size() >= alternative.simple_literal.size() &&
                        text.compare(0, alternative.simple_literal.size(),
                                     alternative.simple_literal) == 0) {
                        return true;
                    }
                    continue;
                case SimplePatternKind::Suffix:
                    if (text.size() >= alternative.simple_literal.size() &&
                        text.compare(text.size() - alternative.simple_literal.size(),
                                     alternative.simple_literal.size(),
                                     alternative.simple_literal) == 0) {
                        return true;
                    }
                    continue;
                case SimplePatternKind::General: {
                    // In a multibyte locale, nonzero ASCII bytes are whole characters, so the
                    // byte matcher agrees with fnmatch unless a bracket has a locale range.
                    // With globasciiranges enabled, ASCII bracket ranges use C/ASCII byte order.
                    const bool ascii_ranges =
                        shell != nullptr && shell->get_shell_option(ShellOption::Globasciiranges);
                    const bool needs_locale_class = ascii_ranges
                                                        ? alternative.has_non_ascii_bitmap_class
                                                        : alternative.has_locale_sensitive_class;
                    const bool byte_match =
                        !is_multibyte() || (!needs_locale_class && is_ascii_text());
                    if (!byte_match) {
                        if (fnmatch(alternative.locale_pattern.c_str(), text.c_str(), 0) == 0) {
                            return true;
                        }
                        continue;
                    }
                    if (matches_simple_sequence(alternative.nodes, text,
                                                alternative.has_any_string)) {
                        return true;
                    }
                    continue;
                }
            }
        }
        auto endpoints = match_sequence(alternative.nodes, 0, text, 0);
        if (std::find(endpoints.begin(), endpoints.end(), text.size()) != endpoints.end()) {
            return true;
        }
    }
    return false;
}

std::optional<std::vector<size_t>> PatternMatcher::match_end_positions(const std::string& text,
                                                                       const std::string& pattern,
                                                                       bool longest) const {
    const bool multibyte = MB_CUR_MAX > 1;
    if (multibyte) {
        // UTF-8 character boundaries are independent of preceding input. Keep
        // other encodings on the locale matcher, including stateful encodings.
        const std::string_view codeset(nl_langinfo(CODESET));
        if (codeset != "UTF-8" && codeset != "UTF8") {
            return std::nullopt;
        }
    }
    const auto& compiled = compiled_pattern_for(pattern, false);
    // For ASCII input, libc can reject every substring with one unanchored bracket match.
    if (multibyte && compiled.alternatives.size() == 1 &&
        compiled.alternatives[0].nodes.size() == 1) {
        const auto& node = compiled.alternatives[0].nodes[0];
        if (node.kind == PatternNodeKind::CharacterClass &&
            node.character_class.find('\0') == std::string::npos &&
            std::all_of(text.begin(), text.end(),
                        [](unsigned char ch) { return ch > 0 && ch < 128; }) &&
            fnmatch(("*" + node.character_class + "*").c_str(), text.c_str(), 0) == FNM_NOMATCH) {
            return std::vector<size_t>(text.size() + 1, std::string::npos);
        }
    }
    if (multibyte ? !compiled.supported_multibyte : !compiled.supported_singlebyte) {
        return std::nullopt;
    }

    const size_t no_match = std::string::npos;
    std::vector<size_t> next_character;
    if (multibyte) {
        // fnmatch consumes NUL-terminated strings; preserve its fallback for
        // embedded NULs and invalid/incomplete multibyte sequences.
        if (text.find('\0') != std::string::npos) {
            return std::nullopt;
        }
        if (std::any_of(text.begin(), text.end(), [](unsigned char ch) { return ch >= 128; })) {
            // Some libc versions retry a failed wide-character match byte by
            // byte (for example, ?? also matches a single UTF-8 character).
            // Preserve the general matcher's behavior on those implementations.
            static const bool libc_retries_bytes = fnmatch("??", u8"\u00e9", 0) == 0;
            if (libc_retries_bytes) {
                return std::nullopt;
            }
            next_character.assign(text.size() + 1, no_match);
            std::mbstate_t state{};
            for (size_t pos = 0; pos < text.size();) {
                const size_t length = std::mbrlen(text.data() + pos, text.size() - pos, &state);
                if (length == static_cast<size_t>(-1) || length == static_cast<size_t>(-2) ||
                    length == 0) {
                    return std::nullopt;
                }
                next_character[pos] = pos + length;
                pos += length;
            }
            next_character[text.size()] = text.size();
        }
    }
    const auto choose = [longest](size_t left, size_t right) {
        if (left == no_match) {
            return right;
        }
        if (right == no_match) {
            return left;
        }
        return longest ? std::max(left, right) : std::min(left, right);
    };
    const auto sequence_endpoints = [&](const auto& self, const std::vector<PatternNode>& sequence,
                                        std::vector<size_t> next) -> std::vector<size_t> {
        std::vector<size_t> current(text.size() + 1);
        // Work backwards, sharing suffix results instead of matching every
        // substring. A group's branches inherit the continuation after the group,
        // so choose the best final endpoint, not the longest/shortest branch.
        for (auto node = sequence.rbegin(); node != sequence.rend(); ++node) {
            if (node->kind == PatternNodeKind::ExtendedGroup) {
                if (node->value == '?') {
                    current = next;
                } else {
                    std::fill(current.begin(), current.end(), no_match);
                }
                for (const auto& alternative : node->alternatives) {
                    const auto branch = self(self, alternative, next);
                    for (size_t pos = 0; pos <= text.size(); ++pos) {
                        current[pos] = choose(current[pos], branch[pos]);
                    }
                }
                next.swap(current);
                continue;
            }
            current[text.size()] =
                node->kind == PatternNodeKind::AnyString ? next[text.size()] : no_match;
            const auto match_character = [&](size_t pos, size_t following) {
                if (node->kind == PatternNodeKind::AnyString) {
                    current[pos] = choose(next[pos], current[following]);
                } else {
                    const bool matches = node->kind == PatternNodeKind::AnyCharacter ||
                                         (node->kind == PatternNodeKind::Literal &&
                                          following == pos + 1 && node->value == text[pos]) ||
                                         (node->kind == PatternNodeKind::CharacterClass &&
                                          character_class_matches(text[pos], *node));
                    current[pos] = matches ? next[following] : no_match;
                }
            };
            if (next_character.empty()) {
                for (size_t pos = text.size(); pos > 0;) {
                    --pos;
                    match_character(pos, pos + 1);
                }
            } else {
                for (size_t pos = text.size(); pos > 0;) {
                    --pos;
                    const size_t following = next_character[pos];
                    if (following == no_match) {
                        current[pos] = no_match;
                    } else {
                        match_character(pos, following);
                    }
                }
            }
            next.swap(current);
        }
        return next;
    };

    if (compiled.alternatives.size() == 1) {
        std::vector<size_t> continuation(text.size() + 1);
        for (size_t pos = 0; pos <= text.size(); ++pos) {
            continuation[pos] = pos;
        }
        if (!next_character.empty()) {
            for (size_t pos = 0; pos <= text.size(); ++pos) {
                if (next_character[pos] == no_match) {
                    continuation[pos] = no_match;
                }
            }
        }
        return sequence_endpoints(sequence_endpoints, compiled.alternatives[0].nodes,
                                  std::move(continuation));
    }

    std::vector<size_t> endpoints(text.size() + 1, no_match);
    for (const auto& alternative : compiled.alternatives) {
        // An empty pattern ends at its starting byte.
        std::vector<size_t> continuation(text.size() + 1);
        for (size_t pos = 0; pos <= text.size(); ++pos) {
            continuation[pos] = pos;
        }
        if (!next_character.empty()) {
            for (size_t pos = 0; pos <= text.size(); ++pos) {
                if (next_character[pos] == no_match) {
                    continuation[pos] = no_match;
                }
            }
        }
        const auto next =
            sequence_endpoints(sequence_endpoints, alternative.nodes, std::move(continuation));
        for (size_t pos = 0; pos <= text.size(); ++pos) {
            endpoints[pos] = choose(endpoints[pos], next[pos]);
        }
    }
    return endpoints;
}

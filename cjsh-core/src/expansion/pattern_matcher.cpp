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

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "shell.h"
#include "shell_env.h"
#include "string_utils.h"

namespace {

enum class PatternNodeKind : std::uint8_t {
    Literal,
    AnyCharacter,
    AnyString,
    CharacterClass,
    ExtendedGroup
};

// One item of a bracket expression.
struct ClassItem {
    wchar_t low = 0;  // the first and the last character of a range
    wchar_t high = 0;
    wctype_t type = 0;           // a character class such as [:alpha:]
    std::string system_pattern;  // an equivalence class, which the system matcher evaluates
};

struct PatternNode {
    PatternNodeKind kind = PatternNodeKind::Literal;
    char value = '\0';      // the literal byte, or the operator of a group
    std::string character;  // a literal character of more than one byte
    std::string bracket;    // the source text of a bracket expression
    bool negated = false;   // a bracket expression that starts with ! or ^
    std::vector<ClassItem> items;
    std::array<std::uint64_t, 2> ascii_bitmap{};
    std::vector<std::vector<PatternNode>> alternatives;
};

// The offset of the character after the one at POS.
size_t character_end(std::string_view text, size_t pos) {
    if (static_cast<unsigned char>(text[pos]) < 128) {
        return pos + 1;
    }
    std::mbstate_t state{};
    return pos + string_utils::character_length(text.substr(pos), state);
}

wchar_t wide_character(std::string_view character) {
    if (static_cast<unsigned char>(character[0]) < 128) {
        return static_cast<wchar_t>(character[0]);
    }
    std::mbstate_t state{};
    wchar_t wide = 0;
    const size_t length = std::mbrtowc(&wide, character.data(), character.size(), &state);
    if (length == static_cast<size_t>(-1) || length == static_cast<size_t>(-2)) {
        // A byte that is not a character differs from every character.
        constexpr wchar_t kFirstInvalid = 0x110000;
        return static_cast<wchar_t>(kFirstInvalid + static_cast<unsigned char>(character[0]));
    }
    return wide;
}

bool has_ascii_ranges() {
    return shell == nullptr || shell->get_shell_option(ShellOption::Globasciiranges);
}

bool in_range(wchar_t character, const ClassItem& item) {
    // Only [:ascii:] starts at 0. It has no collation order.
    if (item.low == 0 || item.low == item.high || has_ascii_ranges()) {
        return item.low <= character && character <= item.high;
    }
    const auto collate = [](wchar_t left, wchar_t right) {
        const wchar_t first[2] = {left, L'\0'};
        const wchar_t second[2] = {right, L'\0'};
        return std::wcscoll(first, second);
    };
    return collate(item.low, character) <= 0 && collate(character, item.high) <= 0;
}

bool class_items_match(std::string_view character, const PatternNode& node) {
    const wchar_t wide = wide_character(character);
    const bool found = std::any_of(node.items.begin(), node.items.end(), [&](const auto& item) {
        if (!item.system_pattern.empty()) {
            return fnmatch(item.system_pattern.c_str(), std::string(character).c_str(), 0) == 0;
        }
        return item.type != 0 ? std::iswctype(static_cast<wint_t>(wide), item.type) != 0
                              : in_range(wide, item);
    });
    return found != node.negated;
}

// The character that a POSIX collating symbol such as [.hyphen.] names, or 0.
char collating_symbol(std::string_view name) {
    static constexpr std::pair<std::string_view, char> kNames[] = {
        {"SOH", '\001'},
        {"STX", '\002'},
        {"ETX", '\003'},
        {"EOT", '\004'},
        {"ENQ", '\005'},
        {"ACK", '\006'},
        {"alert", '\007'},
        {"BS", '\010'},
        {"backspace", '\010'},
        {"HT", '\011'},
        {"tab", '\011'},
        {"LF", '\012'},
        {"newline", '\012'},
        {"VT", '\013'},
        {"vertical-tab", '\013'},
        {"FF", '\014'},
        {"form-feed", '\014'},
        {"CR", '\015'},
        {"carriage-return", '\015'},
        {"SO", '\016'},
        {"SI", '\017'},
        {"DLE", '\020'},
        {"DC1", '\021'},
        {"DC2", '\022'},
        {"DC3", '\023'},
        {"DC4", '\024'},
        {"NAK", '\025'},
        {"SYN", '\026'},
        {"ETB", '\027'},
        {"CAN", '\030'},
        {"EM", '\031'},
        {"SUB", '\032'},
        {"ESC", '\033'},
        {"IS4", '\034'},
        {"FS", '\034'},
        {"IS3", '\035'},
        {"GS", '\035'},
        {"IS2", '\036'},
        {"RS", '\036'},
        {"IS1", '\037'},
        {"US", '\037'},
        {"space", ' '},
        {"exclamation-mark", '!'},
        {"quotation-mark", '"'},
        {"number-sign", '#'},
        {"dollar-sign", '$'},
        {"percent-sign", '%'},
        {"ampersand", '&'},
        {"apostrophe", '\''},
        {"left-parenthesis", '('},
        {"right-parenthesis", ')'},
        {"asterisk", '*'},
        {"plus-sign", '+'},
        {"comma", ','},
        {"hyphen", '-'},
        {"hyphen-minus", '-'},
        {"minus", '-'},
        {"dash", '-'},
        {"period", '.'},
        {"full-stop", '.'},
        {"slash", '/'},
        {"solidus", '/'},
        {"zero", '0'},
        {"one", '1'},
        {"two", '2'},
        {"three", '3'},
        {"four", '4'},
        {"five", '5'},
        {"six", '6'},
        {"seven", '7'},
        {"eight", '8'},
        {"nine", '9'},
        {"colon", ':'},
        {"semicolon", ';'},
        {"less-than-sign", '<'},
        {"equals-sign", '='},
        {"greater-than-sign", '>'},
        {"question-mark", '?'},
        {"commercial-at", '@'},
        {"left-square-bracket", '['},
        {"backslash", '\\'},
        {"reverse-solidus", '\\'},
        {"right-square-bracket", ']'},
        {"circumflex", '^'},
        {"circumflex-accent", '^'},
        {"underscore", '_'},
        {"grave-accent", '`'},
        {"left-brace", '{'},
        {"left-curly-bracket", '{'},
        {"vertical-line", '|'},
        {"right-brace", '}'},
        {"right-curly-bracket", '}'},
        {"tilde", '~'},
        {"DEL", '\177'},
    };
    const auto* const found = std::find_if(std::begin(kNames), std::end(kNames),
                                           [&](const auto& entry) { return entry.first == name; });
    return found == std::end(kNames) ? '\0' : found->second;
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
                ++position_;
                read_literal(node);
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
                const size_t bracket_start = position_;
                if (!read_bracket(node)) {
                    position_ = bracket_start;
                    node = {};
                    read_literal(node);
                }
            } else {
                read_literal(node);
            }
            alternatives.back().push_back(std::move(node));
        }

        return alternatives;
    }

    void read_literal(PatternNode& node) {
        const size_t end = character_end(pattern_, position_);
        node.kind = PatternNodeKind::Literal;
        node.value = pattern_[position_];
        if (end > position_ + 1) {
            node.character = pattern_.substr(position_, end - position_);
        }
        position_ = end;
    }

    // Read [.name.], [:name:], or [=name=] at the position. Return the name, or nothing.
    std::optional<std::string> read_bracket_name(char marker) {
        if (pattern_.compare(position_, 2, {'[', marker}) != 0) {
            return std::nullopt;
        }
        const size_t close = pattern_.find({marker, ']'}, position_ + 2);
        if (close == std::string::npos) {
            return std::nullopt;
        }
        std::string name = pattern_.substr(position_ + 2, close - position_ - 2);
        position_ = close + 2;
        return name;
    }

    // Read one end of a range. Return nothing for a collating symbol that names no character.
    std::optional<wchar_t> read_bracket_character() {
        if (const auto name = read_bracket_name('.')) {
            if (!name->empty() && character_end(*name, 0) == name->size()) {
                return wide_character(*name);
            }
            const char symbol = collating_symbol(*name);
            return symbol == '\0' ? std::nullopt : std::optional<wchar_t>(symbol);
        }
        if (pattern_[position_] == '\\' && position_ + 1 < pattern_.size()) {
            ++position_;
        }
        const size_t begin = position_;
        position_ = character_end(pattern_, begin);
        return wide_character(std::string_view(pattern_).substr(begin, position_ - begin));
    }

    // Read the bracket expression at the position. Return false if it has no end.
    bool read_bracket(PatternNode& node) {
        const size_t begin = position_++;
        node.kind = PatternNodeKind::CharacterClass;
        node.negated = position_ < pattern_.size() &&
                       (pattern_[position_] == '!' || pattern_[position_] == '^');
        position_ += node.negated ? 1 : 0;
        for (const size_t first = position_;;) {
            if (position_ >= pattern_.size()) {
                return false;
            }
            if (pattern_[position_] == ']' && position_ != first) {
                break;
            }
            ClassItem item;
            if (const auto name = read_bracket_name(':')) {
                if (*name == "ascii") {
                    item.high = 127;
                } else {
                    item.type = std::wctype(*name == "word" ? "alnum" : name->c_str());
                    if (item.type == 0) {
                        continue;
                    }
                }
                node.items.push_back(item);
                if (*name == "word") {
                    node.items.push_back({L'_', L'_', 0, {}});
                }
                continue;
            }
            if (const auto name = read_bracket_name('=')) {
                item.system_pattern = "[[=" + *name + "=]]";
                node.items.push_back(std::move(item));
                continue;
            }
            const auto low = read_bracket_character();
            auto high = low;
            if (position_ + 1 < pattern_.size() && pattern_[position_] == '-' &&
                pattern_[position_ + 1] != ']') {
                ++position_;
                high = read_bracket_character();
            }
            if (low && high) {
                item.low = *low;
                item.high = *high;
                node.items.push_back(std::move(item));
            }
        }
        ++position_;
        node.bracket = pattern_.substr(begin, position_ - begin);
        for (char ch = 1; ch < 127; ++ch) {
            set_ascii_match(node, ch);
        }
        set_ascii_match(node, 127);
        return true;
    }

    static void set_ascii_match(PatternNode& node, char ch) {
        if (class_items_match({&ch, 1}, node)) {
            const auto bit = static_cast<unsigned char>(ch);
            node.ascii_bitmap[bit >> 6U] |= std::uint64_t{1} << (bit & 63U);
        }
    }
};

// Match one character. Return the offset after it, or npos.
size_t match_character(const PatternNode& node, const std::string& text, size_t pos) {
    if (pos >= text.size()) {
        return std::string::npos;
    }
    const auto byte = static_cast<unsigned char>(text[pos]);
    switch (node.kind) {
        case PatternNodeKind::Literal:
            if (!node.character.empty()) {
                return text.compare(pos, node.character.size(), node.character) == 0
                           ? pos + node.character.size()
                           : std::string::npos;
            }
            return text[pos] == node.value ? pos + 1 : std::string::npos;
        case PatternNodeKind::AnyCharacter:
            return character_end(text, pos);
        case PatternNodeKind::CharacterClass: {
            if (byte < 128) {
                const auto bits = node.ascii_bitmap[byte >> 6U];
                return (bits & (std::uint64_t{1} << (byte & 63U))) != 0 ? pos + 1
                                                                        : std::string::npos;
            }
            const size_t end = character_end(text, pos);
            return class_items_match(std::string_view(text).substr(pos, end - pos), node)
                       ? end
                       : std::string::npos;
        }
        default:
            return std::string::npos;
    }
}

bool matches_simple_sequence(const std::vector<PatternNode>& sequence, const std::string& text) {
    size_t node_index = 0;
    size_t text_index = 0;
    size_t star_index = sequence.size();
    size_t star_text_index = 0;

    // Ordinary globs need only a full match, not every possible endpoint. On a
    // mismatch, extend the most recent star by one character and retry its suffix.
    while (text_index < text.size()) {
        if (node_index < sequence.size()) {
            const auto& node = sequence[node_index];
            if (node.kind == PatternNodeKind::AnyString) {
                star_index = node_index++;
                star_text_index = text_index;
                continue;
            }
            const size_t end = match_character(node, text, text_index);
            if (end != std::string::npos) {
                ++node_index;
                text_index = end;
                continue;
            }
        }
        if (star_index == sequence.size()) {
            return false;
        }
        node_index = star_index + 1;
        star_text_index = character_end(text, star_text_index);
        text_index = star_text_index;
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

std::vector<size_t> match_group(const PatternNode& node, const std::string& text,
                                size_t text_index) {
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
        for (size_t endpoint = text_index;; endpoint = character_end(text, endpoint)) {
            if (!excluded[endpoint]) {
                endpoints.push_back(endpoint);
            }
            if (endpoint == text.size()) {
                break;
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
            for (size_t pos = begin; pos < text.size(); pos = character_end(text, pos)) {
                positions.push_back(pos);
            }
            positions.push_back(text.size());
            continue;
        }
        if (node.kind == PatternNodeKind::ExtendedGroup && positions.size() == 1) {
            positions = match_group(node, text, positions.front());
            continue;
        }
        next.clear();
        if (node.kind == PatternNodeKind::ExtendedGroup) {
            seen.assign(text.size() + 1, false);
            for (size_t pos : positions) {
                for (size_t endpoint : match_group(node, text, pos)) {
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
                const size_t end = match_character(node, text, pos);
                if (end != std::string::npos) {
                    next.push_back(end);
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
    std::string simple_literal;
    SimplePatternKind simple_kind = SimplePatternKind::General;
    bool has_extended_group = false;
};

struct CompiledPattern {
    std::string pattern;
    bool extglob_enabled = false;
    bool top_level_alternatives = false;
    bool ascii_ranges = false;
    size_t character_limit = 0;
    bool has_endpoints = false;
    std::vector<CompiledAlternative> alternatives;
};

// Return true if the endpoint search accepts the groups of the sequence.
bool is_supported_endpoint_sequence(const std::vector<PatternNode>& sequence) {
    return std::all_of(sequence.begin(), sequence.end(), [](const PatternNode& node) {
        return node.kind != PatternNodeKind::ExtendedGroup ||
               ((node.value == '@' || node.value == '?') &&
                std::all_of(node.alternatives.begin(), node.alternatives.end(),
                            is_supported_endpoint_sequence));
    });
}

CompiledAlternative compile_alternative(std::vector<PatternNode> nodes) {
    CompiledAlternative alt;
    alt.nodes = std::move(nodes);
    const auto is_literal = [](const PatternNode& node) {
        return node.kind == PatternNodeKind::Literal;
    };
    const auto append_literal = [&](const PatternNode& node) {
        if (node.character.empty()) {
            alt.simple_literal.push_back(node.value);
        } else {
            alt.simple_literal += node.character;
        }
    };
    alt.has_extended_group = std::any_of(
        alt.nodes.begin(), alt.nodes.end(),
        [](const PatternNode& node) { return node.kind == PatternNodeKind::ExtendedGroup; });
    if (std::all_of(alt.nodes.begin(), alt.nodes.end(), is_literal)) {
        alt.simple_kind = SimplePatternKind::ExactLiteral;
        std::for_each(alt.nodes.begin(), alt.nodes.end(), append_literal);
        return alt;
    }
    const bool leading_star = alt.nodes.front().kind == PatternNodeKind::AnyString;
    const bool trailing_star = alt.nodes.back().kind == PatternNodeKind::AnyString;
    if (alt.nodes.size() == 1) {
        alt.simple_kind = leading_star ? SimplePatternKind::MatchAny : SimplePatternKind::General;
    } else if (leading_star && std::all_of(alt.nodes.begin() + 1, alt.nodes.end(), is_literal)) {
        alt.simple_kind = SimplePatternKind::Suffix;
        std::for_each(alt.nodes.begin() + 1, alt.nodes.end(), append_literal);
    } else if (trailing_star && std::all_of(alt.nodes.begin(), alt.nodes.end() - 1, is_literal)) {
        alt.simple_kind = SimplePatternKind::Prefix;
        std::for_each(alt.nodes.begin(), alt.nodes.end() - 1, append_literal);
    }
    return alt;
}

const CompiledPattern& compiled_pattern_for(const std::string& pattern,
                                            bool top_level_alternatives) {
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
    // The locale and the range option select what a bracket expression matches.
    const size_t character_limit = MB_CUR_MAX;
    const bool ascii_ranges = has_ascii_ranges();
    auto& slot = cache[h & (kCacheSize - 1)];
    if (!slot || slot->pattern != pattern || slot->extglob_enabled != config::extglob_enabled ||
        slot->top_level_alternatives != top_level_alternatives ||
        slot->character_limit != character_limit || slot->ascii_ranges != ascii_ranges) {
        GlobPatternParser parser(pattern, top_level_alternatives);
        auto parsed = parser.parse();
        CompiledPattern compiled;
        compiled.pattern = pattern;
        compiled.extglob_enabled = config::extglob_enabled;
        compiled.top_level_alternatives = top_level_alternatives;
        compiled.ascii_ranges = ascii_ranges;
        compiled.character_limit = character_limit;
        compiled.has_endpoints =
            std::all_of(parsed.begin(), parsed.end(), is_supported_endpoint_sequence);
        compiled.alternatives.reserve(parsed.size());
        for (auto& sequence : parsed) {
            compiled.alternatives.push_back(compile_alternative(std::move(sequence)));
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
                (node.bracket.compare(0, 3, "[!]") == 0 ||
                 node.bracket.compare(0, 3, "[^]") == 0)) {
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
                case SimplePatternKind::General:
                    if (matches_simple_sequence(alternative.nodes, text)) {
                        return true;
                    }
                    continue;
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
    const auto& compiled = compiled_pattern_for(pattern, false);
    if (!compiled.has_endpoints) {
        return std::nullopt;
    }

    const size_t no_match = std::string::npos;
    // The offset after each character. It stays empty for text that has only ASCII bytes.
    std::vector<size_t> next_character;
    if (std::any_of(text.begin(), text.end(), [](unsigned char ch) { return ch >= 128; })) {
        next_character.assign(text.size() + 1, no_match);
        for (size_t pos = 0; pos < text.size(); pos = next_character[pos]) {
            next_character[pos] = character_end(text, pos);
        }
        next_character[text.size()] = text.size();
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
            const auto match_at = [&](size_t pos, size_t following) {
                if (node->kind == PatternNodeKind::AnyString) {
                    current[pos] = choose(next[pos], current[following]);
                } else {
                    const size_t end = match_character(*node, text, pos);
                    current[pos] = end == no_match ? no_match : next[end];
                }
            };
            if (next_character.empty()) {
                for (size_t pos = text.size(); pos > 0;) {
                    --pos;
                    match_at(pos, pos + 1);
                }
            } else {
                for (size_t pos = text.size(); pos > 0;) {
                    --pos;
                    const size_t following = next_character[pos];
                    if (following == no_match) {
                        current[pos] = no_match;
                    } else {
                        match_at(pos, following);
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

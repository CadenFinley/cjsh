/*
  man_page_parser.cpp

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

#include "man_page_parser.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "completion_spec.h"
#include "string_utils.h"

// Parse man page text into completion entries and a one-line command summary.

namespace man_page_parser {

namespace {

using completion_specs::CompletionEntry;
using completion_specs::CompletionValueSpec;
using completion_specs::EntryKind;
using completion_specs::ValueRequirement;
using completion_specs::ValueSeparator;
using completion_specs::ValueType;

struct OptionState {
    std::vector<std::string> names;
    CompletionValueSpec value;
    std::string description;
    bool active{false};
};

struct CommandState {
    std::string name;
    std::string description;
    bool active{false};
};

bool is_suspended_hyphen_continuation(std::string_view next_line) {
    // Keep spaces for coordinated prefixes such as "pre- and post-image" or "read- or write-only".
    std::size_t word_end = 0;
    while (word_end < next_line.size() &&
           std::isalpha(static_cast<unsigned char>(next_line[word_end])) != 0) {
        ++word_end;
    }
    if (word_end == 0) {
        return true;
    }
    const std::string_view first_word = next_line.substr(0, word_end);
    return first_word == "and" || first_word == "or" || first_word == "to" || first_word == "nor" ||
           first_word == "not";
}

bool append_description_continuation(std::string& description, const std::string& line) {
    std::string extra = string_utils::trim_ascii_whitespace_copy(line);
    if (extra.empty()) {
        return false;
    }
    if (!description.empty()) {
        const bool ends_with_word_hyphen =
            description.size() >= 2 && description.back() == '-' &&
            std::isalnum(static_cast<unsigned char>(description[description.size() - 2])) != 0;
        const bool next_starts_word = std::isalnum(static_cast<unsigned char>(extra.front())) != 0;
        if (!ends_with_word_hyphen || !next_starts_word ||
            is_suspended_hyphen_continuation(extra)) {
            description += ' ';
        }
    }
    description += extra;
    return true;
}

enum class Section : std::uint8_t {
    None,
    Options,
    Commands
};

std::string collapse_whitespace(const std::string& text) {
    std::string result;
    result.reserve(text.size());
    bool in_space = false;
    for (char ch : text) {
        if (std::isspace(static_cast<unsigned char>(ch)) != 0) {
            if (!in_space) {
                result.push_back(' ');
                in_space = true;
            }
        } else {
            result.push_back(ch);
            in_space = false;
        }
    }
    return string_utils::trim_ascii_whitespace_copy(result);
}

std::string sanitize_description(const std::string& text) {
    std::string collapsed = collapse_whitespace(text);
    if (collapsed.empty()) {
        return collapsed;
    }
    return collapsed;
}

bool has_lowercase(const std::string& value) {
    return std::any_of(value.begin(), value.end(),
                       [](unsigned char ch) { return std::islower(ch) != 0; });
}

}  // namespace

std::string normalize_subcommand_token(const std::string& token) {
    if (!has_lowercase(token)) {
        return token;
    }

    std::size_t first_alpha = std::string::npos;
    for (std::size_t i = 0; i < token.size(); ++i) {
        unsigned char ch = static_cast<unsigned char>(token[i]);
        if (std::isalpha(ch) != 0) {
            first_alpha = i;
            break;
        }
    }

    if (first_alpha == std::string::npos) {
        return token;
    }

    unsigned char first_char = static_cast<unsigned char>(token[first_alpha]);
    if (std::isupper(first_char) == 0) {
        return token;
    }

    return string_utils::to_lower_copy(token);
}

namespace {

bool is_section_heading(const std::string& trimmed_line) {
    // An all-caps option such as "-DF" is not a heading.
    if (trimmed_line.empty() || trimmed_line[0] == '-') {
        return false;
    }

    bool has_alpha = false;
    for (char ch : trimmed_line) {
        unsigned char uch = static_cast<unsigned char>(ch);
        if (std::islower(uch) != 0) {
            return false;
        }
        if (std::isalpha(uch) != 0) {
            has_alpha = true;
        }
    }
    return has_alpha;
}

Section section_from_heading(const std::string& heading) {
    std::string upper = string_utils::to_upper_copy(heading);
    if (upper.find("OPTION") != std::string::npos) {
        return Section::Options;
    }
    if (upper.find("COMMAND") != std::string::npos ||
        upper.find("SUBCOMMAND") != std::string::npos) {
        return Section::Commands;
    }
    return Section::None;
}

}  // namespace

bool is_token_allowed_for_combination(const std::string& token) {
    if (token.empty()) {
        return false;
    }
    if (token[0] == '-' || token[0] == '~') {
        return false;
    }
    if (token.find('/') != std::string::npos) {
        return false;
    }
    if (token.find('.') != std::string::npos) {
        return false;
    }

    bool has_alpha = false;
    for (char ch : token) {
        unsigned char uch = static_cast<unsigned char>(ch);
        if (std::isalpha(uch) != 0) {
            has_alpha = true;
        }
        if ((std::isalnum(uch) == 0) && ch != '-' && ch != '_') {
            return false;
        }
    }
    return has_alpha;
}

namespace {

std::pair<std::string, std::string> split_option_line(const std::string& line) {
    std::size_t double_space = line.find("  ");
    std::size_t tab_pos = line.find('\t');
    std::size_t split_pos = std::string::npos;

    if (double_space != std::string::npos) {
        split_pos = double_space;
    }
    if (tab_pos != std::string::npos && (split_pos == std::string::npos || tab_pos < split_pos)) {
        split_pos = tab_pos;
    }
    if (split_pos == std::string::npos) {
        return {string_utils::trim_right_ascii_whitespace_copy(line), std::string{}};
    }

    std::string name_part =
        string_utils::trim_right_ascii_whitespace_copy(line.substr(0, split_pos));
    std::string desc_part = string_utils::trim_ascii_whitespace_copy(line.substr(split_pos));
    return {name_part, desc_part};
}

std::size_t line_indent(const std::string& line) {
    std::size_t column = 0;
    for (char ch : line) {
        if (ch == ' ') {
            ++column;
        } else if (ch == '\t') {
            column = (column / 8 + 1) * 8;
        } else {
            break;
        }
    }
    return column;
}

std::size_t count_words(const std::string& text) {
    std::size_t words = 0;
    bool in_word = false;
    for (char ch : text) {
        const bool space = ch == ' ' || ch == '\t';
        words += (!space && !in_word) ? 1 : 0;
        in_word = !space;
    }
    return words;
}

// Split at spaces outside brackets, so "[-a | --all]" stays one token.
std::vector<std::string> split_spec_tokens(const std::string& text) {
    std::vector<std::string> tokens;
    std::string current;
    int depth = 0;
    for (char ch : text) {
        if (ch == '[' || ch == '<' || ch == '{' || ch == '(') {
            ++depth;
        } else if ((ch == ']' || ch == '>' || ch == '}' || ch == ')') && depth > 0) {
            --depth;
        }
        if ((ch == ' ' || ch == '\t') && depth == 0) {
            if (!current.empty()) {
                tokens.push_back(std::move(current));
                current.clear();
            }
        } else {
            current.push_back(ch);
        }
    }
    if (!current.empty()) {
        tokens.push_back(std::move(current));
    }
    return tokens;
}

// An option, a placeholder such as "<file>" or "FILE", or a separator such as "|".
bool is_usage_token(const std::string& token) {
    if (token.empty()) {
        return false;
    }
    if (token == "|" || token == "..." ||
        std::string_view("-[<({").find(token.front()) != std::string_view::npos ||
        std::string_view("]>)}").find(token.back()) != std::string_view::npos) {
        return true;
    }
    return !has_lowercase(token) && std::any_of(token.begin(), token.end(), [](unsigned char ch) {
        return std::isalpha(ch) != 0;
    });
}

bool is_usage_text(const std::string& text) {
    const auto tokens = split_spec_tokens(text);
    return !tokens.empty() && std::all_of(tokens.begin(), tokens.end(), is_usage_token);
}

// Option names with placeholders, such as "-e pattern, --regexp=pattern". Prose that starts
// with an option, such as "--all is specified.", has two plain words in a row.
bool is_clean_option_spec(const std::string& spec) {
    const auto tokens = split_spec_tokens(spec);
    if (tokens.empty() || tokens.front().front() != '-') {
        return false;
    }
    bool value_allowed = false;
    for (const auto& token : tokens) {
        if (token.front() == '-') {
            value_allowed = true;
        } else if (is_usage_token(token)) {
            value_allowed = false;
        } else if (value_allowed) {
            value_allowed = false;
        } else {
            return false;
        }
    }
    return true;
}

// Split an option tag line into its names and an inline description. mandoc and groff start
// an inline description at the column of the lines below it, sometimes after one space.
std::pair<std::string, std::string> split_option_tag(const std::string& line,
                                                     std::optional<std::size_t> body_column) {
    auto split = split_option_line(string_utils::trim_left_ascii_whitespace_copy(line));
    if (!split.second.empty() || !body_column || line.find('\t') != std::string::npos) {
        return split;
    }
    const std::size_t column = *body_column;
    if (column >= line.size() || line[column - 1] != ' ' || line[column] == ' ' ||
        std::string_view("<[{(|=").find(line[column]) != std::string_view::npos) {
        return split;
    }
    std::string spec = string_utils::trim_ascii_whitespace_copy(line.substr(0, column));
    if (spec.empty() || spec.back() == ',' || !is_clean_option_spec(spec)) {
        return split;
    }
    return {spec, string_utils::trim_ascii_whitespace_copy(line.substr(column))};
}

struct ParsedOptionSpec {
    std::vector<std::string> names;
    CompletionValueSpec value;
};

ValueType infer_value_type(const std::string& value_name, const std::vector<std::string>& choices) {
    if (!choices.empty()) {
        return ValueType::Enum;
    }

    std::string upper = string_utils::to_upper_copy(value_name);
    if (upper.find("DIRECTORY") != std::string::npos || upper == "DIR") {
        return ValueType::Directory;
    }
    if (upper.find("FILE") != std::string::npos || upper.find("PATH") != std::string::npos) {
        return ValueType::File;
    }
    if (upper.find("COMMAND") != std::string::npos || upper == "CMD") {
        return ValueType::Command;
    }
    if (upper.find("BRANCH") != std::string::npos || upper == "REF") {
        return ValueType::Branch;
    }
    if (upper.find("PROCESS") != std::string::npos || upper == "PID") {
        return ValueType::Process;
    }
    return value_name.empty() ? ValueType::None : ValueType::Text;
}

std::vector<std::string> parse_value_choices(const std::string& value_expression) {
    std::string body = string_utils::trim_ascii_whitespace_copy(value_expression);
    if (body.size() >= 2 &&
        ((body.front() == '{' && body.back() == '}') ||
         (body.front() == '(' && body.back() == ')' && body.find('|') != std::string::npos))) {
        body = body.substr(1, body.size() - 2);
    } else {
        return {};
    }

    const char delimiter = body.find('|') != std::string::npos ? '|' : ',';
    std::vector<std::string> choices;
    std::string current;
    for (char ch : body) {
        if (ch == delimiter) {
            std::string choice = string_utils::trim_ascii_whitespace_copy(current);
            if (!choice.empty()) {
                choices.push_back(std::move(choice));
            }
            current.clear();
        } else {
            current.push_back(ch);
        }
    }
    std::string choice = string_utils::trim_ascii_whitespace_copy(current);
    if (!choice.empty()) {
        choices.push_back(std::move(choice));
    }
    return choices;
}

void merge_value_spec(CompletionValueSpec& destination, const CompletionValueSpec& source) {
    const bool destination_had_value = destination.requirement != ValueRequirement::None;
    if (source.requirement == ValueRequirement::Required ||
        (source.requirement == ValueRequirement::Optional &&
         destination.requirement == ValueRequirement::None)) {
        destination.requirement = source.requirement;
    }
    if (destination.type == ValueType::None || source.type == ValueType::Enum) {
        destination.type = source.type;
    }
    if (destination.name.empty()) {
        destination.name = source.name;
    }
    if (destination.choices.empty()) {
        destination.choices = source.choices;
    }
    if (destination_had_value && destination.separator != source.separator) {
        destination.separator = ValueSeparator::Either;
    } else if (source.requirement != ValueRequirement::None) {
        destination.separator = source.separator;
    }
}

bool has_matching_outer_delimiters(std::string_view text, char open, char close) {
    if (text.size() < 2 || text.front() != open || text.back() != close) {
        return false;
    }
    int depth = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == open) {
            ++depth;
        } else if (text[i] == close) {
            --depth;
            if (depth == 0) {
                return i + 1 == text.size();
            }
            if (depth < 0) {
                return false;
            }
        }
    }
    return false;
}

// A lone "-" is a list bullet, and "---o---A" is a diagram.
bool is_option_name(const std::string& name) {
    return name.size() >= 2 && name[0] == '-' && name.rfind("---", 0) != 0;
}

ParsedOptionSpec parse_option_spec(const std::string& spec) {
    std::vector<std::string> variants;
    std::string current;
    int nesting = 0;
    for (char ch : spec) {
        if (ch == '[' || ch == '{' || ch == '(' || ch == '<') {
            ++nesting;
        } else if ((ch == ']' || ch == '}' || ch == ')' || ch == '>') && nesting > 0) {
            --nesting;
        }

        if (ch == ',' && nesting == 0) {
            std::string cleaned = string_utils::trim_ascii_whitespace_copy(current);
            if (!cleaned.empty()) {
                variants.push_back(cleaned);
            }
            current.clear();
        } else {
            current.push_back(ch);
        }
    }
    if (!current.empty()) {
        std::string cleaned = string_utils::trim_ascii_whitespace_copy(current);
        if (!cleaned.empty()) {
            variants.push_back(cleaned);
        }
    }

    ParsedOptionSpec result;
    result.names.reserve(variants.size());
    for (const std::string& variant : variants) {
        if (variant.empty() || variant[0] != '-') {
            continue;
        }

        std::size_t name_end = variant.find_first_of(" \t=[{(<");
        std::string name = variant.substr(0, name_end);
        while (!name.empty() && (name.back() == ',' || name.back() == ';' || name.back() == '.')) {
            name.pop_back();
        }
        if (!is_option_name(name)) {
            continue;
        }
        if (std::find(result.names.begin(), result.names.end(), name) == result.names.end()) {
            result.names.push_back(name);
        }

        if (name_end == std::string::npos) {
            continue;
        }

        std::string value_expression =
            string_utils::trim_ascii_whitespace_copy(variant.substr(name_end));
        if (value_expression.empty()) {
            continue;
        }

        CompletionValueSpec value;
        value.requirement = ValueRequirement::Required;
        value.separator = ValueSeparator::Space;

        if (has_matching_outer_delimiters(value_expression, '[', ']')) {
            value.requirement = ValueRequirement::Optional;
            value_expression = value_expression.substr(1, value_expression.size() - 2);
        }
        value_expression = string_utils::trim_ascii_whitespace_copy(value_expression);
        if (!value_expression.empty() && value_expression.front() == '=') {
            value.separator = ValueSeparator::Equals;
            value_expression.erase(value_expression.begin());
        } else if (!value_expression.empty() &&
                   (value_expression.front() == '<' || value_expression.front() == '{' ||
                    value_expression.front() == '(')) {
            value.separator = ValueSeparator::Either;
        }

        value_expression = string_utils::trim_ascii_whitespace_copy(value_expression);
        value.choices = parse_value_choices(value_expression);
        if (!value.choices.empty()) {
            value.name = "VALUE";
        } else {
            value.name = value_expression;
            if (has_matching_outer_delimiters(value.name, '<', '>') ||
                has_matching_outer_delimiters(value.name, '{', '}') ||
                has_matching_outer_delimiters(value.name, '(', ')')) {
                value.name = value.name.substr(1, value.name.size() - 2);
            }
        }
        value.type = infer_value_type(value.name, value.choices);
        merge_value_spec(result.value, value);
    }

    if (result.names.empty() && !spec.empty() && spec[0] == '-') {
        std::string fallback = spec;
        std::size_t space_pos = fallback.find_first_of(" \t");
        if (space_pos != std::string::npos) {
            fallback = fallback.substr(0, space_pos);
        }
        std::size_t bracket_pos = fallback.find_first_of("[{(");
        if (bracket_pos != std::string::npos) {
            fallback = fallback.substr(0, bracket_pos);
        }
        while (!fallback.empty() &&
               (fallback.back() == ',' || fallback.back() == ';' || fallback.back() == '.')) {
            fallback.pop_back();
        }
        if (is_option_name(fallback)) {
            result.names.push_back(fallback);
        }
    }

    return result;
}

std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    lines.reserve(512);
    std::string current;
    for (char ch : text) {
        if (ch == '\n') {
            lines.push_back(current);
            current.clear();
        } else {
            current.push_back(ch);
        }
    }
    lines.push_back(current);
    return lines;
}

}  // namespace

std::string sanitize_man_output(const std::string& raw) {
    std::string cleaned;
    cleaned.reserve(raw.size());
    for (char ch : raw) {
        if (ch == '\r') {
            continue;
        }
        if (ch == '\b') {
            if (!cleaned.empty()) {
                cleaned.pop_back();
            }
            continue;
        }
        cleaned.push_back(ch);
    }
    return cleaned;
}

namespace {

std::vector<std::string> build_prefixes(const std::string& doc_target) {
    std::vector<std::string> prefixes;
    prefixes.push_back(doc_target);

    std::string spaced = doc_target;
    std::replace(spaced.begin(), spaced.end(), '-', ' ');
    if (std::find(prefixes.begin(), prefixes.end(), spaced) == prefixes.end()) {
        prefixes.push_back(spaced);
    }

    std::size_t dash_pos = doc_target.find('-');
    if (dash_pos != std::string::npos) {
        std::string base = doc_target.substr(0, dash_pos);
        if (std::find(prefixes.begin(), prefixes.end(), base) == prefixes.end()) {
            prefixes.push_back(base);
        }
    }

    std::sort(prefixes.begin(), prefixes.end(),
              [](const std::string& a, const std::string& b) { return a.size() > b.size(); });

    return prefixes;
}

std::string strip_known_prefix(const std::string& line, const std::vector<std::string>& prefixes) {
    for (const auto& prefix : prefixes) {
        if (prefix.empty()) {
            continue;
        }

        const std::string variants[] = {prefix + " ", prefix + "\t", prefix + "-",
                                        prefix + "::", prefix + ":"};
        for (const auto& variant : variants) {
            if (line.rfind(variant, 0) == 0) {
                return line.substr(variant.size());
            }
        }
    }
    return line;
}

std::optional<std::pair<std::string, std::string>> parse_command_line(
    const std::vector<std::string>& prefixes, const std::string& original_line) {
    std::string working = string_utils::trim_ascii_whitespace_copy(original_line);
    if (working.empty()) {
        return std::nullopt;
    }

    working = strip_known_prefix(working, prefixes);

    if (working.empty()) {
        return std::nullopt;
    }

    if (working[0] == '-' || working[0] == '*') {
        std::size_t pos = working.find_first_not_of("-* ");
        if (pos != std::string::npos) {
            working = working.substr(pos);
        } else {
            return std::nullopt;
        }
    }

    if (working.empty() || !has_lowercase(working)) {
        return std::nullopt;
    }

    std::size_t first_space = working.find_first_of(" \t");
    std::size_t split_pos = working.find("  ");
    std::size_t tab_pos = working.find('\t');
    if (tab_pos != std::string::npos && (split_pos == std::string::npos || tab_pos < split_pos)) {
        split_pos = tab_pos;
    }

    std::string name_part;
    std::string description_part;

    if (split_pos != std::string::npos) {
        name_part = string_utils::trim_ascii_whitespace_copy(working.substr(0, split_pos));
        description_part = string_utils::trim_ascii_whitespace_copy(working.substr(split_pos));
    } else {
        std::size_t hyphen_pos = working.find(" - ");
        if (hyphen_pos != std::string::npos && hyphen_pos == first_space) {
            name_part = string_utils::trim_ascii_whitespace_copy(working.substr(0, hyphen_pos));
            description_part =
                string_utils::trim_ascii_whitespace_copy(working.substr(hyphen_pos + 3));
        } else {
            std::size_t double_colon_pos = working.find("::");
            if (double_colon_pos != std::string::npos && double_colon_pos != 0 &&
                (first_space == std::string::npos || double_colon_pos < first_space)) {
                name_part =
                    string_utils::trim_ascii_whitespace_copy(working.substr(0, double_colon_pos));
                description_part =
                    string_utils::trim_ascii_whitespace_copy(working.substr(double_colon_pos + 2));
            } else {
                std::size_t paren_open = working.find('(');
                if (paren_open != std::string::npos &&
                    (first_space == std::string::npos || paren_open < first_space)) {
                    std::size_t paren_close = working.find(')', paren_open + 1);
                    if (paren_close == std::string::npos) {
                        return std::nullopt;
                    }
                    if (paren_close == paren_open + 1) {
                        return std::nullopt;
                    }

                    unsigned char first_inside =
                        static_cast<unsigned char>(working[paren_open + 1]);
                    if (std::isdigit(first_inside) == 0) {
                        return std::nullopt;
                    }
                    for (std::size_t idx = paren_open + 2; idx < paren_close; ++idx) {
                        unsigned char ch = static_cast<unsigned char>(working[idx]);
                        if (std::isalnum(ch) == 0 && ch != '-') {
                            return std::nullopt;
                        }
                    }

                    name_part = string_utils::trim_ascii_whitespace_copy(
                        working.substr(0, paren_close + 1));
                    std::size_t desc_start = working.find_first_not_of(" \t", paren_close + 1);
                    if (desc_start != std::string::npos) {
                        description_part =
                            string_utils::trim_ascii_whitespace_copy(working.substr(desc_start));
                    } else {
                        description_part.clear();
                    }
                } else {
                    std::string candidate_name;
                    std::string candidate_description;

                    if (first_space == std::string::npos) {
                        candidate_name = working;
                        candidate_description.clear();
                    } else {
                        candidate_name = string_utils::trim_ascii_whitespace_copy(
                            working.substr(0, first_space));
                        candidate_description =
                            string_utils::trim_ascii_whitespace_copy(working.substr(first_space));
                    }

                    auto is_simple_command_name = [](const std::string& name) {
                        if (name.empty()) {
                            return false;
                        }
                        unsigned char first_char = static_cast<unsigned char>(name[0]);
                        if (std::islower(first_char) == 0 && first_char != '_') {
                            return false;
                        }
                        for (char ch : name) {
                            unsigned char uch = static_cast<unsigned char>(ch);
                            if (std::isalpha(uch) != 0 && std::islower(uch) == 0) {
                                return false;
                            }
                            if (std::isalnum(uch) == 0 && ch != '-' && ch != '_') {
                                return false;
                            }
                        }
                        return has_lowercase(name);
                    };

                    if (!is_simple_command_name(candidate_name)) {
                        return std::nullopt;
                    }

                    name_part = candidate_name;
                    description_part = candidate_description;
                }
            }
        }
    }

    if (name_part.empty()) {
        return std::nullopt;
    }

    std::size_t special_pos = name_part.find_first_of(" \t([{:");
    if (special_pos != std::string::npos) {
        name_part = name_part.substr(0, special_pos);
    }

    while (!name_part.empty() &&
           (name_part.back() == ':' || name_part.back() == ';' || name_part.back() == ',')) {
        name_part.pop_back();
    }

    if (name_part.empty()) {
        return std::nullopt;
    }

    // Bullets such as "•" and groff's "o" are not names, even in a locale that classifies the
    // bytes of "•" as letters.
    const auto first = static_cast<unsigned char>(name_part[0]);
    if (name_part.size() < 2 || ((first >= 0x80 || std::isalpha(first) == 0) && first != '_')) {
        return std::nullopt;
    }

    if (!has_lowercase(name_part)) {
        return std::nullopt;
    }

    name_part = normalize_subcommand_token(name_part);

    return std::make_pair(name_part, description_part);
}

void flush_option_state(OptionState& state, std::vector<CompletionEntry>& entries,
                        std::unordered_set<std::string>& seen) {
    if (!state.active || state.names.empty()) {
        return;
    }

    std::string description = sanitize_description(state.description);

    std::vector<std::string> unique_names;
    unique_names.reserve(state.names.size());
    for (const auto& name : state.names) {
        if (!name.empty() && seen.insert("O|" + name).second) {
            unique_names.push_back(name);
        }
    }
    if (unique_names.empty()) {
        state = OptionState{};
        return;
    }

    auto primary_it = std::max_element(unique_names.begin(), unique_names.end(),
                                       [](const std::string& lhs, const std::string& rhs) {
                                           const bool lhs_long = lhs.rfind("--", 0) == 0;
                                           const bool rhs_long = rhs.rfind("--", 0) == 0;
                                           if (lhs_long != rhs_long) {
                                               return !lhs_long;
                                           }
                                           return lhs.size() < rhs.size();
                                       });

    CompletionEntry entry;
    entry.text = primary_it == unique_names.end() ? unique_names.front() : *primary_it;
    entry.description = std::move(description);
    entry.kind = EntryKind::Option;
    entry.value = std::move(state.value);
    entry.repeatable = true;  // Man pages generally do not describe repeatability reliably.

    for (const auto& name : unique_names) {
        if (name != entry.text) {
            entry.aliases.push_back(name);
        }
    }
    entries.push_back(std::move(entry));

    state = OptionState{};
}

void flush_command_state(CommandState& state, std::vector<CompletionEntry>& entries,
                         std::unordered_set<std::string>& seen) {
    if (!state.active || state.name.empty()) {
        return;
    }

    std::string description = sanitize_description(state.description);

    // A description such as "." is not real. A later entry with a real one replaces it.
    auto has_real_description = [](const std::string& text) {
        return std::any_of(text.begin(), text.end(),
                           [](unsigned char ch) { return std::isalnum(ch) != 0; });
    };
    std::string key = "S|" + state.name;
    if (seen.insert(key).second) {
        entries.push_back({state.name, description, EntryKind::Subcommand});
    } else if (has_real_description(description)) {
        auto existing =
            std::find_if(entries.begin(), entries.end(), [&](const CompletionEntry& entry) {
                return entry.kind == EntryKind::Subcommand && entry.text == state.name;
            });
        if (existing != entries.end() && !has_real_description(existing->description)) {
            existing->description = std::move(description);
        }
    }

    state = CommandState{};
}

}  // namespace

std::vector<CompletionEntry> parse_man_text(const std::string& doc_target,
                                            const std::string& man_text) {
    std::vector<CompletionEntry> entries;
    entries.reserve(64);

    std::unordered_set<std::string> seen;
    OptionState option_state;
    CommandState command_state;
    Section section = Section::None;

    const std::vector<std::string> prefixes = build_prefixes(doc_target);
    const std::vector<std::string> lines = split_lines(man_text);

    // Lines indented deeper than an entry's tag are its description. Keep the first paragraph.
    std::optional<std::size_t> entry_indent;
    bool description_open = false;
    // The indent of the previous line when it is wrapped prose.
    std::optional<std::size_t> prose_indent;
    // The indent of the section's first line of text.
    std::optional<std::size_t> section_indent;

    auto is_blank = [&](std::size_t index) {
        return string_utils::trim_ascii_whitespace_copy(lines[index]).empty();
    };

    for (std::size_t index = 0; index < lines.size(); ++index) {
        const std::string& raw_line = lines[index];
        const std::string trimmed_line = string_utils::trim_ascii_whitespace_copy(raw_line);
        if (trimmed_line.empty()) {
            description_open = false;
            prose_indent.reset();
            continue;
        }

        const std::size_t indent = line_indent(raw_line);
        if (entry_indent && indent > *entry_indent) {
            if (description_open) {
                (void)append_description_continuation(
                    option_state.active ? option_state.description : command_state.description,
                    trimmed_line);
            }
            continue;
        }

        flush_option_state(option_state, entries, seen);
        flush_command_state(command_state, entries, seen);
        entry_indent.reset();

        if (is_section_heading(trimmed_line)) {
            section = section_from_heading(trimmed_line);
            prose_indent.reset();
            section_indent.reset();
            continue;
        }
        // Indent 3 is where man renders subsection titles, such as "Main porcelain commands".
        if (!section_indent && indent > 3) {
            section_indent = indent;
        }

        // A line that continues a wrapped sentence is not an entry, even if it starts like one.
        const bool continues_prose = prose_indent && indent >= *prose_indent;
        std::optional<std::size_t> body_column;
        if (index + 1 < lines.size() && !is_blank(index + 1) &&
            line_indent(lines[index + 1]) > indent) {
            body_column = line_indent(lines[index + 1]);
        }
        // "-x" names an option. "- item" is a bullet, which a command list can use.
        const bool starts_with_dash = trimmed_line[0] == '-';
        const bool names_option =
            starts_with_dash && trimmed_line.size() > 1 && trimmed_line[1] != ' ';

        if (!continues_prose && starts_with_dash && section != Section::Commands) {
            std::string tag_line = raw_line;
            // "-a, --all,\n-b" lists more names on the next line at the same indent.
            while (string_utils::trim_right_ascii_whitespace_copy(tag_line).back() == ',' &&
                   index + 1 < lines.size() && !is_blank(index + 1) &&
                   line_indent(lines[index + 1]) == indent) {
                tag_line = string_utils::trim_right_ascii_whitespace_copy(tag_line) + ' ' +
                           string_utils::trim_ascii_whitespace_copy(lines[++index]);
                body_column.reset();  // columns of the joined line no longer match
            }
            auto split = split_option_tag(tag_line, body_column);
            auto parsed = parse_option_spec(split.first);
            if (is_clean_option_spec(split.first) && !parsed.names.empty()) {
                option_state.names = std::move(parsed.names);
                option_state.value = std::move(parsed.value);
                option_state.description = split.second;
                option_state.active = true;
                entry_indent = indent;
                description_open = true;
                prose_indent.reset();
                continue;
            }
        }

        // A command list sits at the section indent. Deeper lines are examples. Options can nest.
        if (!continues_prose && !names_option && section == Section::Commands &&
            indent <= section_indent.value_or(indent)) {
            auto parsed = parse_command_line(prefixes, trimmed_line);
            if (parsed.has_value()) {
                command_state.name = parsed->first;
                command_state.description = parsed->second;
                command_state.active = true;
                if (is_usage_text(command_state.description)) {
                    // "push [-p | --patch] [-q |" is a synopsis that can wrap at the same indent.
                    command_state.description.clear();
                    while (
                        index + 1 < lines.size() && !is_blank(index + 1) &&
                        line_indent(lines[index + 1]) == indent &&
                        is_usage_text(string_utils::trim_ascii_whitespace_copy(lines[index + 1]))) {
                        ++index;
                    }
                }
                entry_indent = indent;
                description_open = true;
                prose_indent.reset();
                continue;
            }
        }

        if (indent > 3 && count_words(trimmed_line) >= 3) {
            prose_indent = indent;
        } else {
            prose_indent.reset();
        }
    }

    flush_option_state(option_state, entries, seen);
    flush_command_state(command_state, entries, seen);

    return entries;
}

namespace {

std::string strip_summary_prefix(const std::string& doc_target, const std::string& line) {
    std::string working = string_utils::trim_ascii_whitespace_copy(line);
    if (working.empty()) {
        return working;
    }

    const std::string patterns[] = {" - ", " \\- ", " \xE2\x80\x94 ", " \xE2\x80\x93 ", " -- "};
    for (const auto& pattern : patterns) {
        std::size_t pos = working.find(pattern);
        if (pos != std::string::npos && pos + pattern.size() < working.size()) {
            std::string candidate = working.substr(pos + pattern.size());
            return sanitize_description(candidate);
        }
    }

    std::size_t hyphen_pos = working.find('-');
    if (hyphen_pos != std::string::npos && hyphen_pos + 1 < working.size()) {
        std::string candidate = working.substr(hyphen_pos + 1);
        while (!candidate.empty() && (candidate.front() == '-' || candidate.front() == ' ' ||
                                      candidate.front() == '\t')) {
            (void)candidate.erase(candidate.begin());
        }
        candidate = string_utils::trim_ascii_whitespace_copy(candidate);
        if (!candidate.empty()) {
            return sanitize_description(candidate);
        }
    }

    if (!doc_target.empty() && working.rfind(doc_target, 0) == 0) {
        std::string candidate =
            string_utils::trim_ascii_whitespace_copy(working.substr(doc_target.size()));
        if (!candidate.empty() && candidate.front() == '-') {
            (void)candidate.erase(candidate.begin());
            candidate = string_utils::trim_ascii_whitespace_copy(candidate);
        }
        if (!candidate.empty()) {
            return sanitize_description(candidate);
        }
    }

    return sanitize_description(working);
}

}  // namespace

std::string extract_command_summary(const std::string& doc_target, const std::string& man_text) {
    if (man_text.empty()) {
        return {};
    }

    std::vector<std::string> lines = split_lines(man_text);
    bool in_name_section = false;
    std::string collected_line;

    for (const auto& raw_line : lines) {
        std::string trimmed_line = string_utils::trim_ascii_whitespace_copy(raw_line);

        if (!in_name_section) {
            if (trimmed_line.empty()) {
                continue;
            }
            std::string upper = string_utils::to_upper_copy(trimmed_line);
            if (upper == "NAME") {
                in_name_section = true;
            }
            continue;
        }

        if (trimmed_line.empty()) {
            if (!collected_line.empty()) {
                break;
            }
            continue;
        }

        if (is_section_heading(trimmed_line)) {
            break;
        }

        if (collected_line.empty()) {
            collected_line = trimmed_line;
        } else {
            collected_line += ' ' + trimmed_line;
        }
    }

    if (collected_line.empty()) {
        return {};
    }

    return strip_summary_prefix(doc_target, collected_line);
}

}  // namespace man_page_parser

/*
  expansion_engine.cpp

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

#include "expansion_engine.h"

#include <dirent.h>
#include <fnmatch.h>
#include <glob.h>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <clocale>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <iterator>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

#include "pattern_matcher.h"
#include "quote_info.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "string_utils.h"

namespace {

// Keep complex syntax and locale-dependent matching with libc.
std::optional<std::vector<std::string>> expand_simple_glob(const std::string& pattern) {
#if defined(DT_UNKNOWN) && defined(DT_DIR) && defined(DT_LNK)
    const auto c_locale = [](int category) {
        const char* locale = std::setlocale(category, nullptr);
        return locale != nullptr &&
               (std::strcmp(locale, "C") == 0 || std::strcmp(locale, "POSIX") == 0);
    };
    if (!c_locale(LC_COLLATE) || !c_locale(LC_CTYPE) ||
        pattern.find_first_of("\\\x1f~") != std::string::npos ||
        std::any_of(pattern.begin(), pattern.end(),
                    [](unsigned char c) { return c == 0 || c >= 128; })) {
        return std::nullopt;
    }
    const size_t slash = pattern.find_last_of('/');
    const std::string prefix = slash == std::string::npos ? "" : pattern.substr(0, slash + 1);
    const std::string component = pattern.substr(prefix.size());
    if (component.empty() || prefix.find_first_of("*?[") != std::string::npos) {
        return std::nullopt;
    }
    // Bracket classes, collation, and caret negation differ between glob and
    // fnmatch on supported platforms. Preserve libc's behavior for those forms.
    for (const char* complex_bracket : {"[^", "[:", "[.", "[="}) {
        if (component.find(complex_bracket) != std::string::npos) {
            return std::nullopt;
        }
    }
    const std::string directory = prefix.empty() ? "." : prefix;
    std::unique_ptr<DIR, decltype(&closedir)> entries(opendir(directory.c_str()), &closedir);
    if (!entries) {
        return std::nullopt;
    }
    std::vector<std::string> matches;
    while (true) {
        errno = 0;
        const dirent* entry = readdir(entries.get());
        if (entry == nullptr) {
            if (errno != 0) {
                return std::nullopt;
            }
            break;
        }
        const std::string name(entry->d_name);
        if (name == "." || name == "..") {
            continue;
        }
        if (std::any_of(name.begin(), name.end(), [](unsigned char c) { return c >= 128; })) {
            return std::nullopt;
        }
        if (fnmatch(component.c_str(), name.c_str(), FNM_PERIOD) != 0) {
            continue;
        }
        matches.push_back(prefix + name);
    }
    std::sort(matches.begin(), matches.end());
    return matches;
#else
    (void)pattern;
    return std::nullopt;
#endif
}

struct GlobComponent {
    std::string text;
    bool is_globstar{false};
    bool has_wildcards{false};
    bool has_extglob{false};
    bool allows_hidden{false};
};

struct ParsedGlobPattern {
    bool absolute{false};
    bool trailing_slash{false};
    bool contains_globstar{false};
    bool contains_extglob{false};
    std::vector<GlobComponent> components;
};

bool component_has_wildcards(const std::string& text) {
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\' && i + 1 < text.size()) {
            ++i;
        } else if (text[i] == '*' || text[i] == '?' || text[i] == '[') {
            return true;
        }
    }
    return false;
}

bool component_has_extglob(const std::string& text) {
    if (!config::extglob_enabled) {
        return false;
    }
    for (size_t i = 0; i + 1 < text.size(); ++i) {
        if (text[i] == '\\' && i + 1 < text.size()) {
            ++i;
            continue;
        }
        if ((text[i] == '?' || text[i] == '*' || text[i] == '+' || text[i] == '@' ||
             text[i] == '!') &&
            text[i + 1] == '(') {
            return true;
        }
    }
    return false;
}

bool is_hidden_name(const std::string& name) {
    return !name.empty() && name[0] == '.';
}

void append_component(ParsedGlobPattern& pattern, std::string component) {
    if (component.empty()) {
        return;
    }
    // adjacent ** components match the same paths as one, and each one multiplies
    // the directory walk, so keep only the first.
    if (component == "**" && !pattern.components.empty() && pattern.components.back().is_globstar) {
        return;
    }
    GlobComponent parsed_component;
    parsed_component.text = std::move(component);
    parsed_component.is_globstar = parsed_component.text == "**";
    parsed_component.has_extglob = component_has_extglob(parsed_component.text);
    parsed_component.has_wildcards = parsed_component.is_globstar ||
                                     component_has_wildcards(parsed_component.text) ||
                                     parsed_component.has_extglob;
    parsed_component.allows_hidden =
        !parsed_component.text.empty() &&
        (parsed_component.text.front() == '.' ||
         (parsed_component.text.size() > 1 && parsed_component.text[0] == '\\' &&
          parsed_component.text[1] == '.'));
    pattern.contains_globstar = pattern.contains_globstar || parsed_component.is_globstar;
    pattern.contains_extglob = pattern.contains_extglob || parsed_component.has_extglob;
    pattern.components.push_back(std::move(parsed_component));
}

std::string preserve_quoted_glob_chars(const std::string& pattern) {
    std::string result;
    result.reserve(pattern.size());
    for (size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] != '\x1f' || i + 1 == pattern.size()) {
            result += pattern[i];
            continue;
        }
        const char quoted = pattern[++i];
        if (quoted == '\x1f') {
            result += quoted;
        } else {
            if (quoted != '/') {
                result += '\\';
            }
            result += quoted;
        }
    }
    return result;
}

ParsedGlobPattern parse_glob_pattern(const std::string& pattern) {
    ParsedGlobPattern parsed;
    if (pattern.empty()) {
        return parsed;
    }

    parsed.absolute = pattern.front() == '/';
    parsed.trailing_slash = pattern.size() > 1 && pattern.back() == '/';

    size_t start_index = parsed.absolute ? 1 : 0;
    std::string current;
    current.reserve(pattern.size());

    for (size_t i = start_index; i < pattern.size(); ++i) {
        char ch = pattern[i];
        if (ch == '/') {
            append_component(parsed, current);
            current.clear();
        } else {
            current.push_back(ch);
        }
    }

    append_component(parsed, current);
    return parsed;
}

std::string format_match_path(const std::filesystem::path& path, bool absolute) {
    std::string value = path.string();
    if (!absolute && value.rfind("./", 0) == 0) {
        (void)value.erase(0, 2);
    }

    if (value.empty()) {
        value = ".";
    }

    return value;
}

bool path_is_directory(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::is_directory(path, ec);
}

void append_match(const std::filesystem::path& path, bool absolute, bool trailing_slash,
                  std::vector<std::string>& matches) {
    std::string formatted = format_match_path(path, absolute);

    if (trailing_slash && (formatted != "/" && (formatted.empty() || formatted.back() != '/'))) {
        formatted.push_back('/');
    }

    matches.push_back(std::move(formatted));
}

struct GlobOptions {
    bool dotglob = false;
    bool nocaseglob = false;
    bool globskipdots = true;
    bool globasciiranges = false;
};

void globstar_recurse(const ParsedGlobPattern& pattern, size_t index,
                      const std::filesystem::path& current_path, std::vector<std::string>& matches,
                      const GlobOptions& opts) {
    if (index >= pattern.components.size()) {
        if (pattern.trailing_slash && !path_is_directory(current_path)) {
            return;
        }
        append_match(current_path, pattern.absolute, pattern.trailing_slash, matches);
        return;
    }

    const auto& component = pattern.components[index];

    if (component.is_globstar) {
        globstar_recurse(pattern, index + 1, current_path, matches, opts);

        if (!path_is_directory(current_path)) {
            return;
        }

        std::error_code iter_ec;
        std::filesystem::directory_iterator dir_it(
            current_path, std::filesystem::directory_options::skip_permission_denied, iter_ec);
        if (iter_ec) {
            return;
        }

        for (const auto& entry : dir_it) {
            std::string name = entry.path().filename().string();
            if (!component.allows_hidden && !opts.dotglob && is_hidden_name(name)) {
                continue;
            }

            std::error_code dir_entry_ec;
            bool is_dir = entry.is_directory(dir_entry_ec);
            if (!is_dir) {
                continue;
            }

            std::error_code symlink_ec;
            bool is_symlink = entry.is_symlink(symlink_ec);

            if (is_symlink && index + 1 < pattern.components.size()) {
                continue;
            }

            if (is_symlink) {
                globstar_recurse(pattern, index + 1, entry.path(), matches, opts);
                continue;
            }

            globstar_recurse(pattern, index, entry.path(), matches, opts);
        }
        return;
    }

    if (!component.has_wildcards) {
        auto next_path = current_path / component.text;
        std::error_code exists_ec;
        if (!std::filesystem::exists(next_path, exists_ec)) {
            return;
        }
        globstar_recurse(pattern, index + 1, next_path, matches, opts);
        return;
    }

    if (!path_is_directory(current_path)) {
        return;
    }

    std::error_code iter_ec;
    std::filesystem::directory_iterator dir_it(
        current_path, std::filesystem::directory_options::skip_permission_denied, iter_ec);
    if (iter_ec) {
        return;
    }

    int fnmatch_flags = opts.dotglob ? 0 : FNM_PERIOD;
#ifdef FNM_CASEFOLD
    if (opts.nocaseglob) {
        fnmatch_flags |= FNM_CASEFOLD;
    }
#endif
    PatternMatcher pattern_matcher;
    auto check_entry = [&](const std::string& name, const std::filesystem::path& entry_path,
                           bool is_dir) {
        if (!component.allows_hidden && !opts.dotglob && is_hidden_name(name)) {
            return;
        }
        bool component_matches = false;
        const bool use_pattern_matcher =
            component.has_extglob ||
            (opts.globasciiranges && component.text.find('[') != std::string::npos);
        if (use_pattern_matcher) {
            if (opts.nocaseglob) {
                component_matches = pattern_matcher.matches_pattern(
                    string_utils::to_lower_copy(name), string_utils::to_lower_copy(component.text));
            } else {
                component_matches = pattern_matcher.matches_pattern(name, component.text);
            }
        } else {
            component_matches = fnmatch(component.text.c_str(), name.c_str(), fnmatch_flags) == 0;
        }
        if (component_matches) {
            if (index + 1 == pattern.components.size()) {
                std::string formatted = format_match_path(entry_path, pattern.absolute);
                if (pattern.trailing_slash) {
                    if (!is_dir) {
                        return;
                    }
                    if (!formatted.empty() && formatted.back() != '/') {
                        formatted.push_back('/');
                    }
                }
                matches.push_back(std::move(formatted));
            } else {
                globstar_recurse(pattern, index + 1, entry_path, matches, opts);
            }
        }
    };

    if (!opts.globskipdots && component.allows_hidden) {
        check_entry(".", current_path / ".", true);
        check_entry("..", current_path / "..", true);
    }

    for (const auto& entry : dir_it) {
        std::string name = entry.path().filename().string();
        std::error_code type_ec;
        const bool is_dir =
            pattern.trailing_slash ? (entry.is_directory(type_ec) && !type_ec) : false;
        check_entry(name, entry.path(), is_dir);
    }
}

std::vector<std::string> expand_globstar_pattern(const ParsedGlobPattern& pattern,
                                                 const GlobOptions& opts = {}) {
    std::vector<std::string> matches;
    std::filesystem::path base =
        pattern.absolute ? std::filesystem::path("/") : std::filesystem::path(".");

    if (pattern.components.empty()) {
        append_match(base, pattern.absolute, pattern.trailing_slash, matches);
        return matches;
    }

    globstar_recurse(pattern, 0, base, matches, opts);
    // sort in the locale's collation order, as glob() and bash do.
    std::sort(matches.begin(), matches.end(), [](const std::string& a, const std::string& b) {
        return std::strcoll(a.c_str(), b.c_str()) < 0;
    });
    (void)matches.erase(std::unique(matches.begin(), matches.end()), matches.end());
    return matches;
}

}  // namespace

ExpansionEngine::ExpansionEngine(Shell* shell) : shell(shell) {
}

std::vector<std::string> ExpansionEngine::expand_braces(const std::string& pattern) {
    std::vector<std::string> result;

    result.reserve(8);

    if (config::is_posix_mode() || (shell && !shell->get_shell_option(ShellOption::BraceExpand))) {
        result.push_back(pattern);
        return result;
    }

    // The tokenizer writes \x1F before an escaped brace. Such a brace is literal.
    const auto brace_at = [&pattern](size_t i, char brace) {
        return pattern[i] == brace && (i == 0 || pattern[i - 1] != '\x1F');
    };
    struct BraceGroup {
        size_t open;
        size_t dots = std::string::npos;
        bool comma = false;
    };
    std::vector<BraceGroup> groups;
    std::optional<BraceGroup> selected;
    size_t close_pos = 0;
    for (size_t pos = 0; pos < pattern.size(); ++pos) {
        if (brace_at(pos, '{')) {
            groups.push_back({pos});
        } else if (!groups.empty()) {
            auto& group = groups.back();
            if (brace_at(pos, '}')) {
                if ((group.comma || group.dots != std::string::npos) &&
                    (!selected || group.open < selected->open)) {
                    selected = group;
                    close_pos = pos;
                }
                groups.pop_back();
                if (groups.empty() && selected) {
                    break;
                }
            } else if (pattern[pos] == ',') {
                group.comma = true;
            } else if (pattern[pos] == '.' && group.dots == std::string::npos &&
                       pos + 1 < pattern.size() && pattern[pos + 1] == '.') {
                group.dots = pos;
            }
        }
    }
    if (!selected || !groups.empty()) {
        result.push_back(pattern);
        return result;
    }

    const size_t open_pos = selected->open;
    std::string prefix = pattern.substr(0, open_pos);
    std::string content = pattern.substr(open_pos + 1, close_pos - open_pos - 1);
    std::string suffix = pattern.substr(close_pos + 1);

    const size_t range_pos = selected->comma ? std::string::npos : selected->dots - open_pos - 1;
    if (range_pos != std::string::npos) {
        std::string start_str = content.substr(0, range_pos);
        std::string range_tail = content.substr(range_pos + 2);
        size_t stride_pos = range_tail.find("..");
        std::string end_str = range_tail.substr(0, stride_pos);
        std::string stride_str =
            stride_pos == std::string::npos ? std::string{} : range_tail.substr(stride_pos + 2);

        auto is_numeric = [](const std::string& str) {
            if (str.empty()) {
                return false;
            }
            size_t start = 0;
            if (str[0] == '-' || str[0] == '+') {
                start = 1;
            }
            if (start >= str.length()) {
                return false;
            }
            auto start_it = str.begin();
            std::advance(start_it, static_cast<std::string::difference_type>(start));
            return std::all_of(start_it, str.end(), [](char c) { return std::isdigit(c); });
        };

        if (stride_pos != std::string::npos &&
            (stride_str.empty() || !is_numeric(stride_str) ||
             range_tail.find("..", stride_pos + 2) != std::string::npos)) {
            result.push_back(pattern);
            return result;
        }

        bool is_numeric_range = is_numeric(start_str) && is_numeric(end_str);

        if (is_numeric_range) {
            int start_int = 0;
            int end_int = 0;
            int stride = 1;
            try {
                start_int = std::stoi(start_str);
                end_int = std::stoi(end_str);
                if (!stride_str.empty()) {
                    stride = std::stoi(stride_str);
                }
            } catch (const std::exception&) {
                result.push_back(pattern);
                return result;
            }
            if (stride == 0) {
                stride = 1;
            }
            stride = std::abs(stride);
            const long long distance =
                std::llabs(static_cast<long long>(end_int) - static_cast<long long>(start_int));
            size_t range_size = static_cast<size_t>(distance / stride) + 1U;
            if (range_size > MAX_EXPANSION_SIZE) {
                result.push_back(pattern);
                return result;
            }
            auto digit_width = [](const std::string& value) {
                size_t offset = (!value.empty() && (value.front() == '-' || value.front() == '+'));
                return value.size() - offset;
            };
            const bool preserve_width =
                (digit_width(start_str) > 1 &&
                 start_str[start_str.front() == '-' || start_str.front() == '+'] == '0') ||
                (digit_width(end_str) > 1 &&
                 end_str[end_str.front() == '-' || end_str.front() == '+'] == '0');
            const size_t numeric_width =
                preserve_width ? std::max(digit_width(start_str), digit_width(end_str)) : 0;
            result.reserve(range_size);
            expand_range(start_int, end_int, prefix, suffix, result, stride, numeric_width);
            return result;
        }

        if (start_str.length() == 1 && end_str.length() == 1 && (std::isalpha(start_str[0]) != 0) &&
            (std::isalpha(end_str[0]) != 0)) {
            char start_char = start_str[0];
            char end_char = end_str[0];

            bool both_lower = std::islower(start_char) && std::islower(end_char);
            bool both_upper = std::isupper(start_char) && std::isupper(end_char);

            if (both_lower || both_upper) {
                int stride = 1;
                if (!stride_str.empty()) {
                    try {
                        stride = std::stoi(stride_str);
                    } catch (const std::exception&) {
                        result.push_back(pattern);
                        return result;
                    }
                }
                if (stride == 0) {
                    stride = 1;
                }
                stride = std::abs(stride);
                int char_diff = end_char - start_char;
                size_t char_range_size = static_cast<size_t>(std::abs(char_diff) / stride) + 1U;
                result.reserve(char_range_size);
                expand_range(start_char, end_char, prefix, suffix, result,
                             static_cast<char>(stride));
                return result;
            }
        }

        result.push_back(pattern);
        return result;
    }

    std::vector<std::string> options;
    size_t start = 0;
    int depth = 0;

    for (size_t i = 0; i <= content.size(); ++i) {
        if (i == content.size() || (content[i] == ',' && depth == 0)) {
            (void)options.emplace_back(content.substr(start, i - start));
            start = i + 1;
        } else if (brace_at(open_pos + 1 + i, '{')) {
            depth++;
        } else if (brace_at(open_pos + 1 + i, '}')) {
            depth--;
        }
    }

    if (options.size() > MAX_EXPANSION_SIZE) {
        result.push_back(pattern);
        return result;
    }

    result.reserve(options.size());

    for (const auto& option : options) {
        std::string combined;
        combined.reserve(prefix.size() + option.size() + suffix.size());
        combined = prefix;
        combined += option;
        combined += suffix;
        expand_and_append_results(combined, result);
    }

    return result;
}

std::vector<std::string> ExpansionEngine::expand_wildcards(const std::string& pattern) {
    std::vector<std::string> result;

    result.reserve(4);

    if (shell != nullptr && shell->get_shell_option(ShellOption::Noglob)) {
        result.push_back(pattern);
        return result;
    }

    bool has_wildcards = false;
    bool has_bracket = false;

    // a ] right after [, [!, or [^ is a member, as in []-], not the end of the set.
    auto has_bracket_wildcard = [&](size_t open_index) {
        size_t first = open_index + 1;
        if (first < pattern.length() && (pattern[first] == '!' || pattern[first] == '^')) {
            ++first;
        }
        if (first < pattern.length() && pattern[first] == ']') {
            ++first;
        }
        for (size_t i = first; i < pattern.length(); ++i) {
            char c = pattern[i];
            if (c == '\x1F' && i + 1 < pattern.length()) {
                ++i;
                continue;
            }
            if (c == ']') {
                return i > open_index + 1;
            }
            if (c == '/') {
                return false;
            }
        }
        return false;
    };

    for (size_t i = 0; i < pattern.length(); ++i) {
        char c = pattern[i];

        if (c == '\x1F' && i + 1 < pattern.length()) {
            i++;
            continue;
        }
        // a backslash from an expansion escapes the next character. a word with only
        // escaped special characters is not a pattern and keeps its backslashes,
        // as in bash and dash.
        if (c == '\\' && i + 1 < pattern.length()) {
            i++;
            continue;
        }

        if (c == '[' && has_bracket_wildcard(i)) {
            has_wildcards = true;
            has_bracket = true;
        } else if (c == '*' || c == '?') {
            has_wildcards = true;
        }
        if (config::extglob_enabled && i + 1 < pattern.length() && pattern[i + 1] == '(' &&
            (c == '+' || c == '@' || c == '!')) {
            has_wildcards = true;
            break;
        }
    }

    std::string unescaped = remove_escape_markers(pattern);
    const std::string matching_pattern = preserve_quoted_glob_chars(pattern);

    if (!has_wildcards) {
        result.push_back(unescaped);
        return result;
    }

    const bool non_posix = !config::is_posix_mode();
    const bool globstar_enabled =
        non_posix && shell != nullptr && shell->get_shell_option(ShellOption::Globstar);
    const bool nullglob_enabled =
        non_posix && shell != nullptr && shell->get_shell_option(ShellOption::Nullglob);
    const bool failglob_enabled =
        non_posix && shell != nullptr && shell->get_shell_option(ShellOption::Failglob);
    const std::string globignore = non_posix && cjsh_env::shell_variable_is_set("GLOBIGNORE")
                                       ? cjsh_env::get_shell_variable_value("GLOBIGNORE")
                                       : std::string{};
    const bool has_globignore = !globignore.empty();
    const bool globasciiranges_enabled =
        non_posix && shell != nullptr && shell->get_shell_option(ShellOption::Globasciiranges);
    const GlobOptions glob_opts{
        has_globignore ||
            (non_posix && shell != nullptr && shell->get_shell_option(ShellOption::Dotglob)),
        non_posix && shell != nullptr && shell->get_shell_option(ShellOption::Nocaseglob),
        has_globignore || !non_posix || shell == nullptr ||
            shell->get_shell_option(ShellOption::Globskipdots),
        globasciiranges_enabled};

    auto finish_no_match = [&]() -> std::vector<std::string> {
        if (failglob_enabled) {
            throw std::runtime_error("no match: " + unescaped);
        }
        if (nullglob_enabled) {
            return {};
        }
        return {std::move(unescaped)};
    };

    auto apply_globignore = [&](std::vector<std::string> candidates) -> std::vector<std::string> {
        if (!has_globignore || candidates.empty()) {
            return candidates;
        }
        std::vector<std::string> ignore_patterns;
        size_t pos = 0;
        while (pos <= globignore.size()) {
            const size_t colon = globignore.find(':', pos);
            const std::string item = globignore.substr(
                pos, colon == std::string::npos ? std::string::npos : colon - pos);
            if (!item.empty()) {
                ignore_patterns.push_back(glob_opts.nocaseglob ? string_utils::to_lower_copy(item)
                                                               : item);
            }
            if (colon == std::string::npos) {
                break;
            }
            pos = colon + 1;
        }
        PatternMatcher matcher;
        std::vector<std::string> filtered;
        filtered.reserve(candidates.size());
        for (auto& candidate : candidates) {
            std::string_view check_view(candidate);
            while (check_view.size() > 1 && check_view.back() == '/') {
                check_view.remove_suffix(1);
            }
            const size_t slash = check_view.find_last_of('/');
            const std::string_view leaf =
                slash == std::string_view::npos ? check_view : check_view.substr(slash + 1);
            if (leaf == "." || leaf == "..") {
                continue;
            }
            const std::string probe =
                glob_opts.nocaseglob ? string_utils::to_lower_copy(candidate) : candidate;
            bool ignored = false;
            for (const auto& pat : ignore_patterns) {
                if (matcher.matches_pattern(probe, pat)) {
                    ignored = true;
                    break;
                }
            }
            if (!ignored) {
                filtered.push_back(std::move(candidate));
            }
        }
        if (filtered.empty()) {
            return finish_no_match();
        }
        return filtered;
    };

    if (globstar_enabled || config::extglob_enabled) {
        ParsedGlobPattern parsed_pattern = parse_glob_pattern(matching_pattern);
        if ((globstar_enabled && parsed_pattern.contains_globstar) ||
            parsed_pattern.contains_extglob) {
            std::vector<std::string> globstar_matches =
                expand_globstar_pattern(parsed_pattern, glob_opts);
            if (!globstar_matches.empty()) {
                return apply_globignore(std::move(globstar_matches));
            }
            return finish_no_match();
        }
    }

    // libc glob on macOS has no [:class:] and reads ^ as a literal. fnmatch has both, so
    // the component walker matches patterns with brackets or Bash glob shopt options.
    if (has_bracket || glob_opts.dotglob || glob_opts.nocaseglob || !glob_opts.globskipdots ||
        has_globignore) {
        std::vector<std::string> matches =
            expand_globstar_pattern(parse_glob_pattern(matching_pattern), glob_opts);
        if (matches.empty()) {
            return finish_no_match();
        }
        return apply_globignore(std::move(matches));
    }

    if (pattern.find('\x1f') == std::string::npos) {
        if (auto matches = expand_simple_glob(matching_pattern)) {
            if (matches->empty()) {
                return finish_no_match();
            }
            return apply_globignore(std::move(*matches));
        }
    }

    glob_t glob_result{};

    // Exclude . and .. from wildcard final components (for example, .*) while
    // keeping explicit literal . or .. components such as dir/. intact.
    auto final_component_of = [](std::string_view path_text) {
        while (path_text.size() > 1 && path_text.back() == '/') {
            path_text.remove_suffix(1);
        }
        const size_t last_slash = path_text.find_last_of('/');
        return last_slash == std::string_view::npos ? path_text : path_text.substr(last_slash + 1);
    };
    const std::string_view final_pattern = final_component_of(matching_pattern);
    const bool filter_dot_entries = final_pattern != "." && final_pattern != ".." &&
                                    final_pattern != "\\." && final_pattern != "\\.\\.";

    int return_value = glob(matching_pattern.c_str(), 0, nullptr, &glob_result);
    if (return_value == 0) {
        result.reserve(glob_result.gl_pathc);
        for (size_t i = 0; i < glob_result.gl_pathc; ++i) {
            const std::string_view entry(glob_result.gl_pathv[i]);
            if (filter_dot_entries) {
                const std::string_view leaf = final_component_of(entry);
                if (leaf == "." || leaf == "..") {
                    continue;
                }
            }
            (void)result.emplace_back(entry);
        }
        if (result.empty()) {
            globfree(&glob_result);
            return finish_no_match();
        }
    } else if (return_value == GLOB_NOMATCH) {
        globfree(&glob_result);
        return finish_no_match();
    }
    // glob can allocate before it fails, so free the result on every return value.
    globfree(&glob_result);

    return result;
}

void ExpansionEngine::expand_and_append_results(const std::string& combined,
                                                std::vector<std::string>& result) {
    std::vector<std::string> expanded_results = expand_braces(combined);
    (void)result.insert(result.end(), std::make_move_iterator(expanded_results.begin()),
                        std::make_move_iterator(expanded_results.end()));
}

template <typename T>
void ExpansionEngine::expand_range(T start, T end, const std::string& prefix,
                                   const std::string& suffix, std::vector<std::string>& result,
                                   T stride, size_t numeric_width) {
    auto append_value = [&](T value) {
        std::string combined;
        if constexpr (std::is_same_v<T, int>) {
            combined.reserve(prefix.size() + 12 + suffix.size());
            combined = prefix;
            if (numeric_width > 0) {
                std::ostringstream formatted;
                if (value < 0) {
                    formatted << '-';
                }
                formatted << std::setw(static_cast<int>(numeric_width)) << std::setfill('0')
                          << std::abs(value);
                combined += formatted.str();
            } else {
                combined += std::to_string(value);
            }
            combined += suffix;
        } else if constexpr (std::is_same_v<T, char>) {
            combined.reserve(prefix.size() + 1 + suffix.size());
            combined = prefix;
            combined.append(1, value);
            (void)combined.append(suffix);
        }
        expand_and_append_results(combined, result);
    };

    if constexpr (std::is_same_v<T, int>) {
        const int magnitude = std::max(1, std::abs(stride));
        if (start <= end) {
            for (T i = start; i <= end;) {
                append_value(i);
                if (i > end - magnitude) {
                    break;
                }
                i += magnitude;
            }
        } else {
            for (T i = start; i >= end;) {
                append_value(i);
                if (i < end + magnitude) {
                    break;
                }
                i -= magnitude;
            }
        }
    } else if constexpr (std::is_same_v<T, char>) {
        const int magnitude = std::max(1, std::abs(static_cast<int>(stride)));
        if (start <= end) {
            for (T c = start; c <= end;) {
                append_value(c);
                if (static_cast<int>(c) > static_cast<int>(end) - magnitude) {
                    break;
                }
                c = static_cast<T>(static_cast<int>(c) + magnitude);
            }
        } else {
            for (T c = start; c >= end;) {
                append_value(c);
                if (static_cast<int>(c) < static_cast<int>(end) + magnitude) {
                    break;
                }
                c = static_cast<T>(static_cast<int>(c) - magnitude);
            }
        }
    }
}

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
#include <sys/stat.h>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <clocale>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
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

// Return the position of the ] that ends the bracket expression at OPEN, or npos.
size_t bracket_end(const std::string& text, size_t open) {
    size_t pos = open + 1;
    if (pos < text.size() && (text[pos] == '!' || text[pos] == '^')) {
        ++pos;
    }
    if (pos < text.size() && text[pos] == ']') {
        ++pos;
    }
    for (; pos < text.size() && text[pos] != ']'; ++pos) {
        if (text[pos] == '\\') {
            ++pos;
        } else if (text[pos] == '[' && pos + 1 < text.size() &&
                   std::string_view(":.=").find(text[pos + 1]) != std::string_view::npos) {
            const size_t close = text.find(std::string{text[pos + 1], ']'}, pos + 2);
            pos = close == std::string::npos ? pos : close + 1;
        }
    }
    return pos < text.size() ? pos : std::string::npos;
}

// Split TEXT at each DELIMITER that is not in a bracket expression, in a pattern group, or after a
// backslash.
std::vector<std::string> split_pattern_list(const std::string& text, char delimiter) {
    std::vector<std::string> items(1);
    size_t depth = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        if (ch == delimiter && depth == 0) {
            items.emplace_back();
            continue;
        }
        size_t length = ch == '\\' && i + 1 < text.size() ? 2 : 1;
        if (ch == '[') {
            const size_t close = bracket_end(text, i);
            length = close == std::string::npos ? 1 : close + 1 - i;
        } else if (ch == '(' && i > 0 && config::extglob_enabled &&
                   std::string_view("?*+@!").find(text[i - 1]) != std::string_view::npos) {
            ++depth;
        } else if (ch == ')' && depth > 0) {
            --depth;
        }
        items.back().append(text, i, length);
        i += length - 1;
    }
    return items;
}

// Match PATH with the components of a GLOBIGNORE pattern. Only a * at the end of the pattern
// matches a slash, as in Bash.
bool path_matches(const PatternMatcher& matcher, const std::string& path,
                  const std::vector<std::string>& components) {
    size_t begin = 0;
    for (size_t i = 0; i < components.size(); ++i) {
        const std::string& component = components[i];
        if (begin > path.size()) {
            return false;
        }
        const bool last = i + 1 == components.size();
        const bool escaped_star = component.size() > 1 && component[component.size() - 2] == '\\';
        const bool rest = last && !component.empty() && component.back() == '*' && !escaped_star;
        // A pattern group with a slash applies to the whole text that is left. A bracket
        // expression cannot match a slash.
        const bool whole = component.find('/') != std::string::npos;
        if (whole && component.find('(') == std::string::npos) {
            return false;
        }
        const size_t end = whole ? path.size() : std::min(path.find('/', begin), path.size());
        if (!matcher.matches_pattern(path.substr(begin, end - begin), component)) {
            return false;
        }
        if (rest) {
            return true;
        }
        begin = end + 1;
    }
    return begin > path.size();
}

struct GlobComponent {
    std::string text;
    // The slashes that follow the component in the pattern.
    std::string after;
    bool is_globstar{false};
    bool repeated{false};  // Stands for adjacent ** components.
    bool has_wildcards{false};
    bool has_extglob{false};
    bool allows_hidden{false};
};

struct ParsedGlobPattern {
    // The slashes that start an absolute pattern.
    std::string root;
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

void append_component(ParsedGlobPattern& pattern, std::string component, std::string after,
                      bool globstar) {
    // adjacent ** components match the same paths as one, and each one multiplies
    // the directory walk, so keep only the first.
    if (globstar && component == "**" && !pattern.components.empty() &&
        pattern.components.back().is_globstar) {
        pattern.components.back().after = std::move(after);
        pattern.components.back().repeated = true;
        return;
    }
    GlobComponent parsed_component;
    parsed_component.text = std::move(component);
    parsed_component.after = std::move(after);
    parsed_component.is_globstar = globstar && parsed_component.text == "**";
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

ParsedGlobPattern parse_glob_pattern(const std::string& pattern, bool globstar) {
    ParsedGlobPattern parsed;
    size_t pos = std::min(pattern.find_first_not_of('/'), pattern.size());
    parsed.root = pattern.substr(0, pos);
    while (pos < pattern.size()) {
        const size_t end = std::min(pattern.find('/', pos), pattern.size());
        const size_t next = std::min(pattern.find_first_not_of('/', end), pattern.size());
        append_component(parsed, pattern.substr(pos, end - pos), pattern.substr(end, next - end),
                         globstar);
        pos = next;
    }
    return parsed;
}

// Remove each backslash that quotes the next character.
std::string remove_pattern_escapes(const std::string& text) {
    std::string result;
    result.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\' && i + 1 < text.size()) {
            ++i;
        }
        result += text[i];
    }
    return result;
}

// True when PATH names a file. A slash at the end of PATH requires a directory.
bool path_exists(const std::string& path) {
    struct stat info{};
    return lstat(path.c_str(), &info) == 0;
}

struct GlobOptions {
    bool dotglob = false;
    bool nocaseglob = false;
    bool globskipdots = true;
    bool globasciiranges = false;
};

// Call VISIT for each entry of the directory HEAD. An empty HEAD is the current directory.
template <typename Visit>
void for_each_entry(const std::string& head, Visit visit) {
    std::error_code error;
    std::filesystem::directory_iterator entries(
        head.empty() ? "." : head, std::filesystem::directory_options::skip_permission_denied,
        error);
    for (; !error && entries != std::filesystem::directory_iterator(); entries.increment(error)) {
        visit(*entries);
    }
}

// Add each file and directory below the directory HEAD. List a symbolic link without a visit of
// its target.
void append_tree(const std::string& head, const GlobComponent& globstar,
                 std::vector<std::string>& matches, const GlobOptions& opts) {
    for_each_entry(head, [&](const std::filesystem::directory_entry& entry) {
        const std::string name = entry.path().filename().string();
        if (!opts.dotglob && is_hidden_name(name)) {
            return;
        }
        std::error_code type_ec;
        const bool is_dir = entry.is_directory(type_ec);
        if (is_dir || globstar.after.empty()) {
            matches.push_back(head + name + globstar.after);
        }
        if (is_dir && !entry.is_symlink(type_ec)) {
            append_tree(head + name + '/', globstar, matches, opts);
        }
    });
}

// Match the components of PATTERN from INDEX. HEAD is the text of the matched components and the
// slashes after them, so each match keeps the slashes of the pattern.
void walk_pattern(const ParsedGlobPattern& pattern, size_t index, const std::string& head,
                  std::vector<std::string>& matches, const GlobOptions& opts) {
    const GlobComponent& component = pattern.components[index];
    const bool last = index + 1 == pattern.components.size();

    if (component.is_globstar && last) {
        std::error_code directory_ec;
        if (!std::filesystem::is_directory(head.empty() ? "." : head, directory_ec)) {
            return;
        }
        // The start directory is a match, except the current directory of a pattern without a
        // prefix. After a literal prefix, it has a slash.
        if (!head.empty()) {
            const bool literal_prefix =
                !component.repeated &&
                std::none_of(pattern.components.begin(), pattern.components.end() - 1,
                             [](const GlobComponent& previous) { return previous.has_wildcards; });
            const size_t slashes = literal_prefix || !component.after.empty()
                                       ? 0
                                       : pattern.components[index - 1].after.size();
            matches.push_back(head.substr(0, head.size() - slashes));
        }
        append_tree(head, component, matches, opts);
        return;
    }

    if (component.is_globstar) {
        walk_pattern(pattern, index + 1, head, matches, opts);
        for_each_entry(head, [&](const std::filesystem::directory_entry& entry) {
            const std::string name = entry.path().filename().string();
            std::error_code type_ec;
            if ((!opts.dotglob && is_hidden_name(name)) || !entry.is_directory(type_ec)) {
                return;
            }
            // The walk does not go below a symbolic link to a directory. After a directory
            // prefix, the link itself is a match, as in bash.
            const bool link = entry.is_symlink(type_ec);
            if (!link || index > 0 || !pattern.root.empty()) {
                walk_pattern(pattern, index + (link ? 1 : 0), head + name + '/', matches, opts);
            }
        });
        return;
    }

    // A match of the last component needs no search permission for its directory, as in bash
    // and dash. A literal name or a slash after the name needs the file itself.
    const auto add = [&](const std::string& name, bool listed) {
        const std::string path = head + name + component.after;
        if (!last) {
            walk_pattern(pattern, index + 1, path, matches, opts);
        } else if ((listed && component.after.empty()) || path_exists(path)) {
            matches.push_back(path);
        }
    };

    if (!component.has_wildcards) {
        add(remove_pattern_escapes(component.text), false);
        return;
    }

    int fnmatch_flags = opts.dotglob ? 0 : FNM_PERIOD;
#ifdef FNM_CASEFOLD
    if (opts.nocaseglob) {
        fnmatch_flags |= FNM_CASEFOLD;
    }
#endif
    PatternMatcher pattern_matcher;
    auto check_entry = [&](const std::string& name) {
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
            add(name, true);
        }
    };

    if (!opts.globskipdots && component.allows_hidden) {
        check_entry(".");
        check_entry("..");
    }
    for_each_entry(head, [&](const std::filesystem::directory_entry& entry) {
        check_entry(entry.path().filename().string());
    });
}

std::vector<std::string> expand_path_pattern(const ParsedGlobPattern& pattern,
                                             const GlobOptions& opts = {}) {
    std::vector<std::string> matches;
    if (pattern.components.empty()) {
        return matches;
    }
    walk_pattern(pattern, 0, pattern.root, matches, opts);
    // sort in the locale's collation order, as bash does.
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
    const auto is_numeric = [](std::string_view str) {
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
        for (size_t i = start; i < str.size(); ++i) {
            if (std::isdigit(static_cast<unsigned char>(str[i])) == 0) {
                return false;
            }
        }
        return true;
    };
    const auto is_valid_range_expr = [&is_numeric](std::string_view content, size_t range_pos) {
        const std::string_view start_str = content.substr(0, range_pos);
        const std::string_view range_tail = content.substr(range_pos + 2);
        const size_t stride_pos = range_tail.find("..");
        const std::string_view end_str =
            stride_pos == std::string_view::npos ? range_tail : range_tail.substr(0, stride_pos);
        const std::string_view stride_str = stride_pos == std::string_view::npos
                                                ? std::string_view{}
                                                : range_tail.substr(stride_pos + 2);
        if (stride_pos != std::string_view::npos &&
            (stride_str.empty() || !is_numeric(stride_str) ||
             range_tail.find("..", stride_pos + 2) != std::string_view::npos)) {
            return false;
        }
        if (is_numeric(start_str) && is_numeric(end_str)) {
            return true;
        }
        if (start_str.size() == 1 && end_str.size() == 1 &&
            std::isalpha(static_cast<unsigned char>(start_str[0])) != 0 &&
            std::isalpha(static_cast<unsigned char>(end_str[0])) != 0) {
            const bool both_lower = std::islower(static_cast<unsigned char>(start_str[0])) != 0 &&
                                    std::islower(static_cast<unsigned char>(end_str[0])) != 0;
            const bool both_upper = std::isupper(static_cast<unsigned char>(start_str[0])) != 0 &&
                                    std::isupper(static_cast<unsigned char>(end_str[0])) != 0;
            return both_lower || both_upper;
        }
        return false;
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
                const bool expandable =
                    group.comma || (group.dots != std::string::npos &&
                                    is_valid_range_expr(std::string_view(pattern).substr(
                                                            group.open + 1, pos - group.open - 1),
                                                        group.dots - group.open - 1));
                if (expandable && (!selected || group.open < selected->open)) {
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
    if (!selected) {
        result.push_back(pattern);
        return result;
    }

    const size_t open_pos = selected->open;
    std::string prefix = pattern.substr(0, open_pos);
    std::string content = pattern.substr(open_pos + 1, close_pos - open_pos - 1);
    std::string suffix = pattern.substr(close_pos + 1);
    std::vector<std::string> expanded_suffixes =
        suffix.empty() ? std::vector<std::string>{std::string{}} : expand_braces(suffix);

    const size_t range_pos = selected->comma ? std::string::npos : selected->dots - open_pos - 1;
    if (range_pos != std::string::npos) {
        std::string start_str = content.substr(0, range_pos);
        std::string range_tail = content.substr(range_pos + 2);
        size_t stride_pos = range_tail.find("..");
        std::string end_str = range_tail.substr(0, stride_pos);
        std::string stride_str =
            stride_pos == std::string::npos ? std::string{} : range_tail.substr(stride_pos + 2);

        if (stride_pos != std::string::npos &&
            (stride_str.empty() || !is_numeric(stride_str) ||
             range_tail.find("..", stride_pos + 2) != std::string::npos)) {
            result.push_back(pattern);
            return result;
        }

        bool is_numeric_range = is_numeric(start_str) && is_numeric(end_str);

        if (is_numeric_range) {
            long long start_value = 0;
            long long end_value = 0;
            long long stride = 1;
            try {
                start_value = std::stoll(start_str);
                end_value = std::stoll(end_str);
                if (!stride_str.empty()) {
                    stride = std::stoll(stride_str);
                }
            } catch (const std::exception&) {
                result.push_back(pattern);
                return result;
            }
            // bash leaves the word unchanged when the step or the distance overflows.
            long long distance = 0;
            if (stride == std::numeric_limits<long long>::min() ||
                __builtin_sub_overflow(end_value, start_value, &distance) ||
                distance < std::numeric_limits<long long>::min() + 3 ||
                distance > std::numeric_limits<long long>::max() - 2) {
                result.push_back(pattern);
                return result;
            }
            if (stride == 0) {
                stride = 1;
            }
            stride = std::llabs(stride);
            size_t range_size = static_cast<size_t>(std::llabs(distance) / stride) + 1U;
            if (range_size > MAX_EXPANSION_SIZE) {
                result.push_back(pattern);
                return result;
            }
            // as in bash, a leading zero pads every value to the longer endpoint, sign included.
            auto zero_padded = [](const std::string& value) {
                const size_t sign = value.front() == '-' ? 1U : 0U;
                return value.size() > sign + 1 && value[sign] == '0';
            };
            const size_t numeric_width = zero_padded(start_str) || zero_padded(end_str)
                                             ? std::max(start_str.size(), end_str.size())
                                             : 0;
            if (!expanded_suffixes.empty() &&
                range_size <= std::numeric_limits<size_t>::max() / expanded_suffixes.size()) {
                result.reserve(range_size * expanded_suffixes.size());
            }
            expand_range(start_value, end_value, prefix, expanded_suffixes, result, stride,
                         numeric_width);
            return result;
        }

        if (start_str.length() == 1 && end_str.length() == 1 && (std::isalpha(start_str[0]) != 0) &&
            (std::isalpha(end_str[0]) != 0)) {
            char start_char = start_str[0];
            char end_char = end_str[0];

            bool both_lower = std::islower(start_char) && std::islower(end_char);
            bool both_upper = std::isupper(start_char) && std::isupper(end_char);

            if (both_lower || both_upper) {
                long long stride = 1;
                if (!stride_str.empty()) {
                    try {
                        stride = std::stoll(stride_str);
                    } catch (const std::exception&) {
                        result.push_back(pattern);
                        return result;
                    }
                }
                if (stride == std::numeric_limits<long long>::min()) {
                    result.push_back(pattern);
                    return result;
                }
                if (stride == 0) {
                    stride = 1;
                }
                stride = std::llabs(stride);
                int char_diff = end_char - start_char;
                size_t char_range_size = static_cast<size_t>(std::abs(char_diff) / stride) + 1U;
                if (!expanded_suffixes.empty() &&
                    char_range_size <=
                        std::numeric_limits<size_t>::max() / expanded_suffixes.size()) {
                    result.reserve(char_range_size * expanded_suffixes.size());
                }
                expand_range(start_char, end_char, prefix, expanded_suffixes, result, stride);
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

    if (!expanded_suffixes.empty() &&
        options.size() <= std::numeric_limits<size_t>::max() / expanded_suffixes.size()) {
        result.reserve(options.size() * expanded_suffixes.size());
    }

    for (const auto& option : options) {
        std::vector<std::string> expanded_options =
            option.empty() ? std::vector<std::string>{std::string{}} : expand_braces(option);
        for (const auto& expanded_option : expanded_options) {
            for (const auto& expanded_suffix : expanded_suffixes) {
                std::string combined;
                combined.reserve(prefix.size() + expanded_option.size() + expanded_suffix.size());
                combined = prefix;
                combined += expanded_option;
                combined += expanded_suffix;
                result.push_back(std::move(combined));
            }
        }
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
    const std::string globignore = non_posix ? cjsh_env::active_globignore() : std::string{};
    const bool has_globignore = !globignore.empty();
    const bool globasciiranges_enabled =
        shell != nullptr && shell->get_shell_option(ShellOption::Globasciiranges);
    const GlobOptions glob_opts{
        non_posix && shell != nullptr && shell->get_shell_option(ShellOption::Dotglob),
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
        std::vector<std::vector<std::string>> ignore_patterns;
        for (const auto& item : split_pattern_list(globignore, ':')) {
            if (!item.empty()) {
                ignore_patterns.push_back(split_pattern_list(
                    glob_opts.nocaseglob ? string_utils::to_lower_copy(item) : item, '/'));
            }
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
            const bool ignored =
                std::any_of(ignore_patterns.begin(), ignore_patterns.end(),
                            [&](const auto& pattern_components) {
                                return path_matches(matcher, probe, pattern_components);
                            });
            if (!ignored) {
                filtered.push_back(std::move(candidate));
            }
        }
        if (filtered.empty()) {
            return finish_no_match();
        }
        return filtered;
    };

    const ParsedGlobPattern parsed = parse_glob_pattern(matching_pattern, globstar_enabled);
    // A pattern without a bracket expression or a glob option can take the read of one
    // directory. The walker matches each other pattern with fnmatch, which has [:class:] and ^.
    const bool simple = !parsed.contains_globstar && !parsed.contains_extglob && !has_bracket &&
                        !glob_opts.dotglob && !glob_opts.nocaseglob && glob_opts.globskipdots &&
                        !has_globignore && pattern.find('\x1f') == std::string::npos;
    if (simple) {
        if (auto matches = expand_simple_glob(matching_pattern)) {
            if (matches->empty()) {
                return finish_no_match();
            }
            return apply_globignore(std::move(*matches));
        }
    }

    std::vector<std::string> matches = expand_path_pattern(parsed, glob_opts);
    if (matches.empty()) {
        return finish_no_match();
    }
    return apply_globignore(std::move(matches));
}

template <typename T>
void ExpansionEngine::expand_range(T start, T end, const std::string& prefix,
                                   const std::vector<std::string>& expanded_suffixes,
                                   std::vector<std::string>& result, long long stride,
                                   size_t numeric_width) {
    auto append_value = [&](T value) {
        std::string token;
        if constexpr (std::is_same_v<T, long long>) {
            token = std::to_string(value);
            if (token.size() < numeric_width) {
                (void)token.insert(value < 0 ? 1U : 0U, numeric_width - token.size(), '0');
            }
        } else if constexpr (std::is_same_v<T, char>) {
            token.assign(1, value);
        }
        for (const auto& suffix : expanded_suffixes) {
            std::string combined;
            combined.reserve(prefix.size() + token.size() + suffix.size());
            combined = prefix;
            combined += token;
            combined += suffix;
            result.push_back(std::move(combined));
        }
    };

    // compare the remaining distance with the step, so no value passes the limits of T.
    const long long magnitude = std::max(1LL, stride);
    if (start <= end) {
        for (long long i = start;; i += magnitude) {
            append_value(static_cast<T>(i));
            if (end - i < magnitude) {
                break;
            }
        }
    } else {
        for (long long i = start;; i -= magnitude) {
            append_value(static_cast<T>(i));
            if (i - end < magnitude) {
                break;
            }
        }
    }
}

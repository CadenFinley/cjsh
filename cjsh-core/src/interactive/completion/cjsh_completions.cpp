/*
  cjsh_completions.cpp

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

#include "cjsh_completions.h"
#include <sys/stat.h>

#include <dirent.h>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <clocale>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <ios>
#include <memory>
#include <numeric>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "bash_readline_commands.h"
#include "builtin.h"
#include "builtins_completions_handler.h"
#include "cjsh_filesystem.h"
#include "command_lookup.h"
#include "completion_context.h"
#include "completion_history.h"
#include "completion_spell.h"
#include "completion_tracker.h"
#include "completion_utils.h"
#include "external_sub_completions.h"
#include "file_snapshot.h"
#include "history_file_utils.h"
#include "interpreter.h"
#include "isocline/isocline.h"
#include "job_control.h"
#include "parser_utils.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "string_utils.h"
#include "syntax_tree.h"
#include "token_constants.h"
#include "word_scanner.h"

namespace {
bool g_completion_case_sensitive = false;
bool g_completion_spell_correction_enabled = true;
bool g_completion_spell_correction_on_enter_enabled = false;
}  // namespace

enum CompletionContext : std::uint8_t {
    CONTEXT_COMMAND,
    CONTEXT_ARGUMENT,
    CONTEXT_PATH
};

namespace {

const char* extract_current_line_prefix(const char* prefix) {
    if (prefix == nullptr) {
        return "";
    }

    const char* last_newline = strrchr(prefix, '\n');
    const char* last_carriage = strrchr(prefix, '\r');
    const char* last_break = last_newline;

    if (last_carriage != nullptr && (last_break == nullptr || last_carriage > last_break)) {
        last_break = last_carriage;
    }

    if (last_break != nullptr) {
        return last_break + 1;
    }

    return prefix;
}

// The start of the body of the innermost command substitution that is open at the
// end of prefix, or npos. An open $(( is not a command substitution.
size_t find_innermost_unclosed_command_substitution_start(const std::string& prefix) {
    const syntax::QuoteMap quotes(prefix);
    const auto& regions = quotes.scan().regions;
    for (auto region = regions.rbegin(); region != regions.rend(); ++region) {
        const size_t body = region->span.begin + 2;
        if (region->kind == syntax::RegionKind::CommandSubstitution && !region->closed &&
            prefix.compare(region->span.begin, 2, "$(") == 0 &&
            (body >= prefix.size() || prefix[body] != '(')) {
            return body;
        }
    }
    return std::string::npos;
}

std::string extract_completion_scope_prefix(const char* prefix) {
    const char* current_line_prefix = extract_current_line_prefix(prefix);
    std::string scoped_prefix = current_line_prefix ? current_line_prefix : "";

    size_t command_substitution_start =
        find_innermost_unclosed_command_substitution_start(scoped_prefix);
    if (command_substitution_start != std::string::npos &&
        command_substitution_start <= scoped_prefix.size()) {
        return scoped_prefix.substr(command_substitution_start);
    }

    return scoped_prefix;
}

bool prepare_prefix_state(ic_completion_env_t* cenv, const char* prefix, std::string& prefix_str,
                          size_t& prefix_len) {
    if (ic_stop_completing(cenv)) {
        return false;
    }
    if (completion_tracker::completion_limit_hit()) {
        return false;
    }

    prefix_str = prefix ? prefix : "";
    prefix_len = prefix_str.length();
    return true;
}

bool decode_history_command_line(const std::string& raw, std::string& decoded) {
    decoded.resize(raw.size() + 1);
    size_t decoded_length = 0;
    if (!ic_history_decode_entry(raw.data(), raw.size(), decoded.data(), decoded.size(),
                                 &decoded_length)) {
        decoded.clear();
        return false;
    }
    decoded.resize(decoded_length);
    return true;
}

bool add_command_completion(ic_completion_env_t* cenv, const std::string& candidate,
                            size_t prefix_len, const char* source) {
    long delete_before = static_cast<long>(prefix_len);
    std::string completion_text = candidate;
    if (completion_text.empty() || completion_text.back() != ' ') {
        completion_text.push_back(' ');
    }
    return completion_tracker::safe_add_completion_prim_with_source(
        cenv, completion_text.c_str(), nullptr, nullptr, source, delete_before, 0);
}

constexpr int kHistoryCompletionHiddenExitCode = 127;

bool add_path_completion(ic_completion_env_t* cenv, const char* source, long delete_before,
                         const std::string& completion_suffix, long delete_after = 0) {
    return completion_tracker::safe_add_completion_prim_with_source(
        cenv, completion_suffix.c_str(), nullptr, nullptr, source, delete_before, delete_after);
}

void determine_directory_target(const std::string& path, bool treat_as_directory,
                                std::filesystem::path& dir_path, std::string& match_prefix) {
    namespace fs = std::filesystem;
    if (treat_as_directory || path.empty() || path.back() == '/') {
        dir_path = path.empty() ? fs::path(".") : fs::path(path);
        match_prefix.clear();
        return;
    }
    size_t last_slash = path.find_last_of('/');
    if (last_slash != std::string::npos) {
        std::string directory_part = path.substr(0, last_slash);
        if (directory_part.empty()) {
            directory_part = "/";
        }
        dir_path = directory_part;
        match_prefix = path.substr(last_slash + 1);
    } else {
        dir_path = ".";
        match_prefix = path;
    }
}

bool has_shebang_line(const std::filesystem::path& path) {
    // A directory snapshot cannot detect an edit to an existing script.
    struct CachedShebang {
        cjsh_filesystem::FileSnapshot snapshot;
        bool script;
    };
    static std::unordered_map<ino_t, CachedShebang> cache;
    const auto snapshot = cjsh_filesystem::FileSnapshot::read(path);
    if (snapshot.error != 0 || !S_ISREG(snapshot.info.st_mode) || snapshot.info.st_size < 2) {
        return false;
    }
    const auto inode = snapshot.info.st_ino;
    const auto found = cache.find(inode);
    if (found != cache.end() && found->second.snapshot.can_reuse_cached_data(snapshot)) {
        return found->second.script;
    }

    std::ifstream file(path, std::ios::in | std::ios::binary);
    char prefix[2];
    if (!file.read(prefix, sizeof(prefix))) {
        return false;
    }
    const bool script = prefix[0] == '#' && prefix[1] == '!';
    if (cache.size() >= 8192 && found == cache.end()) {
        cache.erase(cache.begin());
    }
    cache[inode] = {snapshot, script};
    return script;
}

struct CompletionEntry {
    std::string filename;
    std::string sort_key;
    bool directory = false;
    bool runnable = false;
    const char* source = "file";

    int priority() const {
        return runnable ? 0 : directory ? 1 : 2;
    }
};

bool emit_file_completion(ic_completion_env_t* cenv, const CompletionEntry& entry,
                          const std::string& raw_word) {
    if (ic_stop_completing(cenv) || completion_tracker::completion_limit_hit()) {
        return false;
    }
    const auto completed =
        completion_utils::complete_path_component(raw_word, entry.filename, entry.directory);
    // Quote pairing in the editor can leave the closing quote after the cursor. Reuse it.
    long cursor = 0;
    const char* input = ic_completion_input(cenv, &cursor);
    const bool reuse_quote = completed.closing_quote != 0 && input != nullptr && cursor >= 0 &&
                             static_cast<size_t>(cursor) < std::strlen(input) &&
                             input[cursor] == completed.closing_quote;
    return add_path_completion(cenv, entry.source, completed.delete_before, completed.text,
                               reuse_quote ? 1 : 0) &&
           !ic_stop_completing(cenv);
}

enum class CompletionInspection : std::uint8_t {
    TypeOnly,
    Source,
    RunnableAndSource
};

CompletionEntry inspect_completion_entry(const std::filesystem::directory_entry& entry,
                                         CompletionInspection inspection) {
    namespace fs = std::filesystem;
    CompletionEntry result;
    std::error_code ec;
    const auto status = entry.status(ec);
    if (ec) {
        return result;
    }
    result.directory = fs::is_directory(status);
    if (result.directory) {
        result.source = "directory";
    } else if (inspection != CompletionInspection::TypeOnly && fs::is_regular_file(status)) {
        constexpr auto exec_mask =
            fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec;
        const bool executable = (status.permissions() & exec_mask) != fs::perms::none;
        const bool check_runnable = inspection != CompletionInspection::Source;
        const bool script = (executable || check_runnable) && has_shebang_line(entry.path());
        result.runnable = executable || script;
        if (executable) {
            result.source = script ? "executable script" : "executable binary";
        }
    }
    return result;
}

template <typename Container, typename Extractor>
void process_command_candidates(
    ic_completion_env_t* cenv, const Container& container, const std::string& prefix,
    size_t prefix_len, const char* source, Extractor extractor,
    const std::function<bool(const std::string&)>& filter = {},
    const std::function<std::string(const std::string&)>& source_provider = {}) {
    std::vector<std::string> candidates;
    for (const auto& item : container) {
        std::string candidate = extractor(item);
        if (completion_utils::matches_completion_prefix(candidate, prefix)) {
            candidates.push_back(std::move(candidate));
        }
    }
    std::stable_partition(candidates.begin(), candidates.end(), [&](const std::string& candidate) {
        return completion_tracker::is_completion_preferred(candidate.c_str(), prefix_len);
    });
    for (const auto& candidate : candidates) {
        if (completion_tracker::completion_limit_hit()) {
            return;
        }
        if (ic_stop_completing(cenv)) {
            return;
        }
        if (filter && !filter(candidate)) {
            continue;
        }
        const char* source_ptr = source;
        std::string dynamic_source;
        if (source_provider) {
            dynamic_source = source_provider(candidate);
            if (!dynamic_source.empty()) {
                source_ptr = dynamic_source.c_str();
            }
        }
        if (!add_command_completion(cenv, candidate, prefix_len, source_ptr)) {
            return;
        }
        if (ic_stop_completing(cenv)) {
            return;
        }
    }
}

// Names in recently listed directories. Reuse requires a valid snapshot.
struct DirectoryListing {
    cjsh_filesystem::FileSnapshot snapshot;
    std::string locale;
    std::vector<std::string> names;
    // The readdir d_type of each name. DT_LNK and DT_UNKNOWN need a stat to find the type.
    std::vector<unsigned char> types;
    // Lowercase names with their positions, sorted, to find prefix matches quickly.
    std::vector<std::pair<std::string, size_t>> sorted_keys;

    // Return the positions of names that can match `prefix`, in directory order.
    std::vector<size_t> candidates(const std::string& prefix) const {
        std::vector<size_t> result;
        if (prefix.empty()) {
            result.resize(names.size());
            std::iota(result.begin(), result.end(), size_t{0});
            return result;
        }
        const std::string key = string_utils::to_lower_copy(prefix);
        auto it = std::lower_bound(
            sorted_keys.begin(), sorted_keys.end(), key,
            [](const auto& entry, const std::string& value) { return entry.first < value; });
        for (; it != sorted_keys.end() && it->first.compare(0, key.size(), key) == 0; ++it) {
            result.push_back(it->second);
        }
        std::sort(result.begin(), result.end());
        return result;
    }
};

const DirectoryListing* list_directory(const std::filesystem::path& dir_path) {
    constexpr size_t max_listings = 8;
    static std::unordered_map<std::string, DirectoryListing> listings;
    const auto snapshot = cjsh_filesystem::FileSnapshot::read(dir_path);
    const auto found = listings.find(dir_path.string());
    const char* locale = std::setlocale(LC_CTYPE, nullptr);
    if (found != listings.end() && locale != nullptr && found->second.locale == locale &&
        found->second.snapshot.error == 0 &&
        found->second.snapshot.can_reuse_cached_data(snapshot)) {
        return &found->second;
    }
    std::unique_ptr<DIR, decltype(&closedir)> directory(opendir(dir_path.c_str()), &closedir);
    if (!directory) {
        return nullptr;
    }
    DirectoryListing listing{snapshot, locale != nullptr ? locale : "", {}, {}, {}};
    const int directory_fd = dirfd(directory.get());
    listing.snapshot.error =
        directory_fd >= 0 && fstat(directory_fd, &listing.snapshot.info) == 0 ? 0 : errno;
    for (;;) {
        errno = 0;
        const dirent* entry = readdir(directory.get());
        if (entry == nullptr) {
            if (errno != 0) {
                listing.snapshot.error = errno;
            }
            break;
        }
        const std::string_view name(entry->d_name);
        if (name == "." || name == "..") {
            continue;
        }
        listing.names.emplace_back(name);
        listing.types.push_back(entry->d_type);
        listing.sorted_keys.emplace_back(string_utils::to_lower_copy(listing.names.back()),
                                         listing.names.size() - 1);
    }
    std::sort(listing.sorted_keys.begin(), listing.sorted_keys.end());
    if (listings.size() >= max_listings) {
        listings.clear();
    }
    return &(listings[dir_path.string()] = std::move(listing));
}

bool iterate_directory_entries(ic_completion_env_t* cenv, const std::filesystem::path& dir_path,
                               const std::string& match_prefix, const std::string& raw_word,
                               bool directories_only, bool skip_hidden_without_prefix,
                               bool restrict_to_executables = false,
                               bool prioritize_runnable_entries = false) {
    namespace fs = std::filesystem;
    const auto* listing = list_directory(dir_path);
    if (listing == nullptr) {
        return true;
    }

    auto emit_completion = [&](const CompletionEntry& entry) {
        return emit_file_completion(cenv, entry, raw_word);
    };

    std::vector<CompletionEntry> deferred_entries;
    if (prioritize_runnable_entries) {
        deferred_entries.reserve(32);
    }
    const auto inspection = directories_only ? CompletionInspection::TypeOnly
                            : restrict_to_executables || prioritize_runnable_entries
                                ? CompletionInspection::RunnableAndSource
                                : CompletionInspection::Source;
    for (const size_t index : listing->candidates(match_prefix)) {
        const std::string& filename = listing->names[index];
        const unsigned char type = listing->types[index];
        // Only a directory, a symlink, or an unknown type can be a directory.
        if ((directories_only && type != DT_DIR && type != DT_LNK && type != DT_UNKNOWN) ||
            filename.empty() ||
            (skip_hidden_without_prefix && match_prefix.empty() && filename[0] == '.') ||
            (!match_prefix.empty() &&
             !completion_utils::matches_completion_prefix(filename, match_prefix))) {
            continue;
        }
        if (ic_stop_completing(cenv) || completion_tracker::completion_limit_hit()) {
            return false;
        }

        CompletionEntry entry;
        if (type == DT_DIR) {
            // A directory needs no stat: completion uses only its type.
            entry.directory = true;
            entry.source = "directory";
        } else {
            std::error_code ec;
            const fs::directory_entry directory_entry(dir_path / filename, ec);
            if (ec) {
                continue;
            }
            entry = inspect_completion_entry(directory_entry, inspection);
        }
        if ((directories_only && !entry.directory) ||
            (restrict_to_executables && !entry.directory && !entry.runnable)) {
            continue;
        }
        entry.filename = filename;
        if (prioritize_runnable_entries) {
            entry.sort_key = g_completion_case_sensitive
                                 ? entry.filename
                                 : completion_utils::normalize_for_comparison(entry.filename);
            deferred_entries.push_back(std::move(entry));
        } else if (!emit_completion(entry)) {
            return false;
        }
    }

    std::sort(deferred_entries.begin(), deferred_entries.end(),
              [](const CompletionEntry& lhs, const CompletionEntry& rhs) {
                  if (lhs.priority() != rhs.priority()) {
                      return lhs.priority() < rhs.priority();
                  }
                  return lhs.sort_key == rhs.sort_key ? lhs.filename < rhs.filename
                                                      : lhs.sort_key < rhs.sort_key;
              });
    return std::all_of(deferred_entries.begin(), deferred_entries.end(), emit_completion);
}

std::vector<std::string> collect_map_keys(
    const std::unordered_map<std::string, std::string>& values) {
    std::vector<std::string> keys;
    keys.reserve(values.size());
    for (const auto& entry : values) {
        keys.push_back(entry.first);
    }
    return keys;
}

std::function<std::string(const std::string&)> make_map_source_provider(
    const std::unordered_map<std::string, std::string>* values) {
    return [values](const std::string& name) -> std::string {
        if (values == nullptr) {
            return {};
        }
        auto it = values->find(name);
        if (it == values->end()) {
            return {};
        }
        return it->second;
    };
}

std::string builtin_summary_for_command(const std::string& cmd) {
    return builtin_completions::get_builtin_summary(cmd);
}

void add_builtin_command_candidates(ic_completion_env_t* cenv,
                                    const std::vector<std::string>& builtin_cmds,
                                    const std::string& prefix, size_t prefix_len) {
    process_command_candidates(
        cenv, builtin_cmds, prefix, prefix_len, "builtin",
        [](const std::string& value) { return value; }, std::function<bool(const std::string&)>{},
        builtin_summary_for_command);
}

struct CommandCompletionSources {
    std::vector<std::string> builtin_cmds;
    std::vector<std::string> function_names;
    std::vector<std::string> alias_names;
    std::vector<std::string> abbreviation_names;
    std::vector<std::string> executables_in_path;
    const std::unordered_map<std::string, std::string>* alias_map = nullptr;
    const std::unordered_map<std::string, std::string>* abbreviation_map = nullptr;
};

CommandCompletionSources collect_command_completion_sources(std::string_view path_prefix = {},
                                                            bool filter_path_by_prefix = false) {
    CommandCompletionSources sources;
    if (shell && (shell->get_builtins() != nullptr)) {
        sources.builtin_cmds = shell->get_builtins()->get_builtin_commands();
    }

    if (shell && (shell->get_interpreter() != nullptr)) {
        sources.function_names = shell->get_interpreter()->get_function_names();
    }

    if (shell) {
        sources.alias_map = &shell->get_aliases();
        sources.alias_names = collect_map_keys(*sources.alias_map);

        sources.abbreviation_map = &shell->get_abbreviations();
        sources.abbreviation_names = collect_map_keys(*sources.abbreviation_map);
    }

    if (filter_path_by_prefix && !path_prefix.empty()) {
        sources.executables_in_path = cjsh_filesystem::get_path_completion_candidates_with_prefix(
            path_prefix, g_completion_case_sensitive);
    } else {
        sources.executables_in_path = cjsh_filesystem::get_path_completion_candidates();
    }

    return sources;
}

bool command_resolution_is_unknown(const std::string& token) {
    if (token.empty()) {
        return false;
    }

    // Assignments occupy command position syntactically, but are not commands. In particular,
    // multiline input commonly starts a continuation line with an assignment such as `i=2`.
    // Do not compare those tokens with command names for spell correction.
    if (looks_like_assignment(token)) {
        return false;
    }

    // This is an existence query, not a request for every resolution (as in
    // `type -a`). A known shell command needs no filesystem work, particularly
    // no interactive PATH index rebuild on each argument-completion request.
    const auto resolution = command_lookup::resolve_command(token, shell.get());
    if (resolution.is_keyword || resolution.is_builtin || resolution.has_alias ||
        resolution.has_function) {
        return false;
    }

    if (command_lookup::should_auto_cd_token(token, shell.get())) {
        return false;
    }

    return cjsh_filesystem::find_executable_in_path(token).empty();
}

bool cursor_is_inside_known_command(const char* input, long cursor,
                                    const completion_context::CommandLineContext& context) {
    if (input == nullptr || cursor < 0 || !context.cursor_in_command_position ||
        context.current_raw_prefix.empty()) {
        return false;
    }

    const std::string_view full_input(input);
    const auto position = static_cast<std::size_t>(cursor);
    if (position >= full_input.size() || context.current_raw_prefix.size() > position) {
        return false;
    }

    // Completion uses a prefix scoped to the current command. Inspect the rest
    // of that word before treating a prefix such as t|hen as unfinished input.
    const std::size_t start = position - context.current_raw_prefix.size();
    const syntax::QuoteMap quotes(full_input.substr(start));
    std::size_t end = start;
    for (; end < full_input.size(); ++end) {
        const char ch = full_input[end];
        if (!quotes.quoted(end - start) && (std::isspace(static_cast<unsigned char>(ch)) != 0 ||
                                            std::strchr("|&;()<>", ch) != nullptr)) {
            break;
        }
    }

    // A word that reaches the end of the input inside a quote or escape is unfinished.
    if (end <= position || (end == full_input.size() && quotes.quoted(end - start))) {
        return false;
    }
    const std::string word =
        completion_utils::unquote_path(std::string(full_input.substr(start, end - start)));
    return !command_resolution_is_unknown(word);
}

void add_command_spell_corrections(ic_completion_env_t* cenv,
                                   const CommandCompletionSources& sources,
                                   const std::string& normalized_prefix,
                                   size_t delete_before_length, bool high_confidence_only = false) {
    if ((!high_confidence_only && ic_has_completions(cenv)) ||
        !g_completion_spell_correction_enabled) {
        return;
    }

    if (!completion_spell::should_consider_spell_correction(normalized_prefix)) {
        return;
    }

    std::unordered_map<std::string, completion_spell::SpellCorrectionMatch> spell_matches;

    completion_spell::collect_spell_correction_candidates(
        sources.builtin_cmds, [](const std::string& value) { return value; },
        std::function<bool(const std::string&)>{}, normalized_prefix, spell_matches,
        high_confidence_only);

    completion_spell::collect_spell_correction_candidates(
        sources.function_names, [](const std::string& value) { return value; },
        std::function<bool(const std::string&)>{}, normalized_prefix, spell_matches,
        high_confidence_only);

    completion_spell::collect_spell_correction_candidates(
        sources.alias_names, [](const std::string& value) { return value; },
        std::function<bool(const std::string&)>{}, normalized_prefix, spell_matches,
        high_confidence_only);

    completion_spell::collect_spell_correction_candidates(
        sources.abbreviation_names, [](const std::string& value) { return value; },
        std::function<bool(const std::string&)>{}, normalized_prefix, spell_matches,
        high_confidence_only);

    // Rank PATH names before the executable check. Only the names that can be shown cost a
    // lookup. A shell command stays valid when a nonexecutable PATH file has the same name.
    auto matches = spell_matches;
    completion_spell::collect_spell_correction_candidates(
        sources.executables_in_path, [](const std::string& value) { return value; },
        std::function<bool(const std::string&)>{}, normalized_prefix, matches,
        high_confidence_only);

    if (!matches.empty()) {
        completion_spell::add_spell_correction_matches(
            cenv, matches, delete_before_length, [&](const std::string& candidate) {
                return spell_matches.count(candidate) != 0 ||
                       !cjsh_filesystem::find_executable_in_path(candidate).empty();
            });
    }
}

void add_command_name_completions(ic_completion_env_t* cenv,
                                  const CommandCompletionSources& sources,
                                  const std::string& prefix, size_t delete_before_length,
                                  bool allow_spell_corrections = true) {
    std::string normalized_prefix;
    const bool should_offer_spell_corrections =
        allow_spell_corrections && command_resolution_is_unknown(prefix);
    if (should_offer_spell_corrections) {
        normalized_prefix = completion_utils::normalize_for_comparison(prefix);
        add_command_spell_corrections(cenv, sources, normalized_prefix, delete_before_length, true);
    }

    if (completion_tracker::completion_limit_hit() || ic_stop_completing(cenv)) {
        return;
    }

    // Start at most one documentation reader for each Tab. Later Tabs fill in the rest.
    size_t summary_fetch_budget = 1;
    auto system_summary_provider = [&](const std::string& cmd) -> std::string {
        std::string summary = get_command_summary(cmd, false);
        if (!summary.empty()) {
            return summary;
        }
        if (ic_completion_is_hint(cenv) || !config::completion_learning_enabled ||
            summary_fetch_budget == 0) {
            return {};
        }
        --summary_fetch_budget;
        return get_command_summary(cmd, true, cenv);
    };

    struct CandidateGroup {
        const std::vector<std::string>& names;
        const char* source;
        std::function<bool(const std::string&)> filter;
        std::function<std::string(const std::string&)> describe;
    };
    const CandidateGroup groups[] = {
        {sources.builtin_cmds, "builtin", {}, builtin_summary_for_command},
        {command_lookup::shell_control_structure_keywords(),
         "control structure",
         {},
         builtin_summary_for_command},
        {sources.function_names, "function", {}, {}},
        {sources.alias_names, "alias", {}, make_map_source_provider(sources.alias_map)},
        {sources.abbreviation_names,
         "abbreviation",
         {},
         make_map_source_provider(sources.abbreviation_map)},
        {sources.executables_in_path, "system installed command",
         [](const std::string& candidate) {
             return !cjsh_filesystem::find_executable_in_path(candidate).empty();
         },
         system_summary_provider},
    };
    struct Candidate {
        const std::string* name;
        const CandidateGroup* group;
        std::string sort_key;
        bool preferred;
        size_t index;
    };
    std::vector<Candidate> candidates;
    for (const auto& group : groups) {
        for (const auto& name : group.names) {
            if (completion_utils::matches_completion_prefix(name, prefix)) {
                candidates.push_back({&name, &group,
                                      completion_utils::normalize_for_comparison(name),
                                      completion_tracker::is_completion_preferred(
                                          name.c_str(), delete_before_length),
                                      candidates.size()});
            }
        }
    }
    // A two-result hint must see the same leading candidates as a full menu. The index
    // keeps source precedence when the same name occurs twice, as a stable sort would.
    const auto ranks_before = [](const Candidate& lhs, const Candidate& rhs) {
        if (lhs.preferred != rhs.preferred) {
            return lhs.preferred;
        }
        if (lhs.name->size() != rhs.name->size()) {
            return lhs.name->size() < rhs.name->size();
        }
        if (lhs.sort_key != rhs.sort_key) {
            return lhs.sort_key < rhs.sort_key;
        }
        if (*lhs.name != *rhs.name) {
            return *lhs.name < *rhs.name;
        }
        return lhs.index < rhs.index;
    };
    // Rank in blocks that double in size, so a short hint does not sort every match.
    size_t ranked = 0;
    for (size_t i = 0; i < candidates.size(); ++i) {
        if (completion_tracker::completion_limit_hit() || ic_stop_completing(cenv)) {
            break;
        }
        if (i == ranked) {
            ranked = std::min(candidates.size(), std::max<size_t>(16, ranked * 2));
            std::partial_sort(candidates.begin() + static_cast<std::ptrdiff_t>(i),
                              candidates.begin() + static_cast<std::ptrdiff_t>(ranked),
                              candidates.end(), ranks_before);
        }
        const auto& candidate = candidates[i];
        const auto& group = *candidate.group;
        const auto& name = *candidate.name;
        // Validate only candidates we can emit; ranking must not stat every
        // PATH entry or fetch documentation for entries beyond the limit.
        if (group.filter && !group.filter(name)) {
            continue;
        }
        const std::string description = group.describe ? group.describe(name) : std::string{};
        const char* source = description.empty() ? group.source : description.c_str();
        if (!add_command_completion(cenv, name, delete_before_length, source)) {
            break;
        }
    }

    if (should_offer_spell_corrections) {
        add_command_spell_corrections(cenv, sources, normalized_prefix, delete_before_length);
    }
}

bool add_split_unknown_command_completions(ic_completion_env_t* cenv,
                                           const std::vector<std::string>& tokens,
                                           bool ends_with_space, const std::string& full_prefix) {
    if (cenv == nullptr || ends_with_space || tokens.size() != 2 || ic_stop_completing(cenv) ||
        completion_tracker::completion_limit_hit()) {
        return false;
    }

    const std::string& first_token = tokens[0];
    const std::string& second_token = tokens[1];
    if (!command_lookup::token_allows_split_command_merge(first_token) ||
        !command_lookup::token_allows_split_command_merge(second_token)) {
        return false;
    }

    if (!command_resolution_is_unknown(first_token) ||
        !command_resolution_is_unknown(second_token)) {
        return false;
    }

    std::string merged_prefix = first_token + second_token;
    if (merged_prefix.empty()) {
        return false;
    }

    auto sources = collect_command_completion_sources();
    add_command_name_completions(cenv, sources, merged_prefix, full_prefix.length(), false);
    return ic_has_completions(cenv);
}

bool is_valid_variable_completion_prefix(const std::string& prefix) {
    return std::all_of(prefix.begin(), prefix.end(), [](char ch) {
        unsigned char uch = static_cast<unsigned char>(ch);
        return std::isalnum(uch) != 0 || ch == '_' || ch == '?' || ch == '$' || ch == '#' ||
               ch == '*' || ch == '@' || ch == '!';
    });
}

bool find_last_expandable_dollar(const std::string& token, bool& braced, size_t& var_start) {
    const syntax::QuoteMap quotes(token);
    size_t last_dollar = std::string::npos;
    bool last_braced = false;
    size_t last_var_start = std::string::npos;

    for (size_t i = 0; i < token.size(); ++i) {
        const syntax::Quote quote = quotes.quote(i);
        if (token[i] == '$' && !quotes.mark(i) && !quotes.escaped(i) &&
            quote != syntax::Quote::Single && quote != syntax::Quote::DollarSingle) {
            last_dollar = i;
            last_braced = (i + 1 < token.size() && token[i + 1] == '{');
            last_var_start = last_braced ? i + 2 : i + 1;
        }
    }

    if (last_dollar == std::string::npos) {
        return false;
    }

    braced = last_braced;
    var_start = last_var_start;
    return true;
}

bool add_variable_completions(ic_completion_env_t* cenv, const std::string& prefix) {
    if (ic_stop_completing(cenv) || completion_tracker::completion_limit_hit()) {
        return false;
    }

    size_t last_space = completion_utils::find_last_unquoted_space(prefix);
    std::string token_prefix =
        (last_space == std::string::npos) ? prefix : prefix.substr(last_space + 1);

    if (token_prefix.empty()) {
        return false;
    }

    bool braced = false;
    size_t var_start = std::string::npos;
    if (!find_last_expandable_dollar(token_prefix, braced, var_start)) {
        return false;
    }

    if (var_start > token_prefix.size()) {
        return false;
    }

    std::string var_prefix = token_prefix.substr(var_start);
    if (var_prefix.find('}') != std::string::npos) {
        return false;
    }

    if (!is_valid_variable_completion_prefix(var_prefix)) {
        return false;
    }

    std::unordered_set<std::string> candidates;
    if (shell && shell->get_interpreter()) {
        auto names = shell->get_interpreter()->get_variable_manager().get_variable_names();
        candidates.insert(names.begin(), names.end());
    } else {
        const auto& env_vars = cjsh_env::env_vars();
        for (const auto& entry : env_vars) {
            (void)candidates.insert(entry.first);
        }
    }

    static const char* kSpecialVars[] = {"?", "$", "#", "*", "@", "!", "0"};
    for (const char* var_name : kSpecialVars) {
        (void)candidates.insert(var_name);
    }

    if (candidates.empty()) {
        return false;
    }

    std::vector<std::string> ordered_candidates(candidates.begin(), candidates.end());
    auto build_sort_key = [](const std::string& value) {
        return g_completion_case_sensitive ? value
                                           : completion_utils::normalize_for_comparison(value);
    };
    std::sort(ordered_candidates.begin(), ordered_candidates.end(),
              [&](const std::string& lhs, const std::string& rhs) {
                  std::string lhs_key = build_sort_key(lhs);
                  std::string rhs_key = build_sort_key(rhs);
                  if (lhs_key == rhs_key) {
                      return lhs < rhs;
                  }
                  return lhs_key < rhs_key;
              });

    long delete_before = static_cast<long>(var_prefix.size());
    bool added = false;

    for (const auto& name : ordered_candidates) {
        if (completion_tracker::completion_limit_hit() || ic_stop_completing(cenv)) {
            break;
        }

        if (!completion_utils::matches_completion_prefix(name, var_prefix)) {
            continue;
        }

        std::string completion_text = name;
        if (braced) {
            completion_text += '}';
        }

        if (!completion_tracker::safe_add_completion_prim_with_source(
                cenv, completion_text.c_str(), nullptr, nullptr, "variable", delete_before, 0)) {
            break;
        }
        added = true;
    }

    return added;
}

// With the option hostcomplete, complete the host name after the last @ of the word.
void add_host_completions(ic_completion_env_t* cenv, const std::string& prefix) {
    if (!config::is_bash_mode() || !shell || !shell->get_shell_option(ShellOption::Hostcomplete)) {
        return;
    }
    const size_t space = completion_utils::find_last_unquoted_space(prefix);
    const size_t at = prefix.rfind('@');
    if (at == std::string::npos || (space != std::string::npos && at < space) ||
        prefix.find('/', at) != std::string::npos) {
        return;
    }
    const std::string word = prefix.substr(at + 1);
    std::vector<std::string> hosts;
    collect_host_completions(word, hosts);
    for (const auto& host : hosts) {
        if (ic_stop_completing(cenv) ||
            !completion_tracker::safe_add_completion_prim_with_source(
                cenv, host.c_str(), nullptr, nullptr, "host", static_cast<long>(word.size()), 0)) {
            return;
        }
    }
}

CompletionContext detect_completion_context(
    const completion_context::CommandLineContext& command_context) {
    if (!command_context.cursor_in_command_position) {
        return CONTEXT_ARGUMENT;
    }

    const std::string& current = command_context.current_prefix;
    if (current.find('/') == 0 || current.find("./") == 0 || current.find("../") == 0) {
        return CONTEXT_PATH;
    }
    return CONTEXT_COMMAND;
}

bool is_job_control_command(const std::string& token) {
    static const char* kJobCommands[] = {"bg", "fg", "jobs", "jobname", "kill", "disown", "wait"};
    return std::any_of(std::begin(kJobCommands), std::end(kJobCommands),
                       [&](const char* command_name) {
                           return completion_utils::equals_completion_token(token, command_name);
                       });
}

bool add_job_control_argument_completions(ic_completion_env_t* cenv,
                                          const std::vector<std::string>& tokens,
                                          bool ends_with_space) {
    if (tokens.empty()) {
        return false;
    }

    if (!is_job_control_command(tokens.front())) {
        return false;
    }

    if (tokens.size() == 1 && !ends_with_space) {
        return false;
    }

    std::string current_prefix;
    if (!ends_with_space && tokens.size() >= 2) {
        current_prefix = tokens.back();
    }

    auto& job_manager = JobManager::instance();
    job_manager.update_job_statuses();
    auto jobs = job_manager.get_all_jobs();
    if (jobs.empty()) {
        return false;
    }

    long delete_before = static_cast<long>(current_prefix.size());
    bool added = false;

    std::unordered_map<int, std::shared_ptr<JobControlJob>> job_lookup;
    job_lookup.reserve(jobs.size());
    for (const auto& job : jobs) {
        if (job) {
            (void)job_lookup.emplace(job->job_id, job);
        }
    }

    auto build_job_summary = [&](const std::shared_ptr<JobControlJob>& job) {
        const std::string& source = job->has_custom_name() ? job->custom_name : job->command;
        std::string summary = completion_utils::sanitize_job_command_summary(source);
        if (summary.empty()) {
            summary = source.empty() ? std::string("command unavailable") : source;
        }
        return summary;
    };

    auto build_source_label = [&](const std::shared_ptr<JobControlJob>& job,
                                  const std::string& summary_text, const std::string& qualifier) {
        std::string pid_text;
        if (!job->pids.empty()) {
            pid_text = std::to_string(static_cast<long long>(job->pids.front()));
        } else if (job->pgid > 0) {
            pid_text = std::to_string(static_cast<long long>(job->pgid));
        } else {
            pid_text = "unavailable";
        }

        std::string label;
        if (!qualifier.empty()) {
            (void)label.append(qualifier);
            (void)label.append(" · ");
        }
        (void)label.append(summary_text);
        (void)label.append(" · job %");
        (void)label.append(std::to_string(job->job_id));
        (void)label.append(" · pid ");
        (void)label.append(pid_text);
        return label;
    };

    auto matches_prefix = [&](const std::string& candidate) {
        return current_prefix.empty() ||
               completion_utils::matches_completion_prefix(candidate, current_prefix);
    };

    auto add_job_completion = [&](const std::string& token,
                                  const std::shared_ptr<JobControlJob>& job,
                                  const std::string& qualifier) -> bool {
        if (!job) {
            return true;
        }
        if (!matches_prefix(token)) {
            return true;
        }

        std::string insert_text = token;
        if (insert_text.empty() || insert_text.back() != ' ') {
            insert_text.push_back(' ');
        }

        std::string summary_text = build_job_summary(job);
        std::string source_label = build_source_label(job, summary_text, qualifier);
        if (!completion_tracker::safe_add_completion_prim_with_source(
                cenv, insert_text.c_str(), nullptr, nullptr, source_label.c_str(), delete_before,
                0)) {
            return false;
        }
        added = true;
        return true;
    };

    auto add_relative_completion = [&](char marker, const std::string& qualifier,
                                       int job_id) -> bool {
        if (job_id < 0) {
            return true;
        }
        auto it = job_lookup.find(job_id);
        if (it == job_lookup.end()) {
            return true;
        }
        std::string token(1, marker);
        return add_job_completion(token, it->second, qualifier);
    };

    if (!add_relative_completion('+', "current job", job_manager.get_current_job())) {
        return added;
    }
    if (!add_relative_completion('-', "previous job", job_manager.get_previous_job())) {
        return added;
    }

    for (const auto& job : jobs) {
        if (completion_tracker::completion_limit_hit()) {
            break;
        }
        if (ic_stop_completing(cenv)) {
            break;
        }

        std::string completion_text = "%" + std::to_string(job->job_id);

        if (!current_prefix.empty() &&
            !completion_utils::matches_completion_prefix(completion_text, current_prefix)) {
            continue;
        }

        if (!add_job_completion(completion_text, job, "")) {
            return added;
        }

        if (completion_tracker::completion_limit_hit() || ic_stop_completing(cenv)) {
            break;
        }
    }

    return added;
}

struct ArgumentCompletionContext {
    std::string current_prefix;
    size_t argument_index;
};

bool build_argument_completion_context(const std::vector<std::string>& tokens, bool ends_with_space,
                                       ArgumentCompletionContext& context) {
    if (tokens.empty()) {
        return false;
    }

    if (ends_with_space) {
        context.current_prefix.clear();
        context.argument_index = tokens.size();
        return true;
    }

    context.current_prefix = tokens.back();
    context.argument_index = tokens.size() - 1;
    return true;
}

bool add_hook_type_completions(ic_completion_env_t* cenv, const std::string& prefix,
                               size_t prefix_len) {
    const auto& descriptors = get_hook_type_descriptors();
    std::vector<std::string> hook_types;
    hook_types.reserve(descriptors.size());
    for (const auto& descriptor : descriptors) {
        if (descriptor.name != nullptr) {
            (void)hook_types.emplace_back(descriptor.name);
        }
    }

    if (hook_types.empty()) {
        return false;
    }

    process_command_candidates(cenv, hook_types, prefix, prefix_len, "hook type",
                               [](const std::string& value) { return value; });
    return ic_has_completions(cenv);
}

bool add_builtin_argument_completions(ic_completion_env_t* cenv,
                                      const std::vector<std::string>& tokens,
                                      bool ends_with_space) {
    if (tokens.empty() || cenv == nullptr) {
        return false;
    }
    if (ic_stop_completing(cenv) || completion_tracker::completion_limit_hit()) {
        return false;
    }

    ArgumentCompletionContext context;
    if (!build_argument_completion_context(tokens, ends_with_space, context)) {
        return false;
    }

    const std::string& command = tokens[0];
    size_t prefix_len = context.current_prefix.size();

    auto matches_command = [&](const char* name) {
        return completion_utils::equals_completion_token(command, name);
    };

    if (matches_command("builtin")) {
        if (context.argument_index != 1 || shell == nullptr || shell->get_builtins() == nullptr) {
            return false;
        }
        auto builtin_cmds = shell->get_builtins()->get_builtin_commands();
        add_builtin_command_candidates(cenv, builtin_cmds, context.current_prefix, prefix_len);
        return ic_has_completions(cenv);
    }

    if (matches_command("alias") || matches_command("unalias")) {
        if (context.argument_index < 1 || shell == nullptr) {
            return false;
        }
        if (context.current_prefix.find('=') != std::string::npos) {
            return false;
        }
        const auto& alias_map = shell->get_aliases();
        auto alias_names = collect_map_keys(alias_map);
        auto alias_source_provider = make_map_source_provider(&alias_map);
        process_command_candidates(
            cenv, alias_names, context.current_prefix, prefix_len, "alias",
            [](const std::string& value) { return value; },
            std::function<bool(const std::string&)>{}, alias_source_provider);
        return ic_has_completions(cenv);
    }

    if (matches_command("abbr") || matches_command("abbreviate") || matches_command("unabbr") ||
        matches_command("unabbreviate")) {
        if (context.argument_index < 1 || shell == nullptr) {
            return false;
        }
        if (context.current_prefix.find('=') != std::string::npos) {
            return false;
        }
        const auto& abbr_map = shell->get_abbreviations();
        auto abbr_names = collect_map_keys(abbr_map);
        auto abbr_source_provider = make_map_source_provider(&abbr_map);
        process_command_candidates(
            cenv, abbr_names, context.current_prefix, prefix_len, "abbreviation",
            [](const std::string& value) { return value; },
            std::function<bool(const std::string&)>{}, abbr_source_provider);
        return ic_has_completions(cenv);
    }

    if (matches_command("type") || matches_command("which")) {
        if (context.argument_index < 1) {
            return false;
        }

        bool options_ended = false;
        if (context.argument_index > 1) {
            for (size_t index = 1; index < context.argument_index; ++index) {
                if (completion_utils::equals_completion_token(tokens[index], "--")) {
                    options_ended = true;
                    break;
                }
            }
        }

        if (!options_ended && !context.current_prefix.empty() && context.current_prefix[0] == '-') {
            return false;
        }

        auto sources = collect_command_completion_sources();
        add_command_name_completions(cenv, sources, context.current_prefix, prefix_len, false);

        return ic_has_completions(cenv);
    }

    if (matches_command("hook")) {
        if (tokens.size() < 2) {
            return false;
        }
        const std::string& subcommand = tokens[1];
        bool is_add = completion_utils::equals_completion_token(subcommand, "add");
        bool is_remove = completion_utils::equals_completion_token(subcommand, "remove");
        bool is_list = completion_utils::equals_completion_token(subcommand, "list");
        bool is_clear = completion_utils::equals_completion_token(subcommand, "clear");

        if ((is_add || is_remove || is_list || is_clear) && context.argument_index == 2) {
            return add_hook_type_completions(cenv, context.current_prefix, prefix_len);
        }

        if ((is_add || is_remove) && context.argument_index == 3 && shell != nullptr) {
            std::vector<std::string> candidates;
            if (tokens.size() >= 3) {
                auto hook_type = parse_hook_type(tokens[2]);
                if (hook_type.has_value()) {
                    candidates = shell->get_hooks(*hook_type);
                }
            }

            if (candidates.empty() && shell->get_interpreter() != nullptr) {
                candidates = shell->get_interpreter()->get_function_names();
            }

            if (!candidates.empty()) {
                process_command_candidates(cenv, candidates, context.current_prefix, prefix_len,
                                           "function",
                                           [](const std::string& value) { return value; });
            }
            return ic_has_completions(cenv);
        }
    }

    if (matches_command("cjshopt") &&
        (tokens.size() >= 2 && completion_utils::equals_completion_token(tokens[1], "style_def") &&
         context.argument_index == 2 &&
         (context.current_prefix.empty() || context.current_prefix[0] != '-'))) {
        const auto& styles = token_constants::default_styles();
        std::vector<std::string> style_tokens;
        style_tokens.reserve(styles.size() + 1);
        style_tokens.push_back("preview");
        for (const auto& entry : styles) {
            style_tokens.push_back(entry.first);
        }
        process_command_candidates(cenv, style_tokens, context.current_prefix, prefix_len,
                                   "style token", [](const std::string& value) { return value; });
        return ic_has_completions(cenv);
    }

    return false;
}

void add_command_token_completions(ic_completion_env_t* cenv, const std::string& decoded_prefix,
                                   std::size_t raw_prefix_length) {
    if (ic_stop_completing(cenv) || completion_tracker::completion_limit_hit()) {
        return;
    }

    const bool need_spell_inventory =
        g_completion_spell_correction_enabled &&
        completion_spell::should_consider_spell_correction(
            completion_utils::normalize_for_comparison(decoded_prefix)) &&
        command_resolution_is_unknown(decoded_prefix);
    auto sources = collect_command_completion_sources(decoded_prefix, !need_spell_inventory);
    add_command_name_completions(cenv, sources, decoded_prefix, raw_prefix_length);
}

}  // namespace

void cjsh_command_completer(ic_completion_env_t* cenv, const char* prefix) {
    std::string prefix_str;
    size_t prefix_len = 0;
    if (!prepare_prefix_state(cenv, prefix, prefix_str, prefix_len)) {
        return;
    }

    add_command_token_completions(cenv, prefix_str, prefix_len);
}

namespace {

bool looks_like_file_path(const std::string& str) {
    if (str.empty()) {
        return false;
    }

    if (str[0] == '/' || str.rfind("./", 0) == 0 || str.rfind("../", 0) == 0 ||
        str.rfind("~/", 0) == 0 || str.find('/') != std::string::npos) {
        return true;
    }

    size_t dot_pos = str.rfind('.');
    if (dot_pos != std::string::npos && dot_pos > 0 && dot_pos < str.length() - 1) {
        std::string extension = str.substr(dot_pos + 1);

        static const std::unordered_set<std::string> file_extensions = {
            "txt",  "log",  "conf", "config", "json", "xml",  "yaml", "yml", "cpp",
            "c",    "h",    "hpp",  "py",     "js",   "ts",   "java", "sh",  "bash",
            "md",   "html", "css",  "sql",    "tar",  "gz",   "zip",  "pdf", "doc",
            "docx", "xls",  "xlsx", "png",    "jpg",  "jpeg", "gif",  "mp3", "mp4"};

        std::string ext_lower = string_utils::to_lower_copy(extension);

        if (file_extensions.find(ext_lower) != file_extensions.end()) {
            return true;
        }
    }

    return false;
}

enum class HistoryCompletionGroup : std::uint8_t {
    ALL,
    SUCCESSFUL,
    REMAINING,
};

struct HistoryMatch {
    std::string command;
    bool has_exit_code;
    int exit_code;
    long long timestamp = 0;
    long long frequency = 1;
    bool defer_to_command_completion = false;
};

struct HistoryCompletionBatch {
    size_t prefix_len{};
    std::vector<HistoryMatch> matches;
    struct FileMatch {
        CompletionEntry entry;
        std::string raw_word;
    };
    std::vector<FileMatch> file_matches;
};

struct HistoryRecord {
    HistoryMatch match;
    std::string directory;
};

HistoryRecord parse_history_record(const std::string& entry_text, const std::string& header_line) {
    int last_exit_code = 0;
    bool has_last_exit_code = false;
    long long last_timestamp = 0;
    long long last_frequency = 1;
    std::string directory;
    // Parse fields as views into the saved header. Ranked history can visit
    // every record on each completion, so avoid a stream and strings per field.
    const std::string_view header(header_line);
    size_t token_start = header.find_first_not_of(" \t\r\n\v\f", 1);
    while (token_start != std::string_view::npos) {
        size_t token_end = header.find_first_of(" \t\r\n\v\f", token_start);
        if (token_end == std::string_view::npos) {
            token_end = header.size();
        }
        const std::string_view token = header.substr(token_start, token_end - token_start);
        const size_t equals_pos = token.find('=');
        if (equals_pos != std::string_view::npos && equals_pos != 0 &&
            equals_pos + 1 < token.size()) {
            const std::string_view key = token.substr(0, equals_pos);
            const std::string_view value = token.substr(equals_pos + 1);
            if (key == "code" || key == "exit_code") {
                char* endptr = nullptr;
                const long exit_ll = std::strtol(value.data(), &endptr, 10);
                if (endptr != value.data() && endptr == value.data() + value.size()) {
                    last_exit_code = static_cast<int>(exit_ll);
                    has_last_exit_code = true;
                }
            } else if (key == "cwd") {
                directory.clear();
                for (size_t i = 0; i < value.size(); ++i) {
                    if (value[i] == '%' && i + 2 < value.size()) {
                        unsigned int byte = 0;
                        const auto result =
                            std::from_chars(value.data() + i + 1, value.data() + i + 3, byte, 16);
                        if (result.ec == std::errc{} && result.ptr == value.data() + i + 3) {
                            directory.push_back(static_cast<char>(byte));
                            i += 2;
                            continue;
                        }
                    }
                    directory.push_back(value[i]);
                }
            } else if ((key == "timestamp" || key == "frequency")) {
                long long parsed = 0;
                const auto result =
                    std::from_chars(value.data(), value.data() + value.size(), parsed);
                if (result.ec == std::errc{} && result.ptr == value.data() + value.size() &&
                    parsed >= 0) {
                    if (key == "timestamp") {
                        last_timestamp = parsed;
                    } else if (parsed > 0) {
                        last_frequency = parsed;
                    }
                }
            }
        }
        token_start = header.find_first_not_of(" \t\r\n\v\f", token_end);
    }
    return {{entry_text, has_last_exit_code, last_exit_code, last_timestamp, last_frequency},
            std::move(directory)};
}

// Keep decoded records and their ranking, not filtered results: directory scope,
// case sensitivity and completion limits can change without changing the file.
struct HistoryCache {
    std::filesystem::path path;
    cjsh_filesystem::FileSnapshot snapshot;
    bool observed = false;
    bool usable = false;
    std::vector<HistoryRecord> records;
    std::vector<size_t> ranked_indices;
};

const HistoryCache* cached_history_records(bool ranked) {
    // Past these limits each hint reads the whole file again, so keep them above normal
    // history sizes. The editor already holds the complete history in memory.
    constexpr size_t max_bytes = 64 * 1024 * 1024;
    constexpr size_t max_records = 500000;
    static HistoryCache cache;
    const auto& path = cjsh_filesystem::g_cjsh_history_path();
    const auto snapshot = cjsh_filesystem::FileSnapshot::read(path);
    if (!cache.observed || cache.path != path || !cache.snapshot.can_reuse_cached_data(snapshot)) {
        cache.path = path;
        cache.snapshot = snapshot;
        cache.observed = true;
        cache.usable = false;
        cache.records.clear();
        cache.ranked_indices.clear();
        if (snapshot.error == 0 && S_ISREG(snapshot.info.st_mode) && snapshot.info.st_size >= 0 &&
            static_cast<uintmax_t>(snapshot.info.st_size) <= max_bytes) {
            std::ifstream input(path);
            if (input.is_open()) {
                std::string line, header, decoded;
                size_t bytes = 0;
                bool within_limit = true;
                while (std::getline(input, line)) {
                    bytes += line.size() + 1;
                    if (bytes > max_bytes || cache.records.size() >= max_records) {
                        within_limit = false;
                        break;
                    }
                    if (line.empty()) {
                        continue;
                    }
                    if (line[0] == '#') {
                        header = line;
                        continue;
                    }
                    if (!decode_history_command_line(line, decoded)) {
                        decoded = line;
                    }
                    cache.records.push_back(parse_history_record(decoded, header));
                    header.clear();
                }
                cache.usable = within_limit && input.eof() && !input.bad();
                // Skip the older records that the editor keeps in the file but hides.
                const auto first_kept = history_file_utils::first_kept_history_entry(
                    path.string(), cache.records.size());
                cache.records.erase(
                    cache.records.begin(),
                    cache.records.begin() + static_cast<std::ptrdiff_t>(first_kept));
                // A writer may have appended or replaced the file while it was read.
                cache.observed = cjsh_filesystem::FileSnapshot::read(path) == snapshot;
                if (!cache.usable) {
                    cache.records.clear();
                }
            }
        }
    }
    if (cache.usable && ranked && cache.ranked_indices.empty()) {
        cache.ranked_indices.reserve(cache.records.size());
        for (size_t i = cache.records.size(); i > 0; --i) {
            cache.ranked_indices.push_back(i - 1);
        }
        std::stable_sort(cache.ranked_indices.begin(), cache.ranked_indices.end(),
                         [](size_t left, size_t right) {
                             const auto& lhs = cache.records[left].match;
                             const auto& rhs = cache.records[right].match;
                             if (lhs.timestamp != rhs.timestamp) {
                                 return lhs.timestamp > rhs.timestamp;
                             }
                             return lhs.frequency > rhs.frequency;
                         });
    }
    return cache.usable ? &cache : nullptr;
}

bool collect_history_completion_matches(ic_completion_env_t* cenv, const char* prefix,
                                        HistoryCompletionBatch& batch, bool rank_by_usage = false,
                                        bool include_file_matches = false) {
    if (completion_history::get_history_max_entries() == 0) {
        return false;
    }
    std::string prefix_str;
    size_t prefix_len = 0;
    if (!prepare_prefix_state(cenv, prefix, prefix_str, prefix_len)) {
        return false;
    }

    // Read directly from isocline's in-memory history cache when it tracks the active file.
    const auto& history_path = cjsh_filesystem::g_cjsh_history_path();
    if (completion_history::is_editor_history_loaded_for(history_path)) {
        batch.prefix_len = prefix_len;
        batch.matches.clear();
        batch.file_matches.clear();
        const bool directory_aware = ic_history_directory_is_enabled();
        const size_t limit = rank_by_usage ? static_cast<size_t>(get_completion_max_results()) : 50;

        auto ascii_lower = [](unsigned char ch) noexcept -> unsigned char {
            return (ch >= 'A' && ch <= 'Z') ? static_cast<unsigned char>(ch + ('a' - 'A')) : ch;
        };
        std::string prefix_lower;
        if (!g_completion_case_sensitive && prefix_len != 0) {
            prefix_lower.resize(prefix_len);
            for (size_t i = 0; i < prefix_len; ++i) {
                prefix_lower[i] =
                    static_cast<char>(ascii_lower(static_cast<unsigned char>(prefix_str[i])));
            }
        }

        struct VisitState {
            const char* prefix_data;
            const char* prefix_lower_data;
            size_t prefix_len;
            bool case_sensitive;
            bool rank_by_usage;
            bool include_file_matches;
            bool directory_aware;
            size_t limit;
            HistoryCompletionBatch& batch;
        };
        VisitState state{prefix_str.data(),
                         prefix_lower.data(),
                         prefix_len,
                         g_completion_case_sensitive,
                         rank_by_usage,
                         include_file_matches,
                         directory_aware,
                         limit,
                         batch};

        auto visitor = [](const ic_history_record_view_t* record, void* arg) -> bool {
            auto* st = static_cast<VisitState*>(arg);
            if (record == nullptr || record->command == nullptr) {
                return true;
            }
            const char* raw = record->command;
            if (st->prefix_len != 0) {
                if (st->case_sensitive) {
                    if (std::strncmp(raw, st->prefix_data, st->prefix_len) != 0) {
                        return true;
                    }
                    if (raw[st->prefix_len] == '\0') {
                        return true;
                    }
                } else {
                    const char* p = raw;
                    const char* pl = st->prefix_lower_data;
                    for (size_t i = 0; i < st->prefix_len; ++i) {
                        const unsigned char ch = static_cast<unsigned char>(p[i]);
                        if (ch == '\0') {
                            return true;
                        }
                        const unsigned char lo = (ch >= 'A' && ch <= 'Z')
                                                     ? static_cast<unsigned char>(ch + ('a' - 'A'))
                                                     : ch;
                        if (lo != static_cast<unsigned char>(pl[i])) {
                            return true;
                        }
                    }
                    if (raw[st->prefix_len] == '\0' &&
                        std::memcmp(raw, st->prefix_data, st->prefix_len) == 0) {
                        return true;
                    }
                }
            } else if (raw[0] == '\0') {
                return true;
            }
            const std::string_view cmd(raw);
            if (st->directory_aware &&
                !ic_history_matches_directory(record->cwd != nullptr ? record->cwd : "")) {
                return true;
            }

            bool has_exit_code = false;
            int exit_code = 0;
            if (record->code != nullptr && record->code[0] != '\0') {
                const char* end = record->code + std::strlen(record->code);
                int parsed = 0;
                const auto res = std::from_chars(record->code, end, parsed);
                if (res.ec == std::errc{} && res.ptr == end) {
                    has_exit_code = true;
                    exit_code = parsed;
                }
            }
            if (has_exit_code && exit_code == kHistoryCompletionHiddenExitCode) {
                return true;
            }

            bool all_ws = true;
            for (char ch : cmd) {
                if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\r' && ch != '\v' &&
                    ch != '\f') {
                    all_ws = false;
                    break;
                }
            }
            if (all_ws) {
                return true;
            }

            std::string cmd_str(cmd);
            if (!st->rank_by_usage && !st->include_file_matches && looks_like_file_path(cmd_str)) {
                return true;
            }

            long long timestamp = 0;
            if (record->timestamp != nullptr && record->timestamp[0] != '\0') {
                const char* end = record->timestamp + std::strlen(record->timestamp);
                long long parsed = 0;
                const auto res = std::from_chars(record->timestamp, end, parsed);
                if (res.ec == std::errc{} && res.ptr == end && parsed >= 0) {
                    timestamp = parsed;
                }
            }
            long long frequency = 1;
            if (record->frequency != nullptr && record->frequency[0] != '\0') {
                const char* end = record->frequency + std::strlen(record->frequency);
                long long parsed = 0;
                const auto res = std::from_chars(record->frequency, end, parsed);
                if (res.ec == std::errc{} && res.ptr == end && parsed > 0) {
                    frequency = parsed;
                }
            }

            st->batch.matches.push_back(
                {std::move(cmd_str), has_exit_code, exit_code, timestamp, frequency, false});
            return st->rank_by_usage || st->batch.matches.size() < st->limit;
        };

        if (ic_history_visit_entries(visitor, &state, rank_by_usage)) {
            if (rank_by_usage && !batch.matches.empty()) {
                std::stable_sort(batch.matches.begin(), batch.matches.end(),
                                 [](const HistoryMatch& lhs, const HistoryMatch& rhs) {
                                     if (lhs.timestamp != rhs.timestamp) {
                                         return lhs.timestamp > rhs.timestamp;
                                     }
                                     return lhs.frequency > rhs.frequency;
                                 });
                std::unordered_set<std::string> seen;
                std::vector<HistoryMatch> deduped;
                deduped.reserve(std::min(batch.matches.size(), limit));
                for (auto& match : batch.matches) {
                    if (!seen.insert(string_utils::trim_right_ascii_whitespace_copy(match.command))
                             .second) {
                        continue;
                    }
                    deduped.push_back(std::move(match));
                    if (deduped.size() >= limit) {
                        break;
                    }
                }
                batch.matches = std::move(deduped);
            }
            return true;
        }
    }

    if (const auto* cache = cached_history_records(rank_by_usage)) {
        batch.prefix_len = prefix_len;
        batch.matches.clear();
        batch.file_matches.clear();
        const bool directory_aware = ic_history_directory_is_enabled();
        const size_t limit = rank_by_usage ? static_cast<size_t>(get_completion_max_results()) : 50;
        std::unordered_set<std::string> seen;
        for (size_t i = 0; i < cache->records.size(); ++i) {
            const auto& record = cache->records[rank_by_usage ? cache->ranked_indices[i] : i];
            const auto& match = record.match;
            if (match.command == prefix_str ||
                (prefix_len != 0 &&
                 !completion_utils::matches_completion_prefix(match.command, prefix_str)) ||
                (directory_aware && !ic_history_matches_directory(record.directory.c_str())) ||
                (match.has_exit_code && match.exit_code == kHistoryCompletionHiddenExitCode) ||
                (!rank_by_usage && !include_file_matches && looks_like_file_path(match.command)) ||
                string_utils::trim_ascii_whitespace_copy(match.command).empty()) {
                continue;
            }
            if (rank_by_usage &&
                !seen.insert(string_utils::trim_right_ascii_whitespace_copy(match.command))
                     .second) {
                continue;
            }
            batch.matches.push_back(match);
            if (batch.matches.size() >= limit) {
                break;
            }
        }
        return true;
    }

    std::ifstream history_file(cjsh_filesystem::g_cjsh_history_path());
    if (!history_file.is_open()) {
        return false;
    }

    batch.prefix_len = prefix_len;
    batch.matches.clear();
    batch.file_matches.clear();
    batch.matches.reserve(50);

    std::string line;
    line.reserve(256);
    std::string decoded_line;
    decoded_line.reserve(256);

    std::string header_line;
    const bool directory_aware = ic_history_directory_is_enabled();

    while (std::getline(history_file, line) && (rank_by_usage || batch.matches.size() < 50)) {
        if (line.empty()) {
            continue;
        }

        if (line[0] == '#') {
            header_line = line;
            continue;
        }

        if (!decode_history_command_line(line, decoded_line)) {
            decoded_line = line;
        }
        const std::string& entry_text = decoded_line;
        const bool should_match = entry_text != prefix_str &&
                                  (prefix_len == 0 || completion_utils::matches_completion_prefix(
                                                          entry_text, prefix_str));
        if (!should_match) {
            header_line.clear();
            continue;
        }

        // Metadata only affects eligible matches. Consume it with this command,
        // including when the command is filtered out, so it cannot leak forward.
        HistoryRecord record = parse_history_record(entry_text, header_line);
        const auto& directory = record.directory;
        const bool has_last_exit_code = record.match.has_exit_code;
        const int last_exit_code = record.match.exit_code;
        header_line.clear();

        if ((directory_aware && !ic_history_matches_directory(directory.c_str())) ||
            (has_last_exit_code && last_exit_code == kHistoryCompletionHiddenExitCode) ||
            (!rank_by_usage && !include_file_matches && looks_like_file_path(entry_text)) ||
            string_utils::trim_ascii_whitespace_copy(entry_text).empty()) {
            continue;
        }

        batch.matches.push_back(std::move(record.match));
    }

    if (rank_by_usage) {
        // History is stored oldest-first. Prefer later records when metadata ties or is absent.
        std::reverse(batch.matches.begin(), batch.matches.end());
        std::stable_sort(batch.matches.begin(), batch.matches.end(),
                         [](const HistoryMatch& lhs, const HistoryMatch& rhs) {
                             if (lhs.timestamp != rhs.timestamp) {
                                 return lhs.timestamp > rhs.timestamp;
                             }
                             return lhs.frequency > rhs.frequency;
                         });
        // Deduplicate before applying the suggestion cap so repeats cannot crowd out other
        // commands.
        std::unordered_set<std::string> seen;
        batch.matches.erase(
            std::remove_if(batch.matches.begin(), batch.matches.end(),
                           [&](const HistoryMatch& match) {
                               return !seen.insert(string_utils::trim_right_ascii_whitespace_copy(
                                                       match.command))
                                           .second;
                           }),
            batch.matches.end());
    }

    return true;
}

bool history_match_is_in_group(const HistoryMatch& match, HistoryCompletionGroup group) {
    const bool successful =
        match.has_exit_code && match.exit_code == 0 && !match.defer_to_command_completion;
    switch (group) {
        case HistoryCompletionGroup::ALL:
            return true;
        case HistoryCompletionGroup::SUCCESSFUL:
            return successful;
        case HistoryCompletionGroup::REMAINING:
            return !successful;
    }
    return false;
}

void add_history_completion_matches(ic_completion_env_t* cenv, const HistoryCompletionBatch& batch,
                                    HistoryCompletionGroup group, size_t max_suggestions = 15) {
    size_t considered = 0;

    for (const auto& match : batch.matches) {
        if (considered++ >= max_suggestions) {
            return;
        }
        if (!history_match_is_in_group(match, group)) {
            continue;
        }
        if (completion_tracker::completion_limit_hit()) {
            return;
        }

        const std::string& completion = match.command;
        long delete_before = static_cast<long>(batch.prefix_len);

        const bool display_exit_code = match.has_exit_code;
        std::string source_label =
            display_exit_code ? "history: " + std::to_string(match.exit_code) : "history";
        if (!completion_tracker::safe_add_completion_prim_with_source(
                cenv, completion.c_str(), nullptr, nullptr, source_label.c_str(), delete_before,
                0)) {
            return;
        }
        if (ic_stop_completing(cenv)) {
            return;
        }
    }
}

}  // namespace

void cjsh_history_completer(ic_completion_env_t* cenv, const char* prefix) {
    HistoryCompletionBatch batch;
    if (collect_history_completion_matches(cenv, prefix, batch)) {
        add_history_completion_matches(cenv, batch, HistoryCompletionGroup::ALL);
    }
}

namespace {

bool should_complete_directories_only(const std::string& prefix) {
    std::string command;
    size_t first_space = prefix.find(' ');

    if (first_space != std::string::npos) {
        command = prefix.substr(0, first_space);
    } else {
        return false;
    }

    static const std::unordered_set<std::string> directory_only_commands = {"cd", "ls", "dir",
                                                                            "rmdir"};
    if (g_completion_case_sensitive) {
        return directory_only_commands.find(command) != directory_only_commands.end();
    }

    std::string lowered_command = string_utils::to_lower_copy(command);
    return directory_only_commands.find(lowered_command) != directory_only_commands.end();
}

bool history_match_file_completion(const HistoryMatch& match, const std::string& completion_prefix,
                                   HistoryCompletionBatch::FileMatch& file_match) {
    namespace fs = std::filesystem;

    const std::string command = string_utils::trim_right_ascii_whitespace_copy(match.command);
    const size_t last_space = completion_utils::find_last_unquoted_space(completion_prefix);
    const size_t path_start = last_space == std::string::npos ? 0 : last_space + 1;

    if (command.size() <= path_start ||
        command.compare(0, path_start, completion_prefix, 0, path_start) != 0) {
        return false;
    }

    const std::string raw_candidate = command.substr(path_start);
    if (completion_utils::find_last_unquoted_space(raw_candidate) != std::string::npos) {
        return false;
    }

    const std::string candidate_path_text = completion_utils::unquote_path(raw_candidate);
    std::string current_path_text =
        completion_utils::unquote_path(completion_prefix.substr(path_start));
    if (candidate_path_text.empty() ||
        !completion_utils::matches_completion_prefix(candidate_path_text, current_path_text)) {
        return false;
    }

    const std::string cwd = cjsh_filesystem::safe_current_directory();
    const std::string previous_directory = shell ? shell->get_previous_directory() : "";
    auto expand_special_path = [&](const std::string& path) {
        if (path == "~" || path.rfind("~/", 0) == 0 || path == "-" || path.rfind("-/", 0) == 0) {
            return cjsh_filesystem::expand_shell_path_token(path, cwd, previous_directory).string();
        }
        return path;
    };
    current_path_text = expand_special_path(current_path_text);
    fs::path candidate_path(expand_special_path(candidate_path_text));
    // A saved directory may include the slash inserted by a previous completion.
    if (candidate_path.filename().empty()) {
        candidate_path = candidate_path.parent_path();
    }

    fs::path completion_dir;
    std::string match_prefix;
    const bool treat_as_directory = current_path_text.empty() || current_path_text.back() == '/';
    determine_directory_target(current_path_text, treat_as_directory, completion_dir, match_prefix);

    fs::path candidate_dir = candidate_path.parent_path();
    if (candidate_dir.empty()) {
        candidate_dir = ".";
    }
    if (candidate_dir.lexically_normal() != completion_dir.lexically_normal()) {
        return false;
    }

    const std::string filename = candidate_path.filename().string();
    if (filename.empty() ||
        (!match_prefix.empty() &&
         !completion_utils::matches_completion_prefix(filename, match_prefix)) ||
        (match_prefix.empty() && filename[0] == '.' &&
         (current_path_text.empty() || current_path_text.back() != '/'))) {
        return false;
    }

    std::error_code ec;
    fs::directory_entry entry(candidate_path, ec);
    if (ec) {
        return false;
    }
    const fs::file_status status = entry.symlink_status(ec);
    if (ec || status.type() == fs::file_type::not_found) {
        return false;
    }

    const bool directories_only = should_complete_directories_only(completion_prefix);
    const bool has_command_prefix = path_start > 0;
    const bool restrict_to_executables =
        !has_command_prefix &&
        completion_utils::starts_with_case_sensitive(current_path_text, "./");
    auto info = inspect_completion_entry(entry, directories_only ? CompletionInspection::TypeOnly
                                                : restrict_to_executables
                                                    ? CompletionInspection::RunnableAndSource
                                                    : CompletionInspection::Source);
    if ((directories_only && !info.directory) ||
        (restrict_to_executables && !info.directory && !info.runnable)) {
        return false;
    }
    info.filename = filename;
    file_match = {std::move(info), completion_prefix.substr(path_start)};
    return true;
}

void prepare_history_completions(HistoryCompletionBatch& batch,
                                 const std::string& completion_prefix,
                                 bool prioritize_command_names = false) {
    for (auto& match : batch.matches) {
        completion_tracker::prioritize_completion(match.command.c_str(), batch.prefix_len);
        if (prioritize_command_names) {
            // Using a command with arguments also counts as using the command itself.
            // Stop at a shell word boundary, respecting quoted and escaped names.
            const syntax::QuoteMap quotes(match.command);
            size_t word_end = 0;
            for (; word_end < match.command.size(); ++word_end) {
                const char ch = match.command[word_end];
                if (!quotes.quoted(word_end) &&
                    (std::isspace(static_cast<unsigned char>(ch)) != 0 ||
                     std::string_view(";|&<>()").find(ch) != std::string_view::npos)) {
                    break;
                }
            }
            const std::string command_name =
                completion_utils::unquote_path(match.command.substr(0, word_end));
            if (!command_name.empty()) {
                completion_tracker::prioritize_completion(command_name.c_str(), batch.prefix_len);
                if (string_utils::trim_right_ascii_whitespace_copy(match.command) == command_name) {
                    const auto resolution =
                        command_lookup::resolve_command(command_name, shell.get());
                    // Let the regular command supply its description and trailing space.
                    // Keep history as a fallback if that completion cannot be emitted.
                    match.defer_to_command_completion =
                        resolution.is_keyword || resolution.is_builtin || resolution.has_alias ||
                        resolution.has_function ||
                        (shell && shell->get_abbreviations().count(command_name) != 0) ||
                        !cjsh_filesystem::find_executable_in_path(command_name).empty();
                }
            }
        }
    }
    batch.matches.erase(std::remove_if(batch.matches.begin(), batch.matches.end(),
                                       [&](const HistoryMatch& match) {
                                           HistoryCompletionBatch::FileMatch file_match;
                                           if (history_match_file_completion(
                                                   match, completion_prefix, file_match)) {
                                               batch.file_matches.push_back(std::move(file_match));
                                               return true;
                                           }
                                           return looks_like_file_path(match.command);
                                       }),
                        batch.matches.end());
}

void add_history_file_completions(ic_completion_env_t* cenv, const HistoryCompletionBatch& batch) {
    // Emit the regular replacement before directory iteration consumes the result budget.
    // The tracker deduplicates the later file entry while preserving its usual metadata.
    for (const auto& match : batch.file_matches) {
        if (!emit_file_completion(cenv, match.entry, match.raw_word)) {
            return;
        }
    }
}

void cjsh_filename_completer(ic_completion_env_t* cenv, const char* prefix,
                             bool directory_slot = false) {
    if (ic_stop_completing(cenv)) {
        return;
    }

    if (completion_tracker::completion_limit_hit()) {
        return;
    }

    std::string prefix_str(prefix);
    bool directories_only = directory_slot || should_complete_directories_only(prefix_str);

    size_t last_space = completion_utils::find_last_unquoted_space(prefix_str);

    bool has_tilde = false;
    bool has_dash = false;
    std::string prefix_before;
    std::string special_part;

    auto complete_special_prefix = [&](const std::string& dir_to_complete,
                                       bool treat_as_directory) {
        namespace fs = std::filesystem;
        fs::path dir_path;
        std::string match_prefix;
        determine_directory_target(dir_to_complete, treat_as_directory, dir_path, match_prefix);

        try {
            if ((fs::exists(dir_path) && fs::is_directory(dir_path)) &&
                (!iterate_directory_entries(cenv, dir_path, match_prefix, special_part, false,
                                            false))) {
                return false;
            }

        } catch (const std::exception&) {
            // Best-effort completion: ignore filesystem errors.
        }

        return true;
    };

    if (last_space != std::string::npos) {
        prefix_before = prefix_str.substr(0, last_space + 1);

        if (last_space + 1 < prefix_str.length()) {
            special_part = prefix_str.substr(last_space + 1);

            if (!special_part.empty() && special_part[0] == '~') {
                has_tilde = true;
            } else if (!special_part.empty() && special_part[0] == '-' &&
                       (special_part.length() == 1 || special_part[1] == '/')) {
                has_dash = true;
            }
        } else {
            special_part.clear();
        }
    } else if (!prefix_str.empty() && prefix_str[0] == '~') {
        has_tilde = true;
        special_part = prefix_str;
    } else if (!prefix_str.empty() && prefix_str[0] == '-' &&
               (prefix_str.length() == 1 || prefix_str[1] == '/')) {
        has_dash = true;
        special_part = prefix_str;
    }

    if ((has_tilde && (special_part.length() == 1 || special_part[1] == '/')) ||
        (has_dash && (special_part.length() == 1 || special_part[1] == '/'))) {
        // A bare "~" names the home directory itself, not an entry of its parent.
        // A bare "-" is usually an option, so leave it to option completion.
        if (special_part == "~") {
            (void)add_path_completion(cenv, "directory", 1, "~/");
            return;
        }
        if (special_part == "-") {
            return;
        }
        std::string unquoted_special = completion_utils::unquote_path(special_part);
        const std::string cwd = cjsh_filesystem::safe_current_directory();
        const std::string previous_directory = shell ? shell->get_previous_directory() : "";

        std::filesystem::path expanded =
            cjsh_filesystem::expand_shell_path_token(unquoted_special, cwd, previous_directory);
        if (expanded.empty()) {
            return;
        }

        bool treat_as_directory = !unquoted_special.empty() && unquoted_special.back() == '/';
        if (!complete_special_prefix(expanded.string(), treat_as_directory)) {
            return;
        }
        return;
    }

    const bool has_command_prefix = !prefix_before.empty();
    std::string raw_path_input = has_command_prefix ? special_part : prefix_str;
    std::string path_to_check = completion_utils::unquote_path(raw_path_input);
    bool restrict_to_executables =
        !has_command_prefix && completion_utils::starts_with_case_sensitive(path_to_check, "./");

    if (!ic_stop_completing(cenv) && !path_to_check.empty() && path_to_check.back() == '/') {
        namespace fs = std::filesystem;
        fs::path dir_path(path_to_check);
        try {
            if (fs::exists(dir_path) && fs::is_directory(dir_path)) {
                bool had_completions_before = ic_has_completions(cenv);
                if (!iterate_directory_entries(cenv, dir_path, "", raw_path_input, directories_only,
                                               false, restrict_to_executables,
                                               restrict_to_executables)) {
                    return;
                }

                if ((directories_only && !ic_has_completions(cenv) && !had_completions_before) &&
                    (!iterate_directory_entries(cenv, dir_path, "", raw_path_input, false, false,
                                                restrict_to_executables,
                                                restrict_to_executables))) {
                    return;
                }
            }
        } catch (const std::exception& e) {
            // Best-effort completion: ignore filesystem errors.
        }
        return;
    }

    const std::string& path_to_complete = path_to_check;

    namespace fs = std::filesystem;
    fs::path dir_path;
    std::string match_prefix;
    bool treat_as_directory = path_to_complete.empty() || path_to_complete.back() == '/';
    determine_directory_target(path_to_complete, treat_as_directory, dir_path, match_prefix);

    try {
        if (fs::exists(dir_path) && fs::is_directory(dir_path)) {
            if (directories_only) {
                bool had_completions_before = ic_has_completions(cenv);
                if (!iterate_directory_entries(cenv, dir_path, match_prefix, raw_path_input, true,
                                               true, restrict_to_executables,
                                               restrict_to_executables)) {
                    return;
                }

                if ((!ic_has_completions(cenv) && !had_completions_before &&
                     match_prefix.empty()) &&
                    (!iterate_directory_entries(cenv, dir_path, "", raw_path_input, false, true,
                                                restrict_to_executables,
                                                restrict_to_executables))) {
                    return;
                }

            } else {
                if (!iterate_directory_entries(cenv, dir_path, match_prefix, raw_path_input, false,
                                               true, restrict_to_executables,
                                               restrict_to_executables)) {
                    return;
                }
            }
        }
    } catch (const std::exception&) {
        // Best-effort completion: ignore filesystem errors.
    }
}

// One Tab can run the completer more than once, for example again after it
// inserts a common prefix. Runs for the same key share one manual-page reader.
// Without key information (serial 0), each run gets its own reader.
class TabDocumentationBudget {
   public:
    explicit TabDocumentationBudget(bool hint) : hint_(hint), scope_(start(hint)) {
    }
    ~TabDocumentationBudget() {
        if (!hint_) {
            remaining_ = scope_.remaining();
        }
    }
    TabDocumentationBudget(const TabDocumentationBudget&) = delete;
    TabDocumentationBudget& operator=(const TabDocumentationBudget&) = delete;

   private:
    static long start(bool hint) {
        if (hint) {
            return 0;
        }
        const unsigned long key = ic_key_serial();
        if (key == 0 || key != last_key_) {
            remaining_ = 1;
            last_key_ = key;
        }
        return remaining_;
    }

    static inline long remaining_ = 1;
    static inline unsigned long last_key_ = 0;
    bool hint_;
    ScopedDocumentationFetchBudget scope_;
};

// The simple command at the cursor, from its first word after the assignments to its end. As in
// Bash, a completion function sees only this part of the line.
std::pair<std::string, size_t> command_at_cursor(const std::string& line, size_t cursor) {
    const auto context = completion_context::parse(line, cursor);
    cursor = context.cursor;
    size_t start = context.segment_start;
    const auto skip_spaces = [&] {
        while (start < cursor && std::isspace(static_cast<unsigned char>(line[start])) != 0) {
            ++start;
        }
    };
    skip_spaces();
    for (size_t i = 0; i < context.words.size() && context.words[i].assignment; ++i) {
        if (i + 1 == context.words.size() && !context.at_word_boundary) {
            break;
        }
        start += context.words[i].raw.size();
        skip_spaces();
    }
    size_t end = line.find_first_of(";|&\r\n", cursor);
    while (end != std::string::npos &&
           completion_context::parse(line, end + 1).segment_start <= cursor) {
        end = line.find_first_of(";|&\r\n", end + 1);
    }
    return {line.substr(start, end == std::string::npos ? end : end - start), cursor - start};
}

bool apply_programmable_completions(ic_completion_env_t* cenv,
                                    const ProgrammableCompletionResult& prog,
                                    const char* filename_prefix) {
    if (!prog.handled) {
        return false;
    }
    const long delete_before = static_cast<long>(prog.replace_len);
    for (const auto& candidate : prog.candidates) {
        std::string replacement = candidate;
        bool is_dir = false;
        if (prog.filenames) {
            struct stat st{};
            if (stat(candidate.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
                is_dir = true;
            }
            if (!prog.noquote) {
                replacement = completion_utils::quote_path_if_needed(candidate);
            }
            if (is_dir && (replacement.empty() || replacement.back() != '/')) {
                replacement.push_back('/');
            }
        }
        if (!prog.nospace && !is_dir && !replacement.empty() && replacement.back() != '/' &&
            replacement.back() != ' ') {
            replacement.push_back(' ');
        }
        if (!completion_tracker::safe_add_completion_prim_with_source(
                cenv, replacement.c_str(), candidate.c_str(), nullptr, "complete", delete_before,
                0)) {
            break;
        }
    }
    if (prog.plusdirs && !ic_stop_completing(cenv)) {
        cjsh_filename_completer(cenv, filename_prefix, true);
    }
    if (prog.candidates.empty() && prog.dirnames && !ic_stop_completing(cenv)) {
        cjsh_filename_completer(cenv, filename_prefix, true);
        return true;
    }
    if (prog.candidates.empty() && prog.fallback_default) {
        return false;
    }
    return true;
}

}  // namespace

void cjsh_default_completer(ic_completion_env_t* cenv, const char* prefix) {
    if (ic_stop_completing(cenv)) {
        return;
    }

    if (!ic_completion_is_hint(cenv)) {
        cjsh_filesystem::reset_interactive_path_cache();
    }
    const cjsh_filesystem::ScopedInteractivePathLookup path_lookup;
    const ScopedCompletionDocumentationLookup documentation_lookup;
    const TabDocumentationBudget documentation_fetches(ic_completion_is_hint(cenv));

    const char* effective_prefix = (prefix != nullptr) ? prefix : "";
    std::string completion_scope_prefix = extract_completion_scope_prefix(effective_prefix);
    completion_context::CommandLineContext command_context;
    bool context_reusable = false;
    long raw_cursor = 0;
    const char* raw_input = ic_completion_input(cenv, &raw_cursor);
    if (raw_input != nullptr && raw_cursor >= 0) {
        command_context =
            completion_context::parse(raw_input, static_cast<std::size_t>(raw_cursor));
        if (command_context.cursor_in_assignment_lhs ||
            command_context.cursor_before_existing_word) {
            return;
        }
        context_reusable = std::string_view(raw_input).substr(0, command_context.cursor) ==
                           completion_scope_prefix;
    }

    if (!context_reusable) {
        command_context = completion_context::parse(completion_scope_prefix);
    }
    if (cursor_is_inside_known_command(raw_input, raw_cursor, command_context)) {
        return;
    }
    std::string active_prefix =
        string_utils::trim_left_ascii_whitespace_copy(command_context.segment_prefix);
    const char* current_line_prefix = active_prefix.c_str();

    const completion_tracker::ScopedCompletionSession completion_session(cenv, effective_prefix);

    const char* full_input = raw_input != nullptr ? raw_input : effective_prefix;
    if (string_utils::trim_ascii_whitespace_copy(full_input).empty()) {
        if (!ic_completion_is_hint(cenv) && shell != nullptr) {
            const size_t cursor_offset =
                raw_cursor >= 0 ? static_cast<size_t>(raw_cursor) : std::strlen(full_input);
            auto prog = bash_try_programmable_completion(shell.get(), full_input, cursor_offset,
                                                         true, false);
            if (apply_programmable_completions(cenv, prog, full_input)) {
                return;
            }
        }
        HistoryCompletionBatch history_matches;
        if (config::history_enabled &&
            collect_history_completion_matches(cenv, "", history_matches, true)) {
            add_history_completion_matches(cenv, history_matches, HistoryCompletionGroup::ALL,
                                           static_cast<size_t>(get_completion_max_results()));
        }
        return;
    }

    CompletionContext context = detect_completion_context(command_context);
    const auto [command_line, command_cursor] =
        context_reusable ? command_at_cursor(raw_input, command_context.cursor)
                         : command_at_cursor(completion_scope_prefix, std::string::npos);

    switch (context) {
        case CONTEXT_COMMAND: {
            const std::string& command_raw_prefix = command_context.current_raw_prefix;
            const std::string& command_prefix = command_context.current_prefix;
            if (!ic_completion_is_hint(cenv) && shell != nullptr) {
                auto prog = bash_try_programmable_completion(shell.get(), command_line,
                                                             command_cursor, false, true);
                if (apply_programmable_completions(cenv, prog, current_line_prefix)) {
                    break;
                }
            }
            HistoryCompletionBatch history_matches;
            const bool has_history_matches =
                config::history_enabled &&
                collect_history_completion_matches(cenv, command_raw_prefix.c_str(),
                                                   history_matches, false, true);
            if (has_history_matches) {
                prepare_history_completions(history_matches, command_raw_prefix, true);
            }

            (void)add_variable_completions(cenv, command_raw_prefix);
            add_host_completions(cenv, command_raw_prefix);
            if (ic_stop_completing(cenv)) {
                return;
            }
            if (has_history_matches) {
                add_history_completion_matches(cenv, history_matches,
                                               HistoryCompletionGroup::SUCCESSFUL);
                if (ic_stop_completing(cenv)) {
                    return;
                }
            }
            add_history_file_completions(cenv, history_matches);
            cjsh_filename_completer(cenv, command_raw_prefix.c_str());
            if (ic_has_completions(cenv) && ic_stop_completing(cenv)) {
                return;
            }

            add_command_token_completions(cenv, command_prefix, command_raw_prefix.size());
            if (ic_has_completions(cenv) && ic_stop_completing(cenv)) {
                return;
            }

            if (has_history_matches) {
                add_history_completion_matches(cenv, history_matches,
                                               HistoryCompletionGroup::REMAINING);
            }
            if (ic_has_completions(cenv) && ic_stop_completing(cenv)) {
                return;
            }

            break;
        }

        case CONTEXT_PATH: {
            (void)add_variable_completions(cenv, command_context.current_raw_prefix);
            if (ic_stop_completing(cenv)) {
                return;
            }
            HistoryCompletionBatch history_matches;
            const bool has_history_matches =
                config::history_enabled &&
                collect_history_completion_matches(cenv, command_context.current_raw_prefix.c_str(),
                                                   history_matches, false, true);
            if (has_history_matches) {
                prepare_history_completions(history_matches, command_context.current_raw_prefix);
            }
            if (has_history_matches) {
                add_history_completion_matches(cenv, history_matches,
                                               HistoryCompletionGroup::SUCCESSFUL);
                if (ic_stop_completing(cenv)) {
                    return;
                }
            }
            add_history_file_completions(cenv, history_matches);
            cjsh_filename_completer(cenv, command_context.current_raw_prefix.c_str());
            if (ic_stop_completing(cenv)) {
                return;
            }
            if (has_history_matches) {
                add_history_completion_matches(cenv, history_matches,
                                               HistoryCompletionGroup::REMAINING);
            }
            break;
        }

        case CONTEXT_ARGUMENT: {
            std::string prefix_str(current_line_prefix);
            std::vector<std::string> tokens;
            tokens.reserve(command_context.words.size());
            for (const auto& word : command_context.words) {
                tokens.push_back(word.text);
            }

            (void)add_variable_completions(cenv, prefix_str);
            add_host_completions(cenv, prefix_str);
            if (ic_stop_completing(cenv)) {
                return;
            }

            bool ends_with_space = command_context.at_word_boundary;

            if (!ic_completion_is_hint(cenv) && !tokens.empty() && shell != nullptr) {
                auto prog = bash_try_programmable_completion(shell.get(), command_line,
                                                             command_cursor, false, false);
                if (apply_programmable_completions(cenv, prog, current_line_prefix)) {
                    break;
                }
            }

            HistoryCompletionBatch history_matches;
            const bool has_history_matches =
                config::history_enabled &&
                collect_history_completion_matches(cenv, current_line_prefix, history_matches,
                                                   false, true);
            if (has_history_matches) {
                prepare_history_completions(history_matches, current_line_prefix);
            }
            add_history_file_completions(cenv, history_matches);
            if (ic_stop_completing(cenv) || completion_tracker::completion_limit_hit()) {
                return;
            }

            (void)add_job_control_argument_completions(cenv, tokens, ends_with_space);

            (void)add_builtin_argument_completions(cenv, tokens, ends_with_space);

            ArgumentFileCompletion file_completion = ArgumentFileCompletion::Files;
            if (!tokens.empty()) {
                file_completion = handle_external_sub_completions(cenv, command_context);
            }

            (void)add_split_unknown_command_completions(cenv, tokens, ends_with_space, prefix_str);

            const bool offer_history =
                tokens.empty() || !completion_utils::equals_completion_token(tokens[0], "cd");
            if (has_history_matches && offer_history) {
                add_history_completion_matches(cenv, history_matches,
                                               HistoryCompletionGroup::SUCCESSFUL);
                if (ic_stop_completing(cenv)) {
                    return;
                }
            }
            if (file_completion != ArgumentFileCompletion::None) {
                cjsh_filename_completer(cenv, current_line_prefix,
                                        file_completion == ArgumentFileCompletion::Directories);
            }
            if (ic_stop_completing(cenv)) {
                return;
            }
            if (has_history_matches && offer_history) {
                add_history_completion_matches(cenv, history_matches,
                                               HistoryCompletionGroup::REMAINING);
            }
            break;
        }
    }
}

void initialize_completion_system() {
    if (config::completions_enabled) {
        ic_set_default_completer(cjsh_default_completer, nullptr);
    } else {
        ic_set_default_completer(nullptr, nullptr);
        (void)ic_enable_completion_preview(false);
        (void)ic_enable_hint(false);
        (void)ic_enable_auto_tab(false);
        (void)ic_enable_inline_help(false);
    }
    (void)ic_enable_spell_correct(g_completion_spell_correction_enabled);
    (void)ic_enable_spell_correct_on_enter(g_completion_spell_correction_on_enter_enabled);
    completion_history::enforce_history_limit();
}

void set_completion_case_sensitive(bool case_sensitive) {
    g_completion_case_sensitive = case_sensitive;
}

bool is_completion_case_sensitive() {
    return g_completion_case_sensitive;
}

void set_completion_spell_correction_enabled(bool enabled) {
    g_completion_spell_correction_enabled = enabled;
    (void)ic_enable_spell_correct(enabled);
}

bool is_completion_spell_correction_enabled() {
    return g_completion_spell_correction_enabled;
}

void set_completion_spell_correction_on_enter_enabled(bool enabled) {
    g_completion_spell_correction_on_enter_enabled = enabled;
    (void)ic_enable_spell_correct_on_enter(enabled);
}

bool is_completion_spell_correction_on_enter_enabled() {
    return g_completion_spell_correction_on_enter_enabled;
}

bool set_completion_max_results(long max_results, std::string* error_message) {
    return completion_tracker::set_completion_max_results(max_results, error_message);
}

long get_completion_max_results() {
    return completion_tracker::get_completion_max_results();
}

long get_completion_default_max_results() {
    return completion_tracker::get_completion_default_max_results();
}

long get_completion_min_allowed_results() {
    return completion_tracker::get_completion_min_allowed_results();
}

bool set_history_max_entries(long max_entries, std::string* error_message) {
    return completion_history::set_history_max_entries(max_entries, error_message);
}

long get_history_max_entries() {
    return completion_history::get_history_max_entries();
}

long get_history_default_history_limit() {
    return completion_history::get_history_default_history_limit();
}

long get_history_min_history_limit() {
    return completion_history::get_history_min_history_limit();
}

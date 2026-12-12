/*
  external_sub_completions.cpp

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

#include "external_sub_completions.h"
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <fcntl.h>
#include <signal.h>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "builtins_completions_handler.h"
#include "cjsh_filesystem.h"
#include "completion_context.h"
#include "completion_spec.h"
#include "completion_tracker.h"
#include "completion_utils.h"
#include "exec.h"
#include "file_snapshot.h"
#include "isocline.h"
#include "man_page_parser.h"
#include "shell_env.h"
#include "string_utils.h"

namespace {

using builtin_completions::CommandDoc;
using builtin_completions::CompletionEntry;
using builtin_completions::EntryKind;
using completion_specs::CompletionValueSpec;
using completion_specs::ValueRequirement;
using completion_specs::ValueSeparator;
using completion_specs::ValueType;
using man_page_parser::extract_command_summary;
using man_page_parser::is_token_allowed_for_combination;
using man_page_parser::normalize_subcommand_token;
using man_page_parser::parse_man_text;
using man_page_parser::sanitize_man_output;

std::mutex g_cache_mutex;
std::unordered_map<std::string, CommandDoc> g_memory_cache;
std::unordered_set<std::string> g_failed_targets;
std::unordered_map<std::string, std::string> g_summary_cache;
std::unordered_set<std::string> g_passive_cache_misses;
std::optional<cjsh_filesystem::FileSnapshot> g_documentation_directory_snapshot;
thread_local size_t g_documentation_lookup_depth = 0;
thread_local long g_documentation_fetch_budget = -1;  // -1 means no limit
thread_local bool g_documentation_fetch_refused = false;

bool take_documentation_fetch() {
    if (g_documentation_fetch_budget == 0) {
        g_documentation_fetch_refused = true;
        return false;
    }
    if (g_documentation_fetch_budget > 0) {
        --g_documentation_fetch_budget;
    }
    return true;
}
std::optional<std::string> lookup_summary_cache(const std::string& key) {
    std::lock_guard<std::mutex> lock(g_cache_mutex);
    auto it = g_summary_cache.find(key);
    if (it == g_summary_cache.end()) {
        return std::nullopt;
    }
    return it->second;
}

void remember_summary_cache(const std::string& key, std::string summary) {
    std::lock_guard<std::mutex> lock(g_cache_mutex);
    g_summary_cache[key] = std::move(summary);
}

bool attach_executable_path_if_missing(CommandDoc& doc, const std::string& doc_target) {
    if (!doc.executable_path.empty()) {
        return false;
    }

    std::string resolved_path = cjsh_filesystem::find_executable_in_path(doc_target);
    if (resolved_path.empty()) {
        return false;
    }

    doc.executable_path = std::move(resolved_path);
    return true;
}

std::string normalize_key(const std::string& value) {
    return string_utils::to_lower_copy(value);
}

std::string sanitize_command_for_cache(const std::string& command) {
    std::string sanitized;
    sanitized.reserve(command.size());
    for (char ch : command) {
        unsigned char uch = static_cast<unsigned char>(ch);
        if (std::isalnum(uch) != 0 || ch == '-' || ch == '_') {
            sanitized.push_back(static_cast<char>(std::tolower(uch)));
        } else {
            sanitized.push_back('_');
        }
    }
    if (sanitized.empty()) {
        sanitized = "command";
    }
    return sanitized;
}

std::optional<CommandDoc> read_cache_entries(const std::filesystem::path& path,
                                             const std::string& doc_target) {
    auto result = cjsh_filesystem::read_file_content(path.string(), true);
    if (result.is_error()) {
        return std::nullopt;
    }
    return completion_specs::parse_command_doc(doc_target, result.value());
}

bool write_cache_entries(const std::filesystem::path& path, const std::string& doc_target,
                         const CommandDoc& doc, bool replace_existing = false) {
    if (cjsh_filesystem::g_user_home_path().empty()) {
        return false;
    }
    std::error_code dir_error;
    (void)std::filesystem::create_directories(path.parent_path(), dir_error);
    if (dir_error) {
        return false;
    }

    const std::string content = completion_specs::serialize_command_doc(doc_target, doc);
    std::string temporary = path.string() + ".tmp.XXXXXX";
    const int fd = mkstemp(temporary.data());
    if (fd == -1) {
        return false;
    }
    const bool written = cjsh_filesystem::set_close_on_exec(fd).is_ok() &&
                         cjsh_filesystem::write_all(fd, content).is_ok() && fsync(fd) == 0;
    const bool closed = close(fd) == 0;
    bool published = false;
    if (written && closed) {
        // A simultaneous writer can install the first entry while generation runs.
        published = (replace_existing ? rename(temporary.c_str(), path.c_str())
                                      : link(temporary.c_str(), path.c_str())) == 0;
        // Replace an old or malformed entry, but keep a valid entry from another writer.
        if (!published && !replace_existing && errno == EEXIST &&
            !read_cache_entries(path, doc_target).has_value()) {
            published = rename(temporary.c_str(), path.c_str()) == 0;
        }
    }
    (void)unlink(temporary.c_str());
    return published;
}

struct ManLookupSettings {
    std::string program;
    std::vector<std::string> environment;
};

// Read shell settings on the main thread.
ManLookupSettings read_man_lookup_settings() {
    ManLookupSettings settings{"man", exec_utils::environment_snapshot()};
    if (cjsh_env::shell_variable_is_set("CJSH_MAN_PATH")) {
        std::string env_path = cjsh_env::get_shell_variable_value("CJSH_MAN_PATH");
        std::filesystem::path man_path = cjsh_filesystem::normalize_override_path(env_path);
        std::error_code ec;
        settings.program = (man_path.empty() || !std::filesystem::exists(man_path, ec))
                               ? std::string{}
                               : man_path.string();
    }
    return settings;
}

// Set before generate-completions starts its workers and cleared after they join.
const ManLookupSettings* g_worker_man_settings = nullptr;

std::vector<std::string> man_page_args(const std::string& man, const std::string& target) {
    // Set the pager without a man option. Paths with '=' cannot pass through env.
    if (man.find('=') == std::string::npos) {
        return {"/usr/bin/env", "MANPAGER=cat", "PAGER=cat", man, target};
    }
    return {man, "-P", "cat", target};
}

std::string fetch_man_page_text(const std::string& target) {
    // a target with a leading '-' would reach man as an option.
    if (config::secure_mode || target.empty() || target.front() == '-') {
        return {};
    }
    const ManLookupSettings settings =
        g_worker_man_settings != nullptr ? *g_worker_man_settings : read_man_lookup_settings();
    const std::string& man = settings.program;
    if (man.empty()) {
        return {};
    }

    auto output =
        exec_utils::capture_spawned_output(man_page_args(man, target), settings.environment);
    if (output.success && !output.output.empty()) {
        return sanitize_man_output(output.output);
    }

    return {};
}

CommandDoc fetch_command_doc(const std::string& target, bool attach_executable_path) {
    std::string man_text = fetch_man_page_text(target);
    CommandDoc doc;
    if (!man_text.empty()) {
        doc = parse_man_page_completion_spec(target, man_text);
    } else {
        doc.summary_present = true;
    }
    if (attach_executable_path) {
        (void)attach_executable_path_if_missing(doc, target);
    }
    return doc;
}

using DocumentationClock = std::chrono::steady_clock;

struct PendingManPage {
    std::string target;
    std::filesystem::path cache_path;
    DocumentationClock::time_point deadline;
    exec_utils::SpawnedOutput child;
    std::string output;
};

pid_t cancelled_man_reader = -1;

void cancel_man_reader(PendingManPage& reader) {
    if (reader.child.fd >= 0) {
        cjsh_filesystem::safe_close(reader.child.fd);
    }
    pid_t result = -1;
    if (reader.child.pid > 0) {
        do {
            result = waitpid(reader.child.pid, nullptr, WNOHANG);
        } while (result < 0 && errno == EINTR);
    }
    if (result == 0) {
        (void)kill(-reader.child.pid, SIGKILL);
        cancelled_man_reader = reader.child.pid;
    }
    reader.child = {};
}

bool poll_man_reader(PendingManPage& reader, bool cancel) {
    if (cancel || reader.child.pid < 0 || DocumentationClock::now() >= reader.deadline) {
        cancel_man_reader(reader);
        return true;
    }

    if (reader.child.fd >= 0) {
        constexpr size_t max_output = 4 * 1024 * 1024;
        char chunk[4096];
        for (size_t i = 0; i < 16; ++i) {
            const ssize_t count = read(reader.child.fd, chunk, sizeof(chunk));
            if (count > 0 && reader.output.size() <= max_output - static_cast<size_t>(count)) {
                reader.output.append(chunk, static_cast<size_t>(count));
            } else if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
                return false;
            } else if (count == 0) {
                cjsh_filesystem::safe_close(reader.child.fd);
                reader.child.fd = -1;
                break;
            } else {
                cancel_man_reader(reader);
                return true;
            }
        }
        if (reader.child.fd >= 0) {
            return false;
        }
    }

    int status = 0;
    const pid_t pid = waitpid(reader.child.pid, &status, WNOHANG);
    if (pid == 0 || (pid < 0 && errno == EINTR)) {
        return false;
    }
    reader.child.pid = -1;
    if (pid < 0) {
        return true;
    }

    CommandDoc doc;
    doc.summary_present = true;
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        doc = parse_man_page_completion_spec(reader.target, reader.output);
    }
    (void)attach_executable_path_if_missing(doc, reader.target);
    (void)write_cache_entries(reader.cache_path, reader.target, doc);
    const auto key = normalize_key(reader.target);
    std::lock_guard<std::mutex> lock(g_cache_mutex);
    (void)g_passive_cache_misses.erase(key);
    if (doc.entries.empty() && doc.summary.empty()) {
        (void)g_failed_targets.insert(key);
    } else {
        (void)g_failed_targets.erase(key);
    }
    g_summary_cache[key] = doc.summary.empty() ? doc.executable_path : doc.summary;
    g_memory_cache[key] = std::move(doc);
    return true;
}

bool update_man_reader(void* arg, bool cancel) noexcept {
    auto reader = std::unique_ptr<PendingManPage>(static_cast<PendingManPage*>(arg));
    try {
        if (!poll_man_reader(*reader, cancel)) {
            (void)reader.release();
            return false;
        }
    } catch (...) {
        cancel_man_reader(*reader);
    }
    return true;
}

void defer_man_reader(ic_completion_env_t* cenv, const std::string& target,
                      const std::filesystem::path& cache_path, bool adds_candidates) {
    if (config::secure_mode || target.empty() || target.front() == '-') {
        return;
    }
    reap_cancelled_completion_reader();
    if (cancelled_man_reader > 0) {
        return;
    }
    const auto settings = read_man_lookup_settings();
    if (settings.program.empty()) {
        return;
    }
    auto reader = std::make_unique<PendingManPage>(PendingManPage{
        target, cache_path, DocumentationClock::now() + std::chrono::seconds(3), {}, {}});
    if (!ic_set_completion_poll(cenv, update_man_reader, reader.get(), adds_candidates)) {
        return;
    }
    PendingManPage* pending = reader.release();
    pending->child = exec_utils::spawn_output_reader(man_page_args(settings.program, target),
                                                     settings.environment, true);
    if (pending->child.fd >= 0) {
        const int flags = fcntl(pending->child.fd, F_GETFL);
        if (flags < 0 || fcntl(pending->child.fd, F_SETFL, flags | O_NONBLOCK) < 0) {
            cancel_man_reader(*pending);
        }
    }
}

CommandDoc load_entries_for_target(const std::string& doc_target, bool allow_fetch,
                                   bool attach_executable_path = false,
                                   bool update_memory_cache = true,
                                   ic_completion_env_t* cenv = nullptr) {
    if (doc_target.empty()) {
        return {};
    }
    const ScopedCompletionDocumentationLookup documentation_lookup;

    std::string key = normalize_key(doc_target);
    std::filesystem::path cache_path = cjsh_filesystem::g_cjsh_generated_completions_path() /
                                       (sanitize_command_for_cache(doc_target) + ".txt");

    auto update_cache_maps = [&](const CommandDoc& doc, bool should_update_memory_cache = true) {
        std::lock_guard<std::mutex> lock(g_cache_mutex);
        if (should_update_memory_cache) {
            g_memory_cache[key] = doc;
        }
        (void)g_passive_cache_misses.erase(key);
        if (doc.entries.empty() && doc.summary.empty()) {
            (void)g_failed_targets.insert(key);
        } else {
            (void)g_failed_targets.erase(key);
        }
    };

    if (auto registered_doc = completion_specs::lookup_registered_command_doc(doc_target);
        registered_doc.has_value()) {
        CommandDoc doc = std::move(*registered_doc);
        doc.summary_present = !doc.summary.empty();
        doc.authored = true;
        update_cache_maps(doc, false);
        return doc;
    }

    std::optional<CommandDoc> memoized_doc;
    {
        std::lock_guard<std::mutex> lock(g_cache_mutex);
        auto memo_it = g_memory_cache.find(key);
        if (memo_it != g_memory_cache.end()) {
            memoized_doc = memo_it->second;
        }
    }
    if (memoized_doc.has_value()) {
        CommandDoc doc = std::move(*memoized_doc);
        if (attach_executable_path && doc.executable_path.empty() &&
            attach_executable_path_if_missing(doc, doc_target)) {
            update_cache_maps(doc);
        }
        return doc;
    }

    if (const auto* builtin_doc = builtin_completions::lookup_builtin_command_doc(doc_target)) {
        CommandDoc doc = *builtin_doc;
        doc.summary_present = !doc.summary.empty();
        doc.authored = true;
        update_cache_maps(doc, update_memory_cache);
        return doc;
    }

    {
        std::lock_guard<std::mutex> lock(g_cache_mutex);
        if (g_failed_targets.find(key) != g_failed_targets.end()) {
            return {};
        }
        if (!allow_fetch && g_passive_cache_misses.count(key) != 0) {
            return {};
        }
    }

    const bool has_home = !cjsh_filesystem::g_user_home_path().empty();
    if (auto cached_doc_opt = has_home ? read_cache_entries(cache_path, doc_target) : std::nullopt;
        cached_doc_opt.has_value()) {
        CommandDoc cached_doc = std::move(*cached_doc_opt);
        cached_doc.summary_present = true;
        if (attach_executable_path && cached_doc.executable_path.empty()) {
            (void)attach_executable_path_if_missing(cached_doc, doc_target);
        }

        update_cache_maps(cached_doc, update_memory_cache);
        return cached_doc;
    }

    if (!allow_fetch || !take_documentation_fetch()) {
        // Only memoize a missing file. An existing malformed file may be fixed
        // in place, without changing its containing directory's timestamps.
        struct stat cache_info{};
        if (has_home && lstat(cache_path.c_str(), &cache_info) != 0 && errno == ENOENT) {
            std::lock_guard<std::mutex> lock(g_cache_mutex);
            if (g_passive_cache_misses.size() >= 2048) {
                g_passive_cache_misses.clear();
            }
            g_passive_cache_misses.insert(key);
        }
        return {};
    }

    if (ic_completion_can_defer(cenv)) {
        defer_man_reader(cenv, doc_target, cache_path, update_memory_cache);
        g_documentation_fetch_refused = true;
        return {};
    }
    CommandDoc doc = fetch_command_doc(doc_target, attach_executable_path);
    (void)write_cache_entries(cache_path, doc_target, doc);

    update_cache_maps(doc, update_memory_cache);
    return doc;
}

struct ResolvedCompletionContext {
    std::vector<CompletionEntry> entries;
    std::optional<CompletionEntry> pending_value;
    std::unordered_set<std::string> used_names;
    std::unordered_set<std::string> used_conflicts;
    std::vector<std::string> command_path;
    std::size_t positional_count{0};
    bool options_enabled{true};
    bool authored{false};
};

const CompletionEntry* find_entry(const std::vector<CompletionEntry>& entries, EntryKind kind,
                                  const std::string& token) {
    auto it = std::find_if(entries.begin(), entries.end(), [&](const CompletionEntry& entry) {
        if (entry.kind != kind) {
            return false;
        }
        const auto names = completion_specs::entry_names(entry);
        return std::any_of(names.begin(), names.end(), [&](const auto& name) {
            return completion_utils::equals_completion_token(name, token);
        });
    });
    return it == entries.end() ? nullptr : &*it;
}

void remember_used_entry(ResolvedCompletionContext& context, const CompletionEntry& entry) {
    for (const auto& name : completion_specs::entry_names(entry)) {
        context.used_names.insert(normalize_key(name));
    }
    for (const auto& conflict : entry.conflicts) {
        context.used_conflicts.insert(normalize_key(conflict));
    }
}

ResolvedCompletionContext resolve_completion_context(const std::vector<std::string>& tokens,
                                                     std::size_t stable_count, bool allow_fetch,
                                                     bool attach_executable_path,
                                                     ic_completion_env_t* cenv) {
    ResolvedCompletionContext context;
    if (tokens.empty()) {
        return context;
    }

    std::string current_doc = tokens[0];
    CommandDoc current_doc_data =
        load_entries_for_target(current_doc, allow_fetch, attach_executable_path, true, cenv);
    context.entries = current_doc_data.entries;
    context.authored = current_doc_data.authored;
    context.command_path.push_back(tokens[0]);

    std::size_t max_depth = std::min(stable_count, tokens.size());
    for (std::size_t index = 1; index < max_depth; ++index) {
        const std::string& token = tokens[index];

        if (context.pending_value.has_value()) {
            context.pending_value.reset();
            continue;
        }

        if (token == "--") {
            context.options_enabled = false;
            continue;
        }

        std::string option_token = token;
        bool has_inline_value = false;
        std::size_t equals = token.find('=');
        if (equals != std::string::npos && equals != 0) {
            option_token = token.substr(0, equals);
            has_inline_value = true;
        }

        if (context.options_enabled && !option_token.empty() && option_token.front() == '-') {
            const CompletionEntry* option =
                find_entry(context.entries, EntryKind::Option, option_token);
            if (option != nullptr) {
                remember_used_entry(context, *option);
                if (!has_inline_value && option->value.requirement == ValueRequirement::Required) {
                    context.pending_value = *option;
                } else if (!has_inline_value &&
                           option->value.requirement == ValueRequirement::Optional &&
                           option->value.separator != ValueSeparator::Equals &&
                           index + 1 == max_depth) {
                    context.pending_value = *option;
                }
            }
            continue;
        }

        const CompletionEntry* subcommand =
            context.options_enabled ? find_entry(context.entries, EntryKind::Subcommand, token)
                                    : nullptr;
        if (subcommand != nullptr) {
            remember_used_entry(context, *subcommand);
            context.command_path.push_back(subcommand->text);
            current_doc.push_back('-');
            current_doc += subcommand->text;

            if (!subcommand->children.empty()) {
                context.entries = subcommand->children;
            } else {
                CommandDoc nested_doc =
                    load_entries_for_target(current_doc, allow_fetch, false, true, cenv);
                context.entries = std::move(nested_doc.entries);
                context.authored = nested_doc.authored;
            }
            context.pending_value.reset();
            context.positional_count = 0;
            context.options_enabled = true;
            continue;
        }

        ++context.positional_count;
    }

    return context;
}

bool constraint_is_satisfied(const std::unordered_set<std::string>& used_names,
                             const std::string& name) {
    return used_names.find(normalize_key(name)) != used_names.end();
}

bool entry_is_available(const CompletionEntry& entry, const ResolvedCompletionContext& context) {
    if (!entry.repeatable) {
        for (const auto& name : completion_specs::entry_names(entry)) {
            if (constraint_is_satisfied(context.used_names, name)) {
                return false;
            }
        }
    }
    for (const auto& name : completion_specs::entry_names(entry)) {
        if (constraint_is_satisfied(context.used_conflicts, name)) {
            return false;
        }
    }
    for (const auto& conflict : entry.conflicts) {
        if (constraint_is_satisfied(context.used_names, conflict)) {
            return false;
        }
    }
    return std::all_of(entry.dependencies.begin(), entry.dependencies.end(),
                       [&](const auto& dependency) {
                           return constraint_is_satisfied(context.used_names, dependency);
                       });
}

const CompletionEntry* positional_entry_for_index(const std::vector<CompletionEntry>& entries,
                                                  std::size_t index) {
    const CompletionEntry* variadic_fallback = nullptr;
    std::size_t inferred_index = 0;
    for (const auto& entry : entries) {
        if (entry.kind != EntryKind::Positional) {
            continue;
        }
        ++inferred_index;
        std::size_t declared_index =
            entry.positional_index == 0 ? inferred_index : entry.positional_index;
        if (declared_index == index) {
            return &entry;
        }
        if (entry.variadic && declared_index <= index) {
            variadic_fallback = &entry;
        }
    }
    return variadic_fallback;
}

std::vector<completion_specs::DynamicCompletionCandidate> collect_value_candidates(
    const CompletionEntry& entry, const std::vector<std::string>& tokens,
    const ResolvedCompletionContext& context, const std::string& current_value,
    bool allow_dynamic) {
    std::vector<completion_specs::DynamicCompletionCandidate> candidates;
    candidates.reserve(entry.value.choices.size());
    for (const auto& choice : entry.value.choices) {
        candidates.push_back({choice, entry.description});
    }

    if (!allow_dynamic) {
        return candidates;
    }

    std::string provider = entry.value.dynamic_provider;
    if (provider.empty()) {
        provider = completion_specs::default_provider_for_value_type(entry.value.type);
    }
    if (provider.empty()) {
        return candidates;
    }

    completion_specs::DynamicCompletionRequest request;
    request.command = tokens.empty() ? std::string{} : tokens.front();
    request.command_path = context.command_path;
    if (tokens.size() > 1) {
        request.arguments.assign(tokens.begin() + 1, tokens.end());
    }
    request.argument_index = context.positional_count + 1;
    request.current_value = current_value;
    std::error_code cwd_error;
    request.working_directory = std::filesystem::current_path(cwd_error).string();
    request.value = entry.value;

    auto dynamic = completion_specs::request_dynamic_completions(provider, request);
    candidates.insert(candidates.end(), std::make_move_iterator(dynamic.begin()),
                      std::make_move_iterator(dynamic.end()));
    return candidates;
}

ArgumentFileCompletion file_completion_for_slot(const CompletionEntry& entry, bool authored,
                                                bool added_values) {
    switch (entry.value.type) {
        case ValueType::Directory:
            return ArgumentFileCompletion::Directories;
        case ValueType::Branch:
        case ValueType::Enum:
        case ValueType::Command:
        case ValueType::Process:
            // A man page can give a wrong type. Show files instead of an empty menu.
            return authored || added_values ? ArgumentFileCompletion::None
                                            : ArgumentFileCompletion::Files;
        default:
            return ArgumentFileCompletion::Files;
    }
}

}  // namespace

void reap_cancelled_completion_reader() {
    if (cancelled_man_reader > 0) {
        const pid_t pid = waitpid(cancelled_man_reader, nullptr, WNOHANG);
        if (pid > 0 || (pid < 0 && errno == ECHILD)) {
            cancelled_man_reader = -1;
        }
    }
}

ScopedManLookupSnapshot::ScopedManLookupSnapshot() {
    g_worker_man_settings = new ManLookupSettings(read_man_lookup_settings());
}

ScopedManLookupSnapshot::~ScopedManLookupSnapshot() {
    delete g_worker_man_settings;
    g_worker_man_settings = nullptr;
}

ScopedCompletionDocumentationLookup::ScopedCompletionDocumentationLookup() {
    if (g_documentation_lookup_depth == 0 && !cjsh_filesystem::g_user_home_path().empty()) {
        const auto snapshot = cjsh_filesystem::FileSnapshot::read(
            cjsh_filesystem::g_cjsh_generated_completions_path());
        std::lock_guard<std::mutex> lock(g_cache_mutex);
        if (!g_documentation_directory_snapshot ||
            !g_documentation_directory_snapshot->can_reuse_cached_data(snapshot)) {
            g_passive_cache_misses.clear();
            g_documentation_directory_snapshot = snapshot;
        }
    }
    ++g_documentation_lookup_depth;
}

ScopedCompletionDocumentationLookup::~ScopedCompletionDocumentationLookup() {
    --g_documentation_lookup_depth;
}

ScopedDocumentationFetchBudget::ScopedDocumentationFetchBudget(long fetches)
    : previous_(g_documentation_fetch_budget) {
    g_documentation_fetch_budget = fetches;
}

long ScopedDocumentationFetchBudget::remaining() const {
    return g_documentation_fetch_budget;
}

ScopedDocumentationFetchBudget::~ScopedDocumentationFetchBudget() {
    g_documentation_fetch_budget = previous_;
}

completion_specs::CommandDoc parse_man_page_completion_spec(const std::string& command,
                                                            const std::string& man_text) {
    completion_specs::CommandDoc doc;
    std::string cleaned = sanitize_man_output(man_text);
    doc.entries = parse_man_text(command, cleaned);
    doc.summary = extract_command_summary(command, cleaned);
    doc.summary_present = true;
    return doc;
}

std::string get_command_summary(const std::string& command, bool allow_fetch,
                                ic_completion_env_t* cenv) {
    if (command.empty()) {
        return {};
    }
    const ScopedCompletionDocumentationLookup documentation_lookup;

    std::string key = normalize_key(command);
    if (auto cached = lookup_summary_cache(key); cached.has_value()) {
        return *cached;
    }

    g_documentation_fetch_refused = false;
    CommandDoc doc = load_entries_for_target(command, allow_fetch, true, false, cenv);
    // A lookup that the reader budget refused can still fetch on a later Tab.
    const bool fetched = allow_fetch && !g_documentation_fetch_refused;
    std::string summary;
    if (!doc.summary.empty()) {
        summary = doc.summary;
    } else if (!doc.executable_path.empty()) {
        summary = doc.executable_path;
    }

    // A cache-only hint must not prevent a later Tab completion from fetching
    // documentation that has not been loaded yet.
    if (fetched || !summary.empty()) {
        remember_summary_cache(key, summary);
    }
    return summary;
}

CompletionCacheTargetResult regenerate_external_completion_cache_target(const std::string& target,
                                                                        bool force_refresh,
                                                                        bool discover_subcommands) {
    CompletionCacheTargetResult result;
    if (target.empty()) {
        return result;
    }

    std::string normalized_target = normalize_key(target);
    {
        std::lock_guard<std::mutex> lock(g_cache_mutex);
        (void)g_memory_cache.erase(normalized_target);
        (void)g_failed_targets.erase(normalized_target);
        (void)g_summary_cache.erase(normalized_target);
        (void)g_passive_cache_misses.erase(normalized_target);
    }

    CommandDoc doc;
    if (force_refresh && !completion_specs::lookup_registered_command_doc(target) &&
        !builtin_completions::lookup_builtin_command_doc(target)) {
        const ScopedCompletionDocumentationLookup documentation_lookup;
        doc = fetch_command_doc(target, true);
        if (doc.entries.empty() && doc.summary.empty()) {
            return result;
        }
        const auto cache_path = cjsh_filesystem::g_cjsh_generated_completions_path() /
                                (sanitize_command_for_cache(target) + ".txt");
        if (!write_cache_entries(cache_path, target, doc, true)) {
            return result;
        }
    } else {
        // the disk cache holds the result, so do not keep every target in memory.
        doc = load_entries_for_target(target, true, true, false);
    }
    result.generated = !doc.entries.empty() || !doc.summary.empty();

    if (!discover_subcommands) {
        return result;
    }

    for (const auto& entry : doc.entries) {
        if (entry.kind != EntryKind::Subcommand) {
            continue;
        }

        std::string subcommand = normalize_subcommand_token(entry.text);
        if (!is_token_allowed_for_combination(subcommand)) {
            continue;
        }

        result.discovered_targets.push_back(std::string(target).append("-").append(subcommand));
    }

    return result;
}

ArgumentFileCompletion handle_external_sub_completions(
    ic_completion_env_t* cenv, const completion_context::CommandLineContext& command_context) {
    if (cenv == nullptr) {
        return ArgumentFileCompletion::Files;
    }
    if (ic_stop_completing(cenv)) {
        return ArgumentFileCompletion::Files;
    }

    const std::vector<std::string>& tokens = command_context.effective_tokens;
    if (tokens.empty()) {
        return ArgumentFileCompletion::Files;
    }

    bool ends_with_space = command_context.at_word_boundary;

    std::size_t stable_count = tokens.size();
    if (!ends_with_space && !tokens.empty()) {
        stable_count = tokens.size() - 1;
    }
    if (stable_count == 0) {
        stable_count = 1;
    }

    std::string current_prefix;
    if (!ends_with_space && !tokens.empty()) {
        current_prefix = command_context.current_prefix;
    }

    const bool is_hint = ic_completion_is_hint(cenv);
    const bool allow_fetch = !is_hint && config::completion_learning_enabled &&
                             !cjsh_filesystem::find_executable_in_path(tokens.front()).empty();

    auto context = resolve_completion_context(tokens, stable_count, allow_fetch, !is_hint, cenv);
    long delete_before = command_context.current_raw_prefix.empty()
                             ? 0
                             : static_cast<long>(command_context.current_raw_prefix.size());
    std::size_t added = 0;

    auto add_value_completions = [&](const CompletionEntry& entry, const std::string& value_prefix,
                                     const std::string& replacement_base) {
        const std::size_t added_before = added;
        std::unordered_set<std::string> seen_values;
        auto values = collect_value_candidates(entry, tokens, context, value_prefix, !is_hint);
        std::stable_partition(values.begin(), values.end(), [&](const auto& candidate) {
            return completion_tracker::is_completion_preferred(
                (replacement_base + candidate.value).c_str(), delete_before);
        });
        for (const auto& candidate : values) {
            if (completion_tracker::completion_limit_hit() || ic_stop_completing(cenv) ||
                added >= 120) {
                break;
            }
            if (candidate.value.empty() || !seen_values.insert(candidate.value).second ||
                !completion_utils::matches_completion_prefix(candidate.value, value_prefix)) {
                continue;
            }

            std::string insert_text = replacement_base + candidate.value;
            if (!insert_text.empty() && insert_text.back() != ' ') {
                insert_text.push_back(' ');
            }
            std::string source =
                candidate.description.empty()
                    ? (!entry.description.empty() ? entry.description : entry.value.name)
                    : candidate.description;
            if (entry.deprecated) {
                source.insert(0, "deprecated · ");
            }
            if (!completion_tracker::safe_add_completion_prim_with_source(
                    cenv, insert_text.c_str(), nullptr, nullptr, source.c_str(), delete_before,
                    0)) {
                break;
            }
            ++added;
        }
        return file_completion_for_slot(entry, context.authored, added > added_before);
    };

    std::optional<CompletionEntry> value_entry = context.pending_value;
    std::string value_prefix = current_prefix;
    std::string replacement_base;

    if (!value_entry.has_value() && context.options_enabled && !current_prefix.empty() &&
        current_prefix.front() == '-') {
        std::size_t equals = current_prefix.find('=');
        if (equals != std::string::npos) {
            std::string option_name = current_prefix.substr(0, equals);
            const CompletionEntry* option =
                find_entry(context.entries, EntryKind::Option, option_name);
            if (option != nullptr && option->value.requirement != ValueRequirement::None) {
                value_entry = *option;
                replacement_base = current_prefix.substr(0, equals + 1);
                value_prefix = current_prefix.substr(equals + 1);
            }
        }
    }

    if (value_entry.has_value()) {
        return add_value_completions(*value_entry, value_prefix, replacement_base);
    }

    ArgumentFileCompletion file_completion = ArgumentFileCompletion::Files;
    const CompletionEntry* positional =
        positional_entry_for_index(context.entries, context.positional_count + 1);
    if (positional != nullptr &&
        (!context.options_enabled || current_prefix.empty() || current_prefix.front() != '-')) {
        file_completion = add_value_completions(*positional, current_prefix, {});
    }

    struct Candidate {
        std::string insert_text;
        const CompletionEntry* entry;
    };
    std::vector<Candidate> candidates;
    for (const auto& entry : context.entries) {
        if (entry.kind == EntryKind::Positional || !entry_is_available(entry, context)) {
            continue;
        }
        if (!context.options_enabled &&
            (entry.kind == EntryKind::Option || entry.kind == EntryKind::Subcommand)) {
            continue;
        }

        for (std::string candidate_name : completion_specs::entry_names(entry)) {
            if (entry.kind == EntryKind::Subcommand) {
                candidate_name = normalize_subcommand_token(candidate_name);
            }

            if (!current_prefix.empty() &&
                !completion_utils::matches_completion_prefix(candidate_name, current_prefix)) {
                continue;
            }

            std::string insert_text = candidate_name;
            bool append_space = entry.kind == EntryKind::Subcommand;
            if (entry.kind == EntryKind::Option) {
                if (entry.value.requirement != ValueRequirement::None &&
                    entry.value.separator == ValueSeparator::Equals) {
                    insert_text.push_back('=');
                } else {
                    append_space = true;
                }
            }

            if (append_space && !insert_text.empty() && insert_text.back() != ' ') {
                insert_text.push_back(' ');
            }

            candidates.push_back({std::move(insert_text), &entry});
        }
    }
    std::stable_partition(candidates.begin(), candidates.end(), [&](const Candidate& candidate) {
        return completion_tracker::is_completion_preferred(candidate.insert_text.c_str(),
                                                           delete_before);
    });
    for (const auto& candidate : candidates) {
        if (completion_tracker::completion_limit_hit() || ic_stop_completing(cenv) ||
            added >= 120) {
            break;
        }
        const auto& entry = *candidate.entry;
        std::string source = entry.description.empty()
                                 ? (entry.kind == EntryKind::Subcommand ? "subcommand" : "option")
                                 : entry.description;
        if (entry.deprecated) {
            source.insert(0, "deprecated · ");
        }

        if (!completion_tracker::safe_add_completion_prim_with_source(
                cenv, candidate.insert_text.c_str(), nullptr, nullptr, source.c_str(),
                delete_before, 0)) {
            return file_completion;
        }
        ++added;
    }
    return file_completion;
}

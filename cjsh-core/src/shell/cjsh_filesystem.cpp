/*
  cjsh_filesystem.cpp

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

#include "cjsh_filesystem.h"
#include "file_snapshot.h"

#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "completion_history.h"
#include "error_out.h"
#include "parser.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "signal_handler.h"

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

// centralize shell paths, executable lookup, descriptor helpers, and startup-file
// loading. cjsh.cpp chooses lifecycle stages; this layer enforces storage, dialect,
// and file-access policy without turning optional resources into startup failures.
namespace cjsh_filesystem {

namespace {
enum class CacheUsage : std::uint8_t;
std::string resolve_command_with_cache(const std::string& name, CacheUsage usage);
}  // namespace

// an unset or empty HOME uses the account database. an empty result means that
// the session has no home: startup files, history, and caches are not used.
std::filesystem::path find_user_home() {
    std::string home = cjsh_env::get_shell_variable_value("HOME");
    if (home.empty()) {
        const struct passwd* pw = getpwuid(getuid());
        if (pw != nullptr && pw->pw_dir != nullptr) {
            home = pw->pw_dir;
        }
    }
    return home;
}

// capture the home lazily for persistent shell paths. later variable changes do
// not relocate already selected storage.
const std::filesystem::path& g_user_home_path() {
    static const std::filesystem::path path = find_user_home();
    return path;
}

namespace {
// expand only ~ and ~/ against the shell's captured home. configuration path
// overrides are not command text and do not perform general word expansion.
std::filesystem::path expand_leading_tilde_path(std::string_view raw_value) {
    std::filesystem::path candidate;
    // Without a home directory, "~" stays empty, never relative to the working directory.
    if (g_user_home_path().empty() && (raw_value == "~" || raw_value.rfind("~/", 0) == 0)) {
        return candidate;
    }

    if (raw_value == "~") {
        candidate = g_user_home_path();
    } else if (raw_value.rfind("~/", 0) == 0) {
        // An empty rest appends the separator: ~/ is the home directory with a slash.
        candidate = g_user_home_path();
        candidate /= std::string(raw_value.substr(2));
    } else {
        candidate = std::filesystem::path(raw_value);
    }

    return candidate;
}

bool path_exists(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::exists(path, ec) && !ec;
}

bool path_is_directory(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::is_directory(path, ec) && !ec;
}

bool path_is_regular_file(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec) && !ec;
}

void close_fd_if_valid(int fd) {
    if (fd >= 0) {
        (void)::close(fd);
    }
}

// own temporary descriptors across early returns. release is reserved for the
// point where ownership passes to a caller or a redirection's target descriptor.
class ScopedFd {
   public:
    explicit ScopedFd(int fd = -1) : fd_(fd) {
    }

    ~ScopedFd() {
        close_fd_if_valid(fd_);
    }

    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;

    ScopedFd(ScopedFd&& other) noexcept : fd_(other.release()) {
    }

    int get() const {
        return fd_;
    }

    int release() {
        int released = fd_;
        fd_ = -1;
        return released;
    }

   private:
    int fd_;
};
}  // namespace

// settle relative overrides against the current directory without requiring the
// target to exist. lexical normalization keeps symlinks unresolved, unlike the
// executable-identity normalization used later in this file.
std::filesystem::path normalize_override_path(std::string_view raw_value) {
    if (raw_value.empty()) {
        return {};
    }

    std::filesystem::path candidate = expand_leading_tilde_path(raw_value);
    if (candidate.empty()) {
        return {};
    }

    std::error_code abs_ec;
    if (!candidate.is_absolute()) {
        auto absolute_candidate = std::filesystem::absolute(candidate, abs_ec);
        if (!abs_ec) {
            candidate = std::move(absolute_candidate);
        }
    }

    return candidate.lexically_normal();
}

namespace {
// Without a home directory, a path under it stays empty. A relative path would put
// files in the working directory.
std::filesystem::path join_nonempty(const std::filesystem::path& base, const char* tail) {
    return base.empty() ? std::filesystem::path() : base / tail;
}
std::filesystem::path xdg_root(const char* variable, const char* home_default) {
    const std::filesystem::path base(cjsh_env::get_shell_variable_value(variable));
    return base.is_absolute() ? base / "cjsh" : join_nonempty(g_user_home_path(), home_default);
}
}  // namespace

// cjsh.cpp settles command-line and environment override precedence before these
// first-use caches are consulted. the default config and cache roots are separate;
// changing the configuration directory does not relocate cache storage.
const std::filesystem::path& g_cjsh_config_path() {
    static const std::filesystem::path path = config::config_directory.empty()
                                                  ? xdg_root("XDG_CONFIG_HOME", ".config/cjsh")
                                                  : std::filesystem::path(config::config_directory);
    return path;
}

const std::filesystem::path& g_cjsh_cache_path() {
    static const std::filesystem::path path = xdg_root("XDG_CACHE_HOME", ".cache/cjsh");
    return path;
}

// native startup files prefer HOME by default, with the config root as fallback.
// an explicit config directory makes primary and alternate paths share that root.
const std::filesystem::path& g_cjsh_profile_path() {
    static const std::filesystem::path path = join_nonempty(
        config::config_directory.empty() ? g_user_home_path() : g_cjsh_config_path(), ".cjprofile");
    return path;
}

const std::filesystem::path& g_cjsh_env_path() {
    static const std::filesystem::path path = join_nonempty(
        config::config_directory.empty() ? g_user_home_path() : g_cjsh_config_path(), ".cjshenv");
    return path;
}

const std::filesystem::path& g_cjsh_source_path() {
    static const std::filesystem::path path = join_nonempty(
        config::config_directory.empty() ? g_user_home_path() : g_cjsh_config_path(), ".cjshrc");
    return path;
}

const std::filesystem::path& g_cjsh_logout_path() {
    static const std::filesystem::path path = join_nonempty(
        config::config_directory.empty() ? g_user_home_path() : g_cjsh_config_path(), ".cjlogout");
    return path;
}

const std::filesystem::path& g_cjsh_profile_alt_path() {
    static const std::filesystem::path path = join_nonempty(g_cjsh_config_path(), ".cjprofile");
    return path;
}

const std::filesystem::path& g_cjsh_env_alt_path() {
    static const std::filesystem::path path = join_nonempty(g_cjsh_config_path(), ".cjshenv");
    return path;
}

const std::filesystem::path& g_cjsh_source_alt_path() {
    static const std::filesystem::path path = join_nonempty(g_cjsh_config_path(), ".cjshrc");
    return path;
}

const std::filesystem::path& g_cjsh_logout_alt_path() {
    static const std::filesystem::path path = join_nonempty(g_cjsh_config_path(), ".cjlogout");
    return path;
}

namespace {
struct HistoryPathState {
    std::filesystem::path path;
    std::optional<std::string> override_value;
    bool finalized = false;
};

HistoryPathState& history_path_state() {
    static HistoryPathState state;
    return state;
}
}  // namespace

// history follows startup changes to its override. after finalization, retain an
// already selected path; if history was never consulted, look it up on first use.
const std::filesystem::path& g_cjsh_history_path() {
    auto& state = history_path_state();
    if (!state.override_value || !state.finalized) {
        const bool cjsh_path_set = cjsh_env::shell_variable_is_set("CJSH_HISTORY_FILE");
        std::string custom_history =
            cjsh_env::get_shell_variable_value(cjsh_path_set ? "CJSH_HISTORY_FILE" : "HISTFILE");
        if (!state.override_value || *state.override_value != custom_history) {
            state.path = custom_history.empty() ? join_nonempty(g_cjsh_cache_path(), "history.txt")
                                                : normalize_override_path(custom_history);
            state.override_value = std::move(custom_history);
        }
    }
    return state.path;
}

void finalize_history_path() {
    auto& state = history_path_state();
    // refresh an early startup lookup, but leave scripts that never used history lazy.
    if (state.override_value) {
        (void)g_cjsh_history_path();
    }
    state.finalized = true;
}

const std::filesystem::path& g_cjsh_first_boot_path() {
    static const std::filesystem::path path = join_nonempty(g_cjsh_cache_path(), ".first_boot");
    return path;
}

const std::filesystem::path& g_cjsh_generated_completions_path() {
    static const std::filesystem::path path =
        join_nonempty(g_cjsh_cache_path(), "generated_completions");
    return path;
}

namespace {
std::string describe_errno(int err) {
    return std::system_category().message(err);
}

constexpr const char* kDefaultCjshArgv0 = "cjsh";

std::string strip_login_prefix(std::string token) {
    if (!token.empty() && token.front() == '-') {
        (void)token.erase(token.begin());
    }
    return token;
}

// executable identity benefits from resolving symlinks. degrade to partial or
// lexical normalization when the filesystem cannot resolve the entire path.
std::filesystem::path normalize_path(const std::filesystem::path& raw_path) {
    if (raw_path.empty()) {
        return raw_path;
    }

    std::error_code ec;
    std::filesystem::path canonical = std::filesystem::canonical(raw_path, ec);
    if (!ec && !canonical.empty()) {
        return canonical;
    }

    ec.clear();
    std::filesystem::path weakly_canonical_path = std::filesystem::weakly_canonical(raw_path, ec);
    if (!ec && !weakly_canonical_path.empty()) {
        return weakly_canonical_path;
    }

    return raw_path.lexically_normal();
}

// ask the platform for the running image before trusting argv[0] or SHELL, which
// can name a symlink, script, or another shell. unsupported platforms use fallbacks.
std::optional<std::filesystem::path> resolve_running_executable_path() {
#if defined(__APPLE__)
    uint32_t size = 0;
    (void)_NSGetExecutablePath(nullptr, &size);
    if (size == 0) {
        return std::nullopt;
    }

    std::vector<char> buffer(size);
    if (_NSGetExecutablePath(buffer.data(), &size) != 0 || buffer.empty()) {
        return std::nullopt;
    }

    return std::filesystem::path(buffer.data());
#elif defined(__linux__)
    std::array<char, 4096> buffer{};
    ssize_t bytes_read = ::readlink("/proc/self/exe", buffer.data(), buffer.size() - 1);
    if (bytes_read <= 0) {
        return std::nullopt;
    }

    buffer[static_cast<size_t>(bytes_read)] = '\0';
    return std::filesystem::path(buffer.data());
#else
    return std::nullopt;
#endif
}

// interpret an invocation token as an explicit path or PATH name after removing
// login syntax. fallback identity candidates must exist and not be directories;
// this helper does not prove an explicit candidate is executable.
std::optional<std::filesystem::path> resolve_executable_token(const std::string& token) {
    std::string cleaned = strip_login_prefix(token);
    if (cleaned.empty()) {
        return std::nullopt;
    }

    std::filesystem::path candidate(cleaned);
    if (!candidate.is_absolute()) {
        if (cleaned.find('/') != std::string::npos) {
            std::error_code ec;
            std::filesystem::path absolute_candidate = std::filesystem::absolute(candidate, ec);
            if (!ec) {
                candidate = std::move(absolute_candidate);
            }
        } else {
            std::string resolved = find_executable_in_path(cleaned);
            if (!resolved.empty()) {
                candidate = std::filesystem::path(resolved);
            }
        }
    }

    if (!path_exists(candidate)) {
        return std::nullopt;
    }

    if (path_is_directory(candidate)) {
        return std::nullopt;
    }

    return normalize_path(candidate);
}

bool path_is_executable(const std::filesystem::path& candidate) {
    std::error_code ec;
    const auto status = std::filesystem::status(candidate, ec);
    return !ec && std::filesystem::exists(status) && !std::filesystem::is_directory(status) &&
           ::access(candidate.c_str(), X_OK) == 0;
}

}  // namespace

namespace {
template <typename Callback>
bool for_each_path_segment(std::string_view path_str, Callback&& callback) {
    size_t start = 0;
    while (start < path_str.size()) {
        size_t pos = path_str.find(':', start);
        size_t end = (pos != std::string::npos) ? pos : path_str.size();
        if (callback(path_str.substr(start, end - start))) {
            return true;
        }
        start = (pos != std::string::npos) ? pos + 1 : path_str.size();
    }
    return false;
}
}  // namespace

namespace {

// queries can populate the cache without counting as executions. manual lookups
// record hash-builtin intent, while only execution lookups increment hit counts.
// ReadOnly checks cached paths and PATH without mutating hash entries or counts.
enum class CacheUsage : std::uint8_t {
    Query,
    Execution,
    Manual,
    ReadOnly
};

thread_local size_t interactive_path_lookup_depth = 0;
// One editor pass sees one working directory. getcwd is slow on macOS, and a
// relative PATH entry would otherwise call it for every command word.
thread_local std::optional<std::string> interactive_path_lookup_cwd;

std::string path_lookup_current_directory() {
    if (interactive_path_lookup_depth == 0) {
        return safe_current_directory();
    }
    if (!interactive_path_lookup_cwd) {
        interactive_path_lookup_cwd = safe_current_directory();
    }
    return *interactive_path_lookup_cwd;
}

struct CachedExecutable {
    std::string path;
    std::uint64_t hits{0};
    bool manually_added{false};
};

std::string current_path_env_value() {
    return cjsh_env::get_shell_variable_value("PATH");
}

bool is_cacheable_command(const std::string& name) {
    return !name.empty() && name.find('/') == std::string::npos;
}

std::string resolve_explicit_command(const std::string& name) {
    if (name.empty()) {
        return {};
    }

    if (name.front() == '/' && name.find("//") == std::string::npos &&
        name.find("/.") == std::string::npos) {
        struct stat st{};
        if (::stat(name.c_str(), &st) == 0 && !S_ISDIR(st.st_mode) &&
            ::access(name.c_str(), X_OK) == 0) {
            return name;
        }
        return {};
    }

    std::filesystem::path candidate(name);
    if (!candidate.is_absolute()) {
        candidate = std::filesystem::path(safe_current_directory()) / candidate;
    }
    candidate = candidate.lexically_normal();

    return path_is_executable(candidate) ? candidate.string() : std::string{};
}

// preserve PATH order and stop at the first executable candidate. this lookup
// skips empty components; it does not reinterpret them as the current directory.
std::string scan_path_for_command(const std::string& name, std::string_view path_value) {
    std::string resolved;
    (void)for_each_path_segment(path_value, [&](std::string_view raw_segment) {
        if (raw_segment.empty()) {
            return false;
        }
        std::filesystem::path directory_path(raw_segment);
        std::filesystem::path candidate = directory_path / name;
        if (path_is_executable(candidate)) {
            resolved = candidate.string();
            return true;
        }
        return false;
    });
    return resolved;
}

// retain command hashes across lookups and a separate name index for editor work.
// the mutex protects cache containers, not the shell's broader variable state.
// execution validates cached paths even when a redraw can reuse a query result.
class PathHashCache {
   public:
    std::string resolve(const std::string& name, CacheUsage usage) {
        std::string current_path = current_path_env_value();
        std::lock_guard<std::mutex> lock(mutex_);
        ensure_snapshot_locked(current_path);

        // only explicit editor lookup scopes reuse per-read results. execution and
        // manual hashing must still check the candidate's current executability.
        const bool interactive = usage == CacheUsage::Query && interactive_path_lookup_depth > 0;
        if (interactive) {
            auto cached = interactive_results_.find(name);
            if (cached != interactive_results_.end()) {
                return cached->second;
            }
        }

        const bool hashall_enabled = !shell || shell->get_shell_option(ShellOption::Hashall);
        auto it = entries_.find(name);
        if (it != entries_.end() &&
            (hashall_enabled || usage != CacheUsage::Execution || it->second.manually_added)) {
            // a valid hash keeps its selected path until invalidated or reset;
            // a missing or no-longer-executable target falls through to a fresh scan.
            if (entry_is_valid(it->second)) {
                if (usage == CacheUsage::Execution) {
                    it->second.hits++;
                }
                if (usage == CacheUsage::Manual) {
                    it->second.manually_added = true;
                }
                if (interactive) {
                    interactive_results_[name] = it->second.path;
                }
                return it->second.path;
            }
            // Like Bash without checkhash, a command runs from its remembered path, so the
            // command fails when its file is gone.
            if (usage == CacheUsage::Execution && config::is_bash_mode() && shell &&
                !shell->get_shell_option(ShellOption::Checkhash)) {
                return it->second.path;
            }
            note_key_change_locked(name);
            (void)entries_.erase(it);
        }

        if (current_path.empty()) {
            return {};
        }

        std::string resolved;
        if (interactive && interactive_names_ready_) {
            if (!interactive_index_complete_) {
                // a searchable directory need not be readable. preserve lookup
                // semantics when its names cannot be enumerated.
                resolved = scan_path_for_command(name, current_path);
            } else {
                const std::uint32_t idx = find_interactive_name_locked(name);
                if (idx == kInvalidNameIdx) {
                    interactive_results_[name] = {};
                    return {};
                }
                const auto check_dir = [&](std::uint32_t dir_idx) -> bool {
                    std::string candidate;
                    const std::string& dir = interactive_dir_paths_[dir_idx];
                    candidate.reserve(dir.size() + 1 + name.size());
                    candidate.append(dir);
                    if (!dir.empty() && dir.back() != '/') {
                        candidate.push_back('/');
                    }
                    candidate.append(name);
                    if (path_is_executable(candidate)) {
                        resolved = std::move(candidate);
                        return true;
                    }
                    return false;
                };
                const auto& entry = interactive_entries_[idx];
                if (!check_dir(entry.first_dir)) {
                    for (std::uint32_t extra_idx = entry.extra_head; extra_idx != kInvalidNameIdx;
                         extra_idx = interactive_extra_dirs_[extra_idx].next) {
                        if (check_dir(interactive_extra_dirs_[extra_idx].dir_idx)) {
                            break;
                        }
                    }
                }
            }
        } else {
            resolved = scan_path_for_command(name, current_path);
        }
        if (!resolved.empty() && usage != CacheUsage::ReadOnly &&
            (hashall_enabled || usage == CacheUsage::Manual)) {
            CachedExecutable entry;
            entry.path = resolved;
            entry.hits = (usage == CacheUsage::Execution) ? 1 : 0;
            entry.manually_added = (usage == CacheUsage::Manual);
            if (entries_.find(name) == entries_.end()) {
                note_key_change_locked(name);
            }
            entries_[name] = std::move(entry);
        }

        if (interactive) {
            interactive_results_[name] = resolved;
        }

        return resolved;
    }

    // seed an inventory for callers needing all known executable names rather
    // than one lookup. seeding does not count those names as command executions.
    std::vector<std::string> executables_in_path() {
        std::string current_path = current_path_env_value();
        std::lock_guard<std::mutex> lock(mutex_);
        ensure_snapshot_locked(current_path);
        seed_locked(current_path);

        std::vector<std::string> executables;
        executables.reserve(entries_.size());
        for (const auto& [command, entry] : entries_) {
            (void)entry;
            executables.push_back(command);
        }

        return executables;
    }

    // expose a sorted copy for hash listings without leaking references beyond
    // the mutex lifetime. do not enumerate PATH merely to display existing entries.
    std::vector<PathHashEntry> entries() {
        std::string current_path = current_path_env_value();
        std::lock_guard<std::mutex> lock(mutex_);
        ensure_snapshot_locked(current_path);

        std::vector<PathHashEntry> snapshot;
        snapshot.reserve(entries_.size());
        for (const auto& [command, entry] : entries_) {
            snapshot.push_back({command, entry.path, entry.hits, entry.manually_added});
        }

        std::sort(snapshot.begin(), snapshot.end(),
                  [](const PathHashEntry& lhs, const PathHashEntry& rhs) {
                      if (lhs.hits == rhs.hits) {
                          return lhs.command < rhs.command;
                      }
                      return lhs.hits > rhs.hits;
                  });

        return snapshot;
    }

    void reset() {
        std::lock_guard<std::mutex> lock(mutex_);
        ensure_snapshot_locked(current_path_env_value());
        entries_.clear();
        seeded_ = false;
        reset_interactive_locked();
    }

    bool set_manual_entry(const std::string& name, const std::string& path) {
        if (!is_cacheable_command(name) || path.empty()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        ensure_snapshot_locked(current_path_env_value());
        CachedExecutable entry;
        entry.path = path;
        entry.hits = 0;
        entry.manually_added = true;
        entries_[name] = std::move(entry);
        return true;
    }

    bool remove_entry(const std::string& name) {
        std::lock_guard<std::mutex> lock(mutex_);
        ensure_snapshot_locked(current_path_env_value());
        return entries_.erase(name) > 0;
    }

    std::optional<std::string> get_entry_path(const std::string& name) {
        std::lock_guard<std::mutex> lock(mutex_);
        ensure_snapshot_locked(current_path_env_value());
        auto it = entries_.find(name);
        if (it == entries_.end()) {
            return std::nullopt;
        }
        return it->second.path;
    }

    void reset_interactive() {
        std::lock_guard<std::mutex> lock(mutex_);
        ++generation_;
        if (!interactive_names_ready_) {
            reset_interactive_locked();
            return;
        }
        ensure_snapshot_locked(current_path_env_value());
        // always recheck emitted candidates' permissions and symlink targets.
        // reuse the name index when directory metadata is unchanged and old
        // enough to distinguish edits on filesystems with coarse timestamps.
        interactive_results_.clear();
        if (std::any_of(interactive_directories_.begin(), interactive_directories_.end(),
                        [](const auto& entry) {
                            return !entry.second.can_reuse_cached_data(
                                FileSnapshot::read(entry.first));
                        })) {
            reset_interactive_locked();
        }
    }

    // the value changes whenever a lookup or the candidate list can change.
    std::uint64_t generation() {
        const std::string current_path = current_path_env_value();
        std::lock_guard<std::mutex> lock(mutex_);
        ensure_snapshot_locked(current_path);
        return generation_;
    }

    // return names cheaply; directory enumeration alone does not establish that
    // each name is executable. completion callers validate their matched candidates.
    std::vector<std::string> completion_candidates() {
        const std::string current_path = current_path_env_value();
        std::lock_guard<std::mutex> lock(mutex_);
        ensure_snapshot_locked(current_path);
        index_interactive_names_locked(current_path);
        std::vector<std::string> names;
        names.reserve(interactive_entries_.size());
        for (const auto& entry : interactive_entries_) {
            names.emplace_back(interactive_name_buf_.data() + entry.name_offset, entry.name_len);
        }
        // retain known commands in searchable directories that cannot be listed.
        for (const auto& [name, entry] : entries_) {
            (void)entry;
            if (find_interactive_name_locked(name) == kInvalidNameIdx) {
                names.push_back(name);
            }
        }
        return names;
    }

    std::vector<std::string> completion_candidates_with_prefix(std::string_view prefix,
                                                               bool case_sensitive) {
        if (prefix.empty()) {
            return completion_candidates();
        }
        const std::string current_path = current_path_env_value();
        std::lock_guard<std::mutex> lock(mutex_);
        ensure_snapshot_locked(current_path);
        index_interactive_names_locked(current_path);

        auto matches_prefix = [&](std::string_view candidate) -> bool {
            if (candidate.size() < prefix.size()) {
                return false;
            }
            if (case_sensitive) {
                return candidate.compare(0, prefix.size(), prefix) == 0;
            }
            return std::equal(prefix.begin(), prefix.end(), candidate.begin(),
                              [](char lhs, char rhs) {
                                  return std::tolower(static_cast<unsigned char>(lhs)) ==
                                         std::tolower(static_cast<unsigned char>(rhs));
                              });
        };

        std::vector<std::string> names;
        for (const auto& entry : interactive_entries_) {
            const std::string_view sv(interactive_name_buf_.data() + entry.name_offset,
                                      entry.name_len);
            if (matches_prefix(sv)) {
                names.emplace_back(sv);
            }
        }
        for (const auto& [name, entry] : entries_) {
            (void)entry;
            if (matches_prefix(name) && find_interactive_name_locked(name) == kInvalidNameIdx) {
                names.push_back(name);
            }
        }
        return names;
    }

   private:
    static constexpr std::uint32_t kInvalidNameIdx = UINT32_MAX;

    struct InteractiveNameEntry {
        std::uint32_t name_offset{0};
        std::uint32_t name_len{0};
        std::uint32_t first_dir{0};
        std::uint32_t extra_head{kInvalidNameIdx};
        std::uint64_t hash{0};
    };

    struct InteractiveExtraDir {
        std::uint32_t dir_idx{0};
        std::uint32_t next{kInvalidNameIdx};
    };

    static std::uint64_t hash_name(std::string_view s) {
        std::uint64_t h = 14695981039346656037ULL;
        for (unsigned char c : s) {
            h ^= static_cast<std::uint64_t>(c);
            h *= 1099511628211ULL;
        }
        return h;
    }

    std::uint32_t find_interactive_name_locked(std::string_view name) const {
        if (interactive_hash_table_.empty()) {
            return kInvalidNameIdx;
        }
        const std::uint64_t h = hash_name(name);
        const std::size_t mask = interactive_hash_table_.size() - 1;
        std::size_t slot = static_cast<std::size_t>(h) & mask;
        while (true) {
            const std::uint32_t idx = interactive_hash_table_[slot];
            if (idx == kInvalidNameIdx) {
                return kInvalidNameIdx;
            }
            const auto& entry = interactive_entries_[idx];
            if (entry.hash == h && entry.name_len == name.size() &&
                std::memcmp(interactive_name_buf_.data() + entry.name_offset, name.data(),
                            name.size()) == 0) {
                return idx;
            }
            slot = (slot + 1) & mask;
        }
    }

    void rehash_interactive_locked(std::size_t new_size) {
        interactive_hash_table_.assign(new_size, kInvalidNameIdx);
        const std::size_t mask = new_size - 1;
        for (std::uint32_t idx = 0; idx < interactive_entries_.size(); ++idx) {
            std::size_t slot = static_cast<std::size_t>(interactive_entries_[idx].hash) & mask;
            while (interactive_hash_table_[slot] != kInvalidNameIdx) {
                slot = (slot + 1) & mask;
            }
            interactive_hash_table_[slot] = idx;
        }
    }

    void insert_interactive_name_locked(std::string_view name, std::uint32_t dir_idx) {
        if (interactive_entries_.size() * 2 >= interactive_hash_table_.size()) {
            rehash_interactive_locked(
                interactive_hash_table_.empty() ? 4096 : interactive_hash_table_.size() * 2);
        }
        const std::uint64_t h = hash_name(name);
        const std::size_t mask = interactive_hash_table_.size() - 1;
        std::size_t slot = static_cast<std::size_t>(h) & mask;
        while (true) {
            const std::uint32_t idx = interactive_hash_table_[slot];
            if (idx == kInvalidNameIdx) {
                const auto offset = static_cast<std::uint32_t>(interactive_name_buf_.size());
                interactive_name_buf_.insert(interactive_name_buf_.end(), name.begin(), name.end());
                const auto new_idx = static_cast<std::uint32_t>(interactive_entries_.size());
                interactive_entries_.push_back(
                    {offset, static_cast<std::uint32_t>(name.size()), dir_idx, kInvalidNameIdx, h});
                interactive_hash_table_[slot] = new_idx;
                return;
            }
            auto& entry = interactive_entries_[idx];
            if (entry.hash == h && entry.name_len == name.size() &&
                std::memcmp(interactive_name_buf_.data() + entry.name_offset, name.data(),
                            name.size()) == 0) {
                // Append in PATH order so earlier directories win on lookup.
                if (entry.extra_head == kInvalidNameIdx) {
                    entry.extra_head = static_cast<std::uint32_t>(interactive_extra_dirs_.size());
                    interactive_extra_dirs_.push_back({dir_idx, kInvalidNameIdx});
                } else {
                    std::uint32_t cur = entry.extra_head;
                    while (interactive_extra_dirs_[cur].next != kInvalidNameIdx) {
                        cur = interactive_extra_dirs_[cur].next;
                    }
                    const auto next_idx =
                        static_cast<std::uint32_t>(interactive_extra_dirs_.size());
                    interactive_extra_dirs_.push_back({dir_idx, kInvalidNameIdx});
                    interactive_extra_dirs_[cur].next = next_idx;
                }
                return;
            }
            slot = (slot + 1) & mask;
        }
    }

    void reset_interactive_locked() {
        ++generation_;
        interactive_results_.clear();
        interactive_name_buf_.clear();
        interactive_entries_.clear();
        interactive_extra_dirs_.clear();
        interactive_hash_table_.clear();
        interactive_dir_paths_.clear();
        interactive_directories_.clear();
        interactive_names_ready_ = false;
        interactive_index_complete_ = true;
    }

    void index_interactive_names_locked(const std::string& path_value) {
        if (!interactive_names_ready_) {
            // Read PATH names into a flat arena without per-file heap nodes.
            std::unordered_set<std::string> visited;
            interactive_name_buf_.reserve(32768);
            interactive_entries_.reserve(1536);
            interactive_hash_table_.assign(4096, kInvalidNameIdx);
            (void)for_each_path_segment(path_value, [&](std::string_view raw_segment) {
                if (raw_segment.empty() || !visited.emplace(raw_segment).second) {
                    return false;
                }
                std::string dir_str(raw_segment);
                interactive_directories_.emplace_back(
                    dir_str, FileSnapshot::read(std::filesystem::path(dir_str)));
                const auto dir_idx = static_cast<std::uint32_t>(interactive_dir_paths_.size());
                interactive_dir_paths_.push_back(dir_str);

                DIR* dir = opendir(dir_str.c_str());
                if (dir == nullptr) {
                    if (errno != ENOENT && errno != ENOTDIR) {
                        interactive_index_complete_ = false;
                    }
                    return false;
                }
                while (true) {
                    errno = 0;
                    const struct dirent* ent = readdir(dir);
                    if (ent == nullptr) {
                        if (errno != 0) {
                            interactive_index_complete_ = false;
                        }
                        break;
                    }
                    const char* dname = ent->d_name;
                    if (dname[0] == '.' &&
                        (dname[1] == '\0' || (dname[1] == '.' && dname[2] == '\0'))) {
                        continue;
                    }
                    insert_interactive_name_locked(dname, dir_idx);
                }
                (void)closedir(dir);
                return false;
            });
            interactive_names_ready_ = true;
        }
    }

    // completion candidates list hashed names that the name index does not hold.
    void note_key_change_locked(const std::string& name) {
        if (find_interactive_name_locked(name) == kInvalidNameIdx) {
            ++generation_;
        }
    }

    static bool entry_is_valid(const CachedExecutable& entry) {
        return path_is_executable(entry.path);
    }

    // PATH changes invalidate every lookup layer. cwd matters only when a
    // nonempty relative PATH component can resolve to a different directory.
    void ensure_snapshot_locked(const std::string& current_path) {
        if (current_path != path_snapshot_) {
            relative_path_ = false;
            (void)for_each_path_segment(current_path, [&](std::string_view segment) {
                relative_path_ = !segment.empty() && segment.front() != '/';
                return relative_path_;
            });
        }
        const std::string cwd = relative_path_ ? path_lookup_current_directory() : std::string{};
        if (current_path != path_snapshot_ || cwd != cwd_snapshot_) {
            entries_.clear();
            path_snapshot_ = current_path;
            cwd_snapshot_ = cwd;
            seeded_ = false;
            reset_interactive_locked();
        }
    }

    void seed_locked(const std::string& path_value) {
        if (seeded_ || path_value.empty()) {
            return;
        }

        (void)for_each_path_segment(path_value, [&](std::string_view raw_segment) {
            if (raw_segment.empty()) {
                return false;
            }

            std::filesystem::path directory_path(raw_segment);
            if (!path_is_directory(directory_path)) {
                return false;
            }

            std::error_code ec;
            std::filesystem::directory_iterator it(
                directory_path, std::filesystem::directory_options::skip_permission_denied, ec);
            if (ec) {
                return false;
            }

            for (; it != std::filesystem::directory_iterator(); (void)it.increment(ec)) {
                if (ec) {
                    break;
                }

                const auto& entry = *it;
                auto status = entry.status(ec);
                if (ec) {
                    ec.clear();
                    continue;
                }

                if (!std::filesystem::is_regular_file(status)) {
                    continue;
                }

                auto perms = status.permissions();
                constexpr auto exec_mask = std::filesystem::perms::owner_exec |
                                           std::filesystem::perms::group_exec |
                                           std::filesystem::perms::others_exec;
                if ((perms & exec_mask) == std::filesystem::perms::none) {
                    continue;
                }

                // earlier PATH entries and existing hashes win over later names.
                std::string command = entry.path().filename().string();
                if (entries_.find(command) != entries_.end()) {
                    continue;
                }

                (void)entries_.emplace(std::move(command),
                                       CachedExecutable{entry.path().string(), 0, false});
            }

            return false;
        });

        seeded_ = true;
        ++generation_;
    }

    std::mutex mutex_;
    std::unordered_map<std::string, CachedExecutable> entries_;
    std::string path_snapshot_;
    std::string cwd_snapshot_;
    bool relative_path_{false};
    bool seeded_{false};
    std::unordered_map<std::string, std::string> interactive_results_;
    std::vector<char> interactive_name_buf_;
    std::vector<InteractiveNameEntry> interactive_entries_;
    std::vector<InteractiveExtraDir> interactive_extra_dirs_;
    std::vector<std::uint32_t> interactive_hash_table_;
    std::vector<std::string> interactive_dir_paths_;
    std::vector<std::pair<std::string, FileSnapshot>> interactive_directories_;
    bool interactive_names_ready_{false};
    bool interactive_index_complete_{true};
    std::uint64_t generation_{0};
};

PathHashCache g_path_hash_cache;

PathHashCache& path_hash_cache() {
    return g_path_hash_cache;
}

std::string resolve_command_with_cache(const std::string& name, CacheUsage usage) {
    if (!is_cacheable_command(name)) {
        return resolve_explicit_command(name);
    }

    return path_hash_cache().resolve(name, usage);
}

std::vector<std::string> get_executables_from_path_cache() {
    return path_hash_cache().executables_in_path();
}

std::vector<PathHashEntry> get_entries_from_path_cache() {
    return path_hash_cache().entries();
}

void reset_path_cache_entries() {
    path_hash_cache().reset();
}

}  // namespace

// allow nested editor consumers to share query results without enabling that
// shortcut for execution. the next prompt boundary resets per-read results.
ScopedInteractivePathLookup::ScopedInteractivePathLookup() {
    ++interactive_path_lookup_depth;
}

ScopedInteractivePathLookup::~ScopedInteractivePathLookup() {
    if (--interactive_path_lookup_depth == 0) {
        interactive_path_lookup_cwd.reset();
    }
}

void reset_interactive_path_cache() {
    path_hash_cache().reset_interactive();
}

std::vector<std::string> get_path_completion_candidates() {
    return path_hash_cache().completion_candidates();
}

std::uint64_t path_lookup_generation() {
    return path_hash_cache().generation();
}

std::vector<std::string> get_path_completion_candidates_with_prefix(std::string_view prefix,
                                                                    bool case_sensitive) {
    return path_hash_cache().completion_candidates_with_prefix(prefix, case_sensitive);
}

bool names_current_directory(const std::string& path) {
    if (path.empty() || path[0] != '/') {
        return false;
    }

    const char* p = path.c_str();
    while ((p = std::strstr(p, "/."))) {
        if (!p[2] || p[2] == '/' || (p[2] == '.' && (!p[3] || p[3] == '/'))) {
            return false;
        }
        p++;
    }

    struct stat logical{};
    struct stat actual{};
    return stat(path.c_str(), &logical) == 0 && stat(".", &actual) == 0 &&
           logical.st_ino == actual.st_ino && logical.st_dev == actual.st_dev;
}

// deleted or inaccessible working directories can make getcwd fail. provide a
// best-effort path for callers, but do not treat the PWD/home fallback as proof of
// the process's actual filesystem location.
std::string safe_current_directory() {
    char* cwd = ::getcwd(nullptr, 0);
    if (cwd != nullptr) {
        std::string result(cwd);
        std::free(cwd);
        return result;
    }

    if (cjsh_env::shell_variable_is_set("PWD")) {
        std::string env_pwd = cjsh_env::get_shell_variable_value("PWD");
        if (!env_pwd.empty()) {
            return env_pwd;
        }
    }

    const auto& home_path = g_user_home_path();
    if (!home_path.empty()) {
        return home_path.string();
    }

    return "/";
}

namespace {

std::string abbreviate_home_path(const std::string& path) {
    if (path.empty()) {
        return path;
    }

    const std::string home = g_user_home_path().string();
    if (home.empty()) {
        return path;
    }

    if (path == home) {
        return "~";
    }

    if (path.rfind(home + "/", 0) == 0) {
        return "~" + path.substr(home.size());
    }

    return path;
}

std::string format_path_for_display(const std::string& path, bool abbreviate_home,
                                    bool basename_only) {
    std::string display = abbreviate_home ? abbreviate_home_path(path) : path;
    if (!basename_only) {
        return display;
    }

    if (display == "~") {
        return display;
    }

    std::filesystem::path path_obj(display);
    std::string base = path_obj.filename().string();
    if (base.empty()) {
        base = path_obj.root_path().string();
    }
    return base;
}

}  // namespace

std::string formatted_current_directory(bool abbreviate_home, bool basename_only) {
    return format_path_for_display(safe_current_directory(), abbreviate_home, basename_only);
}

Result<int> safe_open(const std::string& path, int flags, mode_t mode) {
    int fd = ::open(path.c_str(), flags, mode);
    if (fd == -1) {
        return Result<int>::error("Failed to open file '" + path + "': " + describe_errno(errno));
    }
    return Result<int>::ok(fd);
}

Result<void> move_fd(int fd, int target) {
    if (fd == target) {
        if (fcntl(fd, F_SETFD, 0) == -1) {
            return Result<void>::error("Failed to clear close-on-exec on file descriptor " +
                                       std::to_string(fd) + ": " + describe_errno(errno));
        }
        return Result<void>::ok();
    }
    auto result = safe_dup2(fd, target);
    safe_close(fd);
    return result;
}

Result<void> safe_dup2(int oldfd, int newfd) {
    if (::dup2(oldfd, newfd) == -1) {
        return Result<void>::error("Failed to duplicate file descriptor " + std::to_string(oldfd) +
                                   " to " + std::to_string(newfd) + ": " + describe_errno(errno));
    }
    return Result<void>::ok();
}

void safe_close(int fd) {
    close_fd_if_valid(fd);
}

// install a file on the target descriptor, closing only the temporary open fd.
// restoration of an earlier target belongs to the caller's redirection scope.
Result<void> redirect_fd(const std::string& file, int target_fd, int flags, bool force_overwrite) {
    const bool noclobber = !force_overwrite && (flags & O_TRUNC) && shell &&
                           shell->get_shell_option(ShellOption::Noclobber);
    // under noclobber, inspect an existing target without truncating it. if absent,
    // exclusive creation prevents overwriting a file created between open attempts.
    int fd = open(file.c_str(), noclobber ? flags & ~(O_TRUNC | O_CREAT) : flags, 0666);
    if (noclobber && fd < 0 && errno == ENOENT) {
        fd = open(file.c_str(), (flags & ~O_TRUNC) | O_CREAT | O_EXCL, 0666);
    } else if (noclobber && fd >= 0) {
        struct stat opened{};
        if (fstat(fd, &opened) == -1 || S_ISREG(opened.st_mode)) {
            safe_close(fd);
            errno = EEXIST;
            return Result<void>::error(file +
                                       ": cannot overwrite existing file (noclobber is set)");
        }
    }
    if (fd < 0) {
        return Result<void>::error(file + ": " + describe_errno(errno));
    }

    ScopedFd file_fd(fd);
    // open may reuse a closed target slot. transfer that fd instead of allowing
    // the temporary owner to close the newly installed redirection on return.
    if (file_fd.get() == target_fd) {
        (void)file_fd.release();
        return Result<void>::ok();
    }

    auto dup_result = safe_dup2(file_fd.get(), target_fd);
    if (dup_result.is_error()) {
        return dup_result;
    }

    return Result<void>::ok();
}

// preserve existing descriptor flags while preventing inheritance through exec.
// the descriptor remains usable by the shell and by forked children before exec.
Result<void> set_close_on_exec(int fd) {
    int flags = ::fcntl(fd, F_GETFD);
    if (flags == -1) {
        return Result<void>::error("failed to get file descriptor flags for fd " +
                                   std::to_string(fd) + ": " + describe_errno(errno));
    }

    if (::fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == -1) {
        return Result<void>::error("failed to set close-on-exec on fd " + std::to_string(fd) +
                                   ": " + describe_errno(errno));
    }

    return Result<void>::ok();
}

// retain ownership of both ends until both close-on-exec updates succeed. errors
// close the pair; only a successful return gives the caller live descriptors.
Result<void> create_pipe_cloexec(int pipe_fds[2]) {
    if (::pipe(pipe_fds) == -1) {
        return Result<void>::error("failed to create pipe: " + describe_errno(errno));
    }

    ScopedFd read_end(pipe_fds[0]);
    ScopedFd write_end(pipe_fds[1]);

    auto read_result = set_close_on_exec(read_end.get());
    if (read_result.is_error()) {
        return Result<void>::error("failed to secure pipe read end: " + read_result.error());
    }

    auto write_result = set_close_on_exec(write_end.get());
    if (write_result.is_error()) {
        return Result<void>::error("failed to secure pipe write end: " + write_result.error());
    }

    pipe_fds[0] = read_end.release();
    pipe_fds[1] = write_end.release();

    return Result<void>::ok();
}

void close_pipe(int pipe_fds[2]) {
    safe_close(pipe_fds[0]);
    safe_close(pipe_fds[1]);
    pipe_fds[0] = -1;
    pipe_fds[1] = -1;
}

namespace {
// create owner-only files and optionally correct permissions on existing files
// too. this truncates in place; it is not an atomic temporary-file replacement.
Result<void> write_content_with_permissions(const std::string& path, std::string_view content,
                                            bool enforce_secure_permissions) {
    auto open_result = safe_open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (open_result.is_error()) {
        return Result<void>::error(open_result.error());
    }

    ScopedFd fd(open_result.value());

    if (enforce_secure_permissions && (::fchmod(fd.get(), S_IRUSR | S_IWUSR) == -1)) {
        std::string error_message =
            "Failed to set secure permissions on '" + path + "': " + describe_errno(errno);
        return Result<void>::error(error_message);
    }

    auto write_result = write_all(fd.get(), content);

    if (write_result.is_error()) {
        return Result<void>::error(write_result.error());
    }

    return Result<void>::ok();
}
Result<void> write_file_content(const std::string& path, const std::string& content) {
    return write_content_with_permissions(path, std::string_view{content}, true);
}

}  // namespace

bool retry_blocking_read(int fd) {
    if (errno != EAGAIN && errno != EWOULDBLOCK) {
        return false;
    }
    const int flags = fcntl(fd, F_GETFL);
    return flags >= 0 && (flags & O_NONBLOCK) != 0 && fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) == 0;
}

// advance through partial writes and retry transient failures until all bytes
// are accepted. no-progress writes and permanent errors return to the caller;
// this helper does not close the descriptor or wait for nonblocking readiness.
Result<void> write_all(int fd, std::string_view data) {
    size_t total_written = 0;
    while (total_written < data.size()) {
        size_t remaining = data.size() - total_written;
#ifdef SSIZE_MAX
        remaining = std::min(remaining, static_cast<size_t>(SSIZE_MAX));
#endif
        ssize_t written = ::write(fd, data.data() + total_written, remaining);
        if (written == -1) {
            if (errno == EINTR
#ifdef EAGAIN
                || errno == EAGAIN
#endif
#ifdef EWOULDBLOCK
                || errno == EWOULDBLOCK
#endif
            ) {
                continue;
            }

            if (errno == EPIPE) {
                return Result<void>::error("Broken pipe (EPIPE)");
            }
            return Result<void>::error("Failed to write to file descriptor " + std::to_string(fd) +
                                       ": " + describe_errno(errno));
        }
        if (written == 0) {
            return Result<void>::error("Write to file descriptor " + std::to_string(fd) +
                                       " returned zero bytes");
        }
        total_written += static_cast<size_t>(written);
    }
    return Result<void>::ok();
}

namespace {
Result<void> install_here_input(ScopedFd& source, int target_fd) {
    if (source.get() != target_fd) {
        return safe_dup2(source.get(), target_fd);
    }

    if (fcntl(source.get(), F_SETFD, 0) == -1) {
        return Result<void>::error("Cannot make standard input inheritable: " +
                                   describe_errno(errno));
    }
    (void)source.release();
    return Result<void>::ok();
}
}  // namespace

Result<void> setup_here_document_stdin(std::string_view content, int target_fd) {
    // A larger write can block before the command starts reading the pipe.
    if (content.size() <= _POSIX_PIPE_BUF) {
        int pipe_fds[2];
        auto pipe_result = create_pipe_cloexec(pipe_fds);
        if (pipe_result.is_error()) {
            return pipe_result;
        }
        ScopedFd reader(pipe_fds[0]);
        ScopedFd writer(pipe_fds[1]);
        auto written = write_all(writer.get(), content);
        // The target can be the number of the writer, which must not close it later.
        safe_close(writer.release());
        return written.is_error() ? written : install_here_input(reader, target_fd);
    }

    std::error_code error;
    const auto directory = std::filesystem::temp_directory_path(error);
    if (error) {
        return Result<void>::error("Cannot find the temporary directory: " + error.message());
    }
    std::string path = (directory / "cjsh-here-XXXXXX").string();
    ScopedFd file(mkstemp(path.data()));
    if (file.get() == -1) {
        return Result<void>::error("Cannot create a temporary file: " + describe_errno(errno));
    }
    if (unlink(path.c_str()) == -1) {
        return Result<void>::error("Cannot unlink the temporary file: " + describe_errno(errno));
    }
    auto cloexec = set_close_on_exec(file.get());
    if (cloexec.is_error()) {
        return cloexec;
    }
    auto written = write_all(file.get(), content);
    if (written.is_error()) {
        return written;
    }
    if (lseek(file.get(), 0, SEEK_SET) == -1) {
        return Result<void>::error("Cannot rewind the temporary file: " + describe_errno(errno));
    }
    return install_here_input(file, target_fd);
}

Result<void> setup_here_string_stdin(const std::string& here_string, int target_fd) {
    std::string content = here_string;
    content.push_back('\n');
    auto result = setup_here_document_stdin(content, target_fd);
    std::fill(content.begin(), content.end(), '\0');
    return result;
}

// provide a policy precheck for regular files. this path inspection alone is not
// race protection; redirect_fd also checks the opened target before installing it.
bool should_noclobber_prevent_overwrite(const std::string& filename, bool force_overwrite) {
    if (force_overwrite) {
        return false;
    }

    if (!shell || !shell->get_shell_option(ShellOption::Noclobber)) {
        return false;
    }

    struct stat file_stat{};
    return stat(filename.c_str(), &file_stat) == 0 && S_ISREG(file_stat.st_mode);
}

// explicit paths only require existence here. callers needing execute permission
// and a non-directory target must use resolves_to_executable instead.
bool command_exists(const std::string& command_path) {
    if (command_path.empty()) {
        return false;
    }
    if (command_path.find('/') != std::string::npos) {
        return ::access(command_path.c_str(), F_OK) == 0;
    }
    return !resolve_command_with_cache(command_path, CacheUsage::Query).empty();
}

bool resolves_to_executable(const std::string& name, const std::string& cwd) {
    if (name.empty()) {
        return false;
    }

    std::filesystem::path candidate(name);

    if (name.find('/') != std::string::npos) {
        if (!candidate.is_absolute()) {
            candidate = std::filesystem::path(cwd) / candidate;
        }

        return path_is_executable(candidate);
    }

    return !resolve_command_with_cache(name, CacheUsage::Query).empty();
}

bool token_has_explicit_path_hint(const std::string& value) {
    return value.find('/') != std::string::npos;
}

// resolve directory shortcuts without evaluating shell code: ~ uses captured
// HOME, while - and -/ use the caller's previous directory. missing previous
// directory state yields no candidate instead of silently resolving against cwd.
std::filesystem::path expand_shell_path_token(const std::string& value, const std::string& cwd,
                                              const std::string& previous_directory) {
    if (value.empty()) {
        return {};
    }

    if (value == "-") {
        if (previous_directory.empty()) {
            return {};
        }
        return std::filesystem::path(previous_directory);
    }

    if (value == "~" || value.rfind("~/", 0) == 0) {
        return expand_leading_tilde_path(value);
    }

    if (value.rfind("-/", 0) == 0) {
        if (previous_directory.empty()) {
            return {};
        }

        std::filesystem::path candidate(previous_directory);
        if (value.size() > 2) {
            candidate /= value.substr(2);
        }
        return candidate;
    }

    std::filesystem::path candidate(value);
    if (!candidate.is_absolute()) {
        candidate = std::filesystem::path(cwd) / candidate;
    }

    return candidate;
}

std::string resolve_shell_token_path(const std::string& value, const std::string& cwd,
                                     const std::string& previous_directory) {
    std::filesystem::path resolved = expand_shell_path_token(value, cwd, previous_directory);
    if (resolved.empty()) {
        return value;
    }
    return resolved.lexically_normal().string();
}

std::string resolve_existing_shell_directory_token(const std::string& value, const std::string& cwd,
                                                   const std::string& previous_directory) {
    if (value.empty()) {
        return {};
    }

    std::filesystem::path candidate = expand_shell_path_token(value, cwd, previous_directory);
    if (candidate.empty()) {
        return {};
    }

    if (!path_is_directory(candidate)) {
        return {};
    }

    std::error_code ec;
    std::filesystem::path canonical = std::filesystem::canonical(candidate, ec);
    if (!ec && !canonical.empty()) {
        return canonical.string();
    }

    return candidate.lexically_normal().string();
}

bool is_auto_cd_directory_token(const std::string& value, const std::string& cwd,
                                const std::string& previous_directory) {
    if (value.empty()) {
        return false;
    }

    std::filesystem::path candidate = expand_shell_path_token(value, cwd, previous_directory);
    if (candidate.empty()) {
        return false;
    }

    return path_is_directory(candidate);
}

// read and, when requested, validate the same opened object. nonblocking open
// prevents a substituted FIFO from hanging regular-file-only startup reads;
// fstat then rejects non-regular targets before any content is consumed.
Result<std::string> read_file_content(const std::string& path, bool require_regular_file) {
    const int flags = O_RDONLY | (require_regular_file ? O_NONBLOCK | O_NOCTTY | O_CLOEXEC : 0);
    auto open_result = safe_open(path, flags);
    if (open_result.is_error()) {
        return Result<std::string>::error(open_result.error());
    }

    ScopedFd fd(open_result.value());
    if (require_regular_file) {
        struct stat status{};
        if (fstat(fd.get(), &status) != 0) {
            return Result<std::string>::error("Failed to inspect file '" + path +
                                              "': " + describe_errno(errno));
        }
        if (!S_ISREG(status.st_mode)) {
            return Result<std::string>::error("Not a regular file: '" + path + "'");
        }
    }
    std::string content;
    char buffer[4096];

    while (true) {
        ssize_t bytes_read = ::read(fd.get(), buffer, sizeof(buffer));
        if (bytes_read > 0) {
            (void)content.append(buffer, static_cast<size_t>(bytes_read));
            continue;
        }

        if (bytes_read == 0) {
            break;
        }

        if (errno == EINTR) {
            continue;
        }

        return Result<std::string>::error("Failed to read from file '" + path +
                                          "': " + describe_errno(errno));
    }

    return Result<std::string>::ok(content);
}

std::vector<std::string> get_executables_in_path() {
    return get_executables_from_path_cache();
}

bool file_exists(const std::filesystem::path& path) {
    return path_exists(path);
}

namespace {
void warn_persistence_unavailable(const std::filesystem::path& path) {
    print_error({ErrorType::RUNTIME_ERROR,
                 ErrorSeverity::WARNING,
                 path.string(),
                 "persistence unavailable; continuing without this storage",
                 {}});
}

bool prepare_persistence_directory(const std::filesystem::path& path) {
    std::error_code ec;
    // the cache holds history, so a directory that cjsh creates is owner-only.
    // an existing directory keeps the permissions that its owner chose.
    if (std::filesystem::create_directories(path, ec) && !ec) {
        std::filesystem::permissions(path, std::filesystem::perms::owner_all,
                                     std::filesystem::perm_options::replace, ec);
    }
    return !ec && access(path.c_str(), W_OK | X_OK) == 0;
}
}  // namespace

// attempt cache setup once without making storage a prerequisite for running
// the shell. availability is reported through feature flags and warnings, not the
// return value; unavailable completion persistence disables learning as well.
bool initialize_cjsh_directories() {
    static bool initialized = false;
    if (initialized) {
        return true;
    }
    initialized = true;

    // secure mode writes nothing to the cache, so do not create it either.
    if (config::secure_mode) {
        config::cache_persistence_enabled = false;
        config::completion_learning_enabled = false;
        return true;
    }

    // without a home, keep all storage disabled. only an interactive shell shows a warning.
    if (g_user_home_path().empty()) {
        config::cache_persistence_enabled = false;
        config::completion_learning_enabled = false;
        if (config::interactive_mode) {
            print_error({ErrorType::RUNTIME_ERROR,
                         ErrorSeverity::WARNING,
                         "filesystem",
                         "cannot find the home directory. Startup files, history, and caches "
                         "are off for this session.",
                         {}});
        }
        return true;
    }

    // never create a missing HOME as a side effect of starting a shell.
    const bool home_exists = path_is_directory(g_user_home_path());
    const bool cache_ok = home_exists && prepare_persistence_directory(g_cjsh_cache_path());
    config::cache_persistence_enabled = cache_ok;
    if (!cache_ok) {
        warn_persistence_unavailable(g_cjsh_cache_path());
    }

    if (config::completion_learning_enabled &&
        (!cache_ok || !prepare_persistence_directory(g_cjsh_generated_completions_path()))) {
        config::completion_learning_enabled = false;
        if (cache_ok) {
            warn_persistence_unavailable(g_cjsh_generated_completions_path());
        }
    }
    return true;
}

// prepare the selected history path, including early requests from startup code.
// failure disables disk persistence without disabling history itself or input.
void initialize_history_storage() {
    if (!config::history_enabled || completion_history::get_history_max_entries() == 0) {
        return;
    }
    (void)initialize_cjsh_directories();
    const auto& path = g_cjsh_history_path();
    if (path.empty()) {
        config::history_persistence_enabled = false;
        return;
    }
    static std::optional<std::filesystem::path> prepared_path;
    if (prepared_path && *prepared_path == path) {
        return;
    }
    prepared_path = path;

    // an early history command may have prepared a different path before .cjshrc.
    // retry for a changed selection, and let custom storage work even when the
    // default cache directory is unavailable.
    const bool custom = !history_path_state().override_value->empty();
    const bool cache_ok = config::cache_persistence_enabled;
    const bool directory_ok =
        (custom || cache_ok) && prepare_persistence_directory(path.parent_path());
    // append/create without truncating existing history. nonblocking open avoids
    // waiting on a FIFO, and descriptor inspection rejects non-regular storage.
    int fd = directory_ok
                 ? open(path.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NONBLOCK, 0600)
                 : -1;
    struct stat history_stat{};
    config::history_persistence_enabled =
        fd >= 0 && fstat(fd, &history_stat) == 0 && S_ISREG(history_stat.st_mode);
    close_fd_if_valid(fd);
    if (!config::history_persistence_enabled && (custom || cache_ok)) {
        warn_persistence_unavailable(path);
    }
}

std::string find_executable_in_path(const std::string& name) {
    return resolve_command_with_cache(name, CacheUsage::Query);
}

const std::string& default_utility_path() {
    static const std::string default_path = [] {
        std::string value(confstr(_CS_PATH, nullptr, 0), '\0');
        if (value.empty() || confstr(_CS_PATH, value.data(), value.size()) == 0) {
            return std::string("/usr/bin:/bin");
        }
        value.pop_back();
        return value;
    }();
    return default_path;
}

std::string find_executable_in_default_path(const std::string& name) {
    if (!is_cacheable_command(name)) {
        return resolve_explicit_command(name);
    }
    return scan_path_for_command(name, default_utility_path());
}

std::string find_executable_in_path_string(const std::string& name, std::string_view path_value) {
    if (!is_cacheable_command(name)) {
        return resolve_explicit_command(name);
    }
    // POSIX: an empty PATH entry is the working directory.
    for (size_t begin = 0; begin <= path_value.size();) {
        const size_t end = std::min(path_value.find(':', begin), path_value.size());
        const std::string_view entry = path_value.substr(begin, end - begin);
        std::string resolved = scan_path_for_command(name, entry.empty() ? "." : entry);
        if (!resolved.empty()) {
            return resolved;
        }
        begin = end + 1;
    }
    return {};
}

std::string resolve_executable_for_execution(const std::string& name) {
    return resolve_command_with_cache(name, CacheUsage::Execution);
}

std::string resolve_executable_readonly(const std::string& name) {
    return resolve_command_with_cache(name, CacheUsage::ReadOnly);
}

// prefer the running image, then invocation identity, shell variables, and finally
// PATH. $0 can become a script name and SHELL can be inherited from another shell,
// so neither should outrank the platform's executable path.
std::string resolve_cjsh_executable_path(const std::vector<std::string>& startup_args) {
    if (auto executable_path = resolve_running_executable_path(); executable_path.has_value()) {
        std::filesystem::path normalized = normalize_path(*executable_path);
        if (!normalized.empty()) {
            return normalized.string();
        }
    }

    if (!startup_args.empty()) {
        if (auto resolved = resolve_executable_token(startup_args.front()); resolved.has_value()) {
            return resolved->string();
        }
    }

    for (const char* variable_name : {"0", "SHELL"}) {
        std::string value = cjsh_env::get_shell_variable_value(variable_name);
        if (auto resolved = resolve_executable_token(value); resolved.has_value()) {
            return resolved->string();
        }
    }

    std::string from_path = find_executable_in_path("cjsh");
    if (!from_path.empty()) {
        return normalize_path(from_path).string();
    }

    return {};
}

// choose an invocation name separately from the executable location. preserve
// names such as sh, but strip directories and the login prefix from saved argv[0].
std::string resolve_cjsh_argv0(const std::vector<std::string>& startup_args,
                               const std::string& executable_path) {
    if (!startup_args.empty()) {
        std::string cleaned = strip_login_prefix(startup_args.front());
        if (!cleaned.empty()) {
            if (cleaned.find('/') != std::string::npos) {
                std::string filename = std::filesystem::path(cleaned).filename().string();
                if (!filename.empty()) {
                    return filename;
                }
            }
            return cleaned;
        }
    }

    std::string resolved_executable = executable_path;
    if (resolved_executable.empty()) {
        resolved_executable = resolve_cjsh_executable_path(startup_args);
    }

    if (!resolved_executable.empty()) {
        std::string filename = std::filesystem::path(resolved_executable).filename().string();
        if (!filename.empty()) {
            return filename;
        }
    }

    return kDefaultCjshArgv0;
}

bool hash_executable(const std::string& name, std::string* resolved_path) {
    if (name.empty() || name.find('/') != std::string::npos) {
        if (resolved_path) {
            resolved_path->clear();
        }
        return false;
    }

    std::string resolved = resolve_command_with_cache(name, CacheUsage::Manual);
    if (resolved_path) {
        *resolved_path = resolved;
    }
    return !resolved.empty();
}

bool set_path_hash_entry(const std::string& name, const std::string& path) {
    return path_hash_cache().set_manual_entry(name, path);
}

bool remove_path_hash_entry(const std::string& name) {
    return path_hash_cache().remove_entry(name);
}

std::optional<std::string> get_path_hash_entry(const std::string& name) {
    return path_hash_cache().get_entry_path(name);
}

std::vector<PathHashEntry> get_path_hash_entries() {
    return get_entries_from_path_cache();
}

void reset_path_hash() {
    reset_path_cache_entries();
}

namespace {
bool write_configuration_file(const std::filesystem::path& target_path,
                              const std::string& content) {
    if (!target_path.parent_path().empty()) {
        std::error_code dir_error;
        (void)std::filesystem::create_directories(target_path.parent_path(), dir_error);
        if (dir_error) {
            print_error({ErrorType::RUNTIME_ERROR,
                         target_path.parent_path().string(),
                         "Failed to prepare configuration directory: " + dir_error.message(),
                         {"Check file permissions"}});
            return false;
        }
    }

    auto write_result = write_file_content(target_path.string(), content);

    if (!write_result.is_ok()) {
        print_error(
            {ErrorType::RUNTIME_ERROR, "", write_result.error(), {"Check file permissions"}});
        return false;
    }

    return true;
}

// return whether a file was loaded and submitted, not whether its commands
// succeeded. optional mode suppresses read diagnostics; missing candidates are
// skipped in either mode, and interruption prevents execution.
bool execute_startup_file_if_present(const std::filesystem::path& path, bool optional_mode,
                                     bool require_regular_file = true) {
    if (SignalHandler::startup_interrupted()) {
        return false;
    }
    if (require_regular_file) {
        if (!path_is_regular_file(path)) {
            return false;
        }
    } else {
        struct stat st{};
        if (stat(path.c_str(), &st) != 0 || S_ISDIR(st.st_mode)) {
            return false;
        }
    }

    // validate and read the same descriptor. a FIFO swapped in after the path
    // check must not block startup, and regular-file symlinks remain supported.
    auto content = read_file_content(path.string(), require_regular_file);
    if (content.is_error()) {
        if (!optional_mode) {
            print_error({ErrorType::RUNTIME_ERROR, "source", content.error(), {}});
        }
        return false;
    }
    if (SignalHandler::startup_interrupted()) {
        return false;
    }
    // capture the diagnostic path before sourced commands can change cwd. the
    // shell's source-content entry point supplies nested source and return context.
    std::error_code ec;
    auto source_path = std::filesystem::absolute(path, ec);
    if (ec) {
        source_path = path;
    }
    (void)shell->execute_script_content(content.value(), source_path.lexically_normal().string());
    return true;
}

// source at most one candidate. a command failure in a loaded primary is not a
// reason to source the alternate; only failure to load/submit reaches the fallback.
bool process_startup_file_with_fallback(const std::filesystem::path& primary,
                                        const std::filesystem::path& alternate,
                                        bool optional_mode) {
    return execute_startup_file_if_present(primary, optional_mode) ||
           execute_startup_file_if_present(alternate, optional_mode);
}

bool create_default_startup_file(const std::filesystem::path& target_path,
                                 std::string_view file_label, std::string_view load_description) {
    std::string content;
    content.reserve(128 + file_label.size() + load_description.size());
    (void)content.append("#!/usr/bin/env cjsh\n");
    (void)content.append("# cjsh ");
    (void)content.append(file_label);
    (void)content.append("\n# ");
    (void)content.append(load_description);
    content.push_back('\n');

    return write_configuration_file(target_path, content);
}

// apply the shared execution gate at each startup stage. -n must avoid executing
// configuration too, and an interrupted startup must not resume at a later file.
bool startup_files_disabled() {
    return config::secure_mode || config::no_config || config::no_exec ||
           (!config::is_posix_mode() && g_user_home_path().empty()) ||
           SignalHandler::startup_interrupted();
}
}  // namespace

bool create_profile_file(const std::filesystem::path& target_path) {
    return create_default_startup_file(target_path, "Configuration File",
                                       "this file is sourced when the shell starts in login mode");
}

bool create_env_file(const std::filesystem::path& target_path) {
    return create_default_startup_file(
        target_path, "Environment File",
        "this file is sourced for every shell start before login/interactive setup");
}

bool create_source_file(const std::filesystem::path& target_path) {
    return create_default_startup_file(
        target_path, "Source File",
        "this file is sourced when the shell starts in interactive mode");
}

bool create_logout_file(const std::filesystem::path& target_path) {
    return create_default_startup_file(
        target_path, "Logout File",
        "this file is sourced when the shell exits from a login session");
}

bool is_first_boot() {
    return config::cache_persistence_enabled && !file_exists(g_cjsh_first_boot_path());
}

// the caller selects login invocations. POSIX profiles run system then user code;
// native mode uses one primary-or-alternate profile instead of both locations.
void process_profile_files() {
    if (startup_files_disabled()) {
        return;
    }

    if (config::is_posix_mode()) {
        (void)execute_startup_file_if_present("/etc/profile", true);
        if (!cjsh_env::exit_requested() && !g_user_home_path().empty()) {
            (void)execute_startup_file_if_present(g_user_home_path() / ".profile", true);
        }
        return;
    }
    (void)process_startup_file_with_fallback(g_cjsh_profile_path(), g_cjsh_profile_alt_path(),
                                             true);
}

// native environment files precede login and interactive configuration. a nonempty
// CJSH_ENV selects only that file, even if it cannot be loaded; an empty override
// leaves the ordinary primary-or-alternate search in place.
void process_env_files() {
    if (startup_files_disabled() || config::is_posix_mode()) {
        return;
    }

    if (cjsh_env::shell_variable_is_set("CJSH_ENV")) {
        std::string env_override = cjsh_env::get_shell_variable_value("CJSH_ENV");
        if (!env_override.empty()) {
            std::filesystem::path override_path = normalize_override_path(env_override);

            (void)execute_startup_file_if_present(override_path, true);
            return;
        }
    }

    (void)process_startup_file_with_fallback(g_cjsh_env_path(), g_cjsh_env_alt_path(), true);
}

// interactive POSIX startup uses ENV after any login profiles. keep the identity
// check here too so this entry point never loads ENV under mismatched privileges.
void process_posix_env_file() {
    if (!config::is_posix_mode() || !config::interactive_mode || startup_files_disabled() ||
        getuid() != geteuid() || getgid() != getegid()) {
        return;
    }
    std::string path = cjsh_env::get_shell_variable_value("ENV");
    if (path.empty()) {
        return;
    }
    // expand parameters without splitting, globbing, tilde expansion, PATH
    // search, or evaluating ENV as a command string. catch expansion errors so
    // malformed ENV values cannot abort interactive startup.
    try {
        shell->get_parser()->expand_env_vars(path);
    } catch (const std::exception& error) {
        print_error({ErrorType::RUNTIME_ERROR, "ENV", error.what(), {}});
        return;
    }
    const std::filesystem::path startup_path(path);
    if (!startup_path.empty() && !cjsh_env::exit_requested() &&
        (startup_path.is_absolute() || !g_user_home_path().empty())) {
        (void)execute_startup_file_if_present(startup_path, true, false);
    }
}

// the shell's exit sequence selects login sessions and runs this after exit hooks.
// retain the native configuration gates rather than sourcing a logout file in POSIX mode.
void process_logout_file() {
    if (startup_files_disabled() || config::is_posix_mode()) {
        return;
    }

    (void)process_startup_file_with_fallback(g_cjsh_logout_path(), g_cjsh_logout_alt_path(), true);
}

// the caller selects interactive startup, including -i with a command or script.
// --no-source suppresses this native rc stage without disabling all startup files.
void process_source_files() {
    if (!config::source_enabled || startup_files_disabled() || config::is_posix_mode()) {
        return;
    }

    (void)process_startup_file_with_fallback(g_cjsh_source_path(), g_cjsh_source_alt_path(), false);
}

}  // namespace cjsh_filesystem

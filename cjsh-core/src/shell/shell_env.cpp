/*
  shell_env.cpp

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

#include "shell_env.h"
#include <sys/types.h>

#include <pwd.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <climits>
#include <clocale>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <system_error>
#include <unordered_map>
#include <utility>
#include "parser.h"
#include "shell_dialect.h"
#if defined(__APPLE__)
#include <crt_externs.h>
#endif

#if !defined(__APPLE__) && !(defined(__GLIBC__) && defined(_GNU_SOURCE))
extern "C" char** environ;
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "builtin.h"
#include "cjsh_filesystem.h"
#include "command_line_utils.h"
#include "error_out.h"
#include "grammar_rules.h"
#include "interpreter.h"
#include "interpreter_utils.h"
#include "numeric_utils.h"
#include "parser_utils.h"
#include "pipeline_status_utils.h"
#include "prompt.h"
#include "read_command.h"
#include "readonly_command.h"
#include "shell.h"
#include "signal_handler.h"
#include "string_utils.h"
#include "syntax_parser.h"
#include "version_command.h"

// bridge shell-visible variables, the inherited process environment, and parser
// state. startup bootstraps through getenv/setenv before importing variables;
// runtime helpers use the interpreter where scope and dialect rules matter.
// this file also owns invocation-wide exit tracking and non-prompt input reading.
namespace config {
bool login_mode = false;
bool interactive_mode = true;
bool force_interactive = false;
bool execute_command = false;
bool commands_from_stdin = false;
std::string cmd_to_execute;
bool no_exec = false;
bool no_config = false;
bool no_system_paths = false;
std::string config_directory;
bool cache_persistence_enabled = true;
bool history_persistence_enabled = true;
bool colors_enabled = true;
bool source_enabled = true;
bool completions_enabled = true;
bool completion_learning_enabled = true;
std::optional<bool> smart_cd_override;
bool smart_cd_enabled() {
    return !is_posix_mode() && smart_cd_override.value_or(!is_bash_mode());
}
bool extglob_enabled = false;
bool syntax_highlighting_enabled = true;
bool show_version = false;
bool show_help = false;
bool minimal_mode = false;
bool show_startup_time = false;
bool secure_mode = false;
bool show_title_line = true;
bool history_enabled = true;
bool history_expansion_enabled = true;
bool newline_after_execution = false;
bool suppress_sh_warning = false;
bool status_line_enabled = true;
bool status_reporting_enabled = true;
bool script_extension_interpreter_enabled = false;
bool error_suggestions_enabled = true;
bool prompt_vars_enabled = true;
long idle_timeout_seconds = 0;
long prompt_refresh_seconds = 0;
ExitConfirmationMode exit_confirmation_mode = ExitConfirmationMode::Smart;
}  // namespace config

namespace cjsh_env {

namespace {

std::vector<std::pair<std::string, std::string>> setup_user_system_vars(
    const struct passwd* pw, const std::string& directory);

// retain export declarations even when a name has no process-environment value yet.
std::unordered_set<std::string> exported_names;

// native mode mirrors these shared process settings on ordinary scalar updates.
// other names remain in shell state unless a separate export path publishes them.
bool is_process_mirrored_shell_var(const std::string& name) {
    if (name.size() < 3 || name.size() > 5) {
        return false;
    }
    switch (name[0]) {
        case 'P':
            return name == "PATH" || name == "PWD";
        case 'H':
            return name == "HOME";
        case 'U':
            return name == "USER";
        case 'S':
            return name == "SHELL";
        default:
            return false;
    }
}

#if defined(__APPLE__)
inline char** cjsh_environ() {
    return *_NSGetEnviron();
}
#else
inline char** cjsh_environ() {
    return ::environ;
}
#endif

// Every name that was in the process environment at startup or later passed to
// set_process_env. A 1024-bit bloom filter rejects absent names without hashing.
struct ProcessEnvNameSet {
    std::unordered_set<std::string> names;
    std::array<std::uint64_t, 16> bloom{};
    char** seen_environ = nullptr;
    size_t seen_length = 0;
    const char* seen_last = nullptr;

    static std::pair<size_t, size_t> bloom_bits(std::string_view name) {
        const size_t len = name.size();
        const unsigned char first = len > 0 ? static_cast<unsigned char>(name[0]) : 0U;
        const unsigned char last = len > 0 ? static_cast<unsigned char>(name[len - 1]) : 0U;
        const unsigned char mid = len > 0 ? static_cast<unsigned char>(name[len / 2]) : 0U;
        const size_t h1 = (static_cast<size_t>(first) * 131U + len * 17U + last * 3U + mid) & 1023U;
        const size_t h2 = (static_cast<size_t>(last) * 37U + static_cast<size_t>(first) * 7U +
                           static_cast<size_t>(mid) * 19U + len * 53U) &
                          1023U;
        return {h1, h2};
    }

    void record(std::string_view name) {
        const auto [h1, h2] = bloom_bits(name);
        bloom[h1 >> 6U] |= (std::uint64_t{1} << (h1 & 63U));
        bloom[h2 >> 6U] |= (std::uint64_t{1} << (h2 & 63U));
        (void)names.emplace(name);
    }

    bool might_contain(const std::string& name) const {
        const auto [h1, h2] = bloom_bits(name);
        if ((bloom[h1 >> 6U] & (std::uint64_t{1} << (h1 & 63U))) == 0 ||
            (bloom[h2 >> 6U] & (std::uint64_t{1} << (h2 & 63U))) == 0) {
            return false;
        }
        return names.find(name) != names.end();
    }

    void snapshot_environ() {
        char** env = cjsh_environ();
        seen_environ = env;
        size_t len = 0;
        if (env != nullptr) {
            while (env[len] != nullptr) {
                ++len;
            }
        }
        seen_length = len;
        seen_last = (env != nullptr && len > 0) ? env[len - 1] : nullptr;
    }

    void sync_from_environ() {
        char** env = cjsh_environ();
        seen_environ = env;
        size_t len = 0;
        if (env != nullptr) {
            for (; env[len] != nullptr; ++len) {
                const std::string_view entry(env[len]);
                record(entry.substr(0, entry.find('=')));
            }
        }
        seen_length = len;
        seen_last = (env != nullptr && len > 0) ? env[len - 1] : nullptr;
    }

    bool environ_unchanged() const {
        char** env = cjsh_environ();
        if (env != seen_environ) {
            return false;
        }
        if (env == nullptr) {
            return seen_length == 0;
        }
        if (seen_length == 0) {
            return env[0] == nullptr;
        }
        return env[seen_length - 1] == seen_last && env[seen_length] == nullptr;
    }

    void note_env_mutation() {
        char** env = cjsh_environ();
        if (env == nullptr || env != seen_environ) {
            snapshot_environ();
            return;
        }
        if (seen_length > 0 && env[seen_length - 1] == nullptr) {
            --seen_length;
            seen_last = seen_length > 0 ? env[seen_length - 1] : nullptr;
            if (seen_length > 0 && seen_last == nullptr) {
                snapshot_environ();
            }
            return;
        }
        if (env[seen_length] != nullptr) {
            seen_last = env[seen_length];
            ++seen_length;
            if (env[seen_length] != nullptr) {
                snapshot_environ();
            }
            return;
        }
        if (seen_length > 0) {
            seen_last = env[seen_length - 1];
        }
    }
};

ProcessEnvNameSet& process_env_names() {
    static ProcessEnvNameSet set = [] {
        ProcessEnvNameSet initial;
        initial.sync_from_environ();
        return initial;
    }();
    return set;
}

std::unordered_map<std::string, std::string> g_env_vars;
// signal handling reads startup state, so keep it separate from ordinary shell flags.
volatile sig_atomic_t g_startup_active = 1;
std::uint64_t g_command_sequence = 0;
std::string g_inherited_ps0;

}  // namespace

namespace detail {
bool g_exit_flag = false;
std::uint64_t g_special_var_epoch = 1;
}  // namespace detail

void set_underscore_variable(std::string_view value) {
    static std::uint64_t cached_epoch = 0;
    static std::string* cached_slot = nullptr;
    const std::uint64_t epoch = detail::g_special_var_epoch;
    if (cached_slot != nullptr && cached_epoch == epoch && !g_env_vars.empty()) {
        cached_slot->assign(value.data(), value.size());
        return;
    }
    static const std::string kUnderscore = "_";
    auto& slot = g_env_vars[kUnderscore];
    slot.assign(value.data(), value.size());
    cached_slot = &slot;
    cached_epoch = epoch;
}

// establish process variables before cjsh.cpp imports them into the shell and
// parser. account defaults fill gaps without replacing deliberate caller identity.
void setup_environment_variables(const char* argv0) {
    setup_path_variables();
    // An exported PS0 can change after startup. Only expand a new shell template.
    const char* ps0 = getenv("PS0");
    g_inherited_ps0 = ps0 ? ps0 : "";

    std::string shell_value = "cjsh";
    std::string existing_shell_value;
    // raw getenv here: bootstrap from process env before shell vars exist.
    if (const char* existing_shell_env = getenv("SHELL");
        existing_shell_env != nullptr && existing_shell_env[0] != '\0') {
        existing_shell_value = existing_shell_env;
        shell_value = existing_shell_value;
    }

    (void)unsetenv("0");
    (void)unsetenv("?");
    (void)unsetenv("!");
    env_vars().insert_or_assign("0", argv0 != nullptr ? argv0 : "cjsh");

    // a usable inherited SHELL describes the caller's chosen shell and wins over
    // our executable candidate. repair only missing or placeholder values.
    const bool existing_invalid = existing_shell_value.empty() ||
                                  existing_shell_value.front() == '-' || shell_value == "cjsh";
    if (existing_invalid) {
        std::string candidate_shell;

        // $0 preserves the supplied invocation name. SHELL gets a separate candidate
        // with any login prefix removed and relative executable paths resolved now.
        if (argv0 != nullptr) {
            std::string argv0_str(argv0);
            if (!argv0_str.empty() && argv0_str.front() == '-') {
                (void)argv0_str.erase(argv0_str.begin());
            }
            if (!argv0_str.empty()) {
                if (argv0_str.find('/') != std::string::npos) {
                    // without a current directory, a relative path names no fixed file.
                    std::error_code absolute_error;
                    const std::filesystem::path path_candidate =
                        std::filesystem::absolute(argv0_str, absolute_error);
                    if (!absolute_error) {
                        candidate_shell = path_candidate.lexically_normal().string();
                    }
                } else {
                    std::string resolved_shell =
                        cjsh_filesystem::find_executable_in_path(argv0_str);
                    if (!resolved_shell.empty()) {
                        candidate_shell = resolved_shell;
                    } else {
                        candidate_shell = argv0_str;
                    }
                }
            }
        }

        if (candidate_shell.empty() && !existing_shell_value.empty() &&
            existing_shell_value.front() == '-') {
            candidate_shell = existing_shell_value.substr(1);
        }

        if (!candidate_shell.empty()) {
            shell_value = candidate_shell;
        }
    }

    if (!shell_value.empty() && shell_value.front() == '-') {
        (void)shell_value.erase(shell_value.begin());
    }
    if (shell_value.empty()) {
        shell_value = "cjsh";
    }

    (void)cjsh_env::set_process_env("SHELL", shell_value.c_str(), 1);
    (void)cjsh_env::set_process_env("_", shell_value.c_str(), 1);

    const std::string parent_pid = std::to_string(getppid());
    if (getenv("PPID") != nullptr) {
        (void)cjsh_env::set_process_env("PPID", parent_pid.c_str(), 1);
    } else {
        env_vars().insert_or_assign("PPID", parent_pid);
    }
    if (!config::is_posix_mode()) {
        env_vars().insert_or_assign("UID", std::to_string(getuid()));
        env_vars().insert_or_assign("EUID", std::to_string(geteuid()));

        struct utsname uts{};
        std::string hosttype = "unknown";
        std::string ostype = "unknown";
        std::string machtype = "unknown";
        if (uname(&uts) == 0) {
            hosttype = uts.machine;
#if defined(__APPLE__)
            ostype = std::string("darwin") + uts.release;
            machtype = hosttype + "-apple-" + ostype;
#elif defined(__linux__)
            ostype = "linux-gnu";
            machtype = hosttype + "-pc-" + ostype;
#else
            ostype = string_utils::to_lower_copy(uts.sysname);
            machtype = hosttype + "-unknown-" + ostype;
#endif
        }
        if (getenv("HOSTTYPE") == nullptr) {
            env_vars().insert_or_assign("HOSTTYPE", hosttype);
        }
        if (getenv("OSTYPE") == nullptr) {
            env_vars().insert_or_assign("OSTYPE", ostype);
        }
        if (getenv("MACHTYPE") == nullptr) {
            env_vars().insert_or_assign("MACHTYPE", machtype);
        }
        if (config::is_bash_mode() && getenv("COMP_WORDBREAKS") == nullptr) {
            env_vars().insert_or_assign("COMP_WORDBREAKS", " \t\n\"'><=;|&(:");
        }
    }
    // A shell that starts without PATH searches the default path of the system, as bash and
    // dash do. The value is a shell variable, so commands do not inherit it.
    if (getenv("PATH") == nullptr) {
        env_vars().insert_or_assign("PATH", cjsh_filesystem::default_utility_path());
    }
    // POSIX: OPTIND is 1 when the shell starts, whatever the environment held.
    if (getenv("OPTIND") != nullptr) {
        (void)cjsh_env::set_process_env("OPTIND", "1", 1);
    } else {
        env_vars().insert_or_assign("OPTIND", "1");
    }

    // Account lookup supplies missing USER/LOGNAME fields and, in native cjsh
    // mode, a missing or empty HOME. POSIX and Bash modes leave HOME untouched.
    const char* inherited_home = getenv("HOME");
    const bool synthesize_home = !config::is_posix_mode() && !config::is_bash_mode() &&
                                 (inherited_home == nullptr || inherited_home[0] == '\0');
    const bool needs_account =
        getenv("USER") == nullptr || getenv("LOGNAME") == nullptr || synthesize_home;
    const struct passwd* pw = needs_account ? getpwuid(getuid()) : nullptr;

    if (!needs_account || pw != nullptr) {
        auto env_vars = setup_user_system_vars(
            pw, shell ? shell->get_builtins()->get_current_directory() : std::string{});

        for (const auto& [name, value] : env_vars) {
            (void)cjsh_env::set_process_env(name.c_str(), value.c_str(), 1);
        }
    }
}

// use interpreter lookup once available so callers see shell bindings, not just
// exported variables. process lookup remains available during early bootstrap.
std::string get_shell_variable_value(const std::string& name) {
    if (shell) {
        if (auto* interpreter = shell->get_interpreter()) {
            return interpreter->get_variable_value(name);
        }
    }
    // raw getenv fallback: interpreter not available yet.
    const char* value = getenv(name.c_str());
    return value != nullptr ? value : "";
}

std::string get_shell_variable_value(const char* name) {
    if (name == nullptr) {
        return {};
    }
    return get_shell_variable_value(std::string(name));
}

// existence is distinct from an empty value, notably for IFS and startup overrides.
bool shell_variable_is_set(const std::string& name) {
    if (shell) {
        if (auto* interpreter = shell->get_interpreter()) {
            return interpreter->get_variable_manager().variable_is_set(name);
        }
    }
    // raw getenv fallback: interpreter not available yet.
    return getenv(name.c_str()) != nullptr;
}

bool shell_variable_is_set(const char* name) {
    if (name == nullptr) {
        return false;
    }
    return shell_variable_is_set(std::string(name));
}

// write a global scalar through variable management so parser state and the
// dialect's process-mirroring policy are updated together. this requires a live
// interpreter; unlike reads, writes do not fall back to bootstrap process state.
namespace {
std::string g_globignore;
}  // namespace

const std::string& active_globignore() {
    return g_globignore;
}

bool variable_has_effect(std::string_view name) {
    // The check of the first character comes first, because each assignment calls this function.
    if (name.empty() || (name.front() != 'G' && name.front() != 'L')) {
        return false;
    }
    return name == "GLOBIGNORE" || name == "LC_ALL" || name == "LC_CTYPE" || name == "LC_COLLATE" ||
           name == "LC_NUMERIC" || name == "LC_TIME" || name == "LANG";
}

void variable_changed(std::string_view name) {
    if (!variable_has_effect(name)) {
        return;
    }
    if (name == "GLOBIGNORE" && !config::is_posix_mode() && shell) {
        // Patterns turn dotglob on. Only the removal of the variable turns it off, as in Bash.
        const bool is_set = shell_variable_is_set("GLOBIGNORE");
        g_globignore = is_set ? get_shell_variable_value("GLOBIGNORE") : std::string();
        if (!is_set || g_globignore.find_first_not_of(':') != std::string::npos) {
            shell->set_shell_option(ShellOption::Dotglob, is_set);
        }
        return;
    }
    auto lookup_nonempty = [](const char* var_name) -> std::optional<std::string> {
        if (cjsh_env::shell_variable_is_set(var_name)) {
            std::string val = cjsh_env::get_shell_variable_value(var_name);
            if (!val.empty()) {
                return val;
            }
        }
        if (const char* env_val = getenv(var_name); env_val != nullptr && env_val[0] != '\0') {
            return std::string(env_val);
        }
        return std::nullopt;
    };
    const auto lc_all = lookup_nonempty("LC_ALL");
    const auto lang = lookup_nonempty("LANG");
    auto apply_category = [&](int category, const char* cat_name) {
        std::string target;
        if (lc_all) {
            target = *lc_all;
        } else if (auto specific = lookup_nonempty(cat_name)) {
            target = *specific;
        } else if (lang) {
            target = *lang;
        }
        if (std::setlocale(category, target.c_str()) == nullptr && !target.empty()) {
            (void)std::setlocale(category, "C");
        }
    };
    if (name == "LC_ALL" || name == "LANG") {
        apply_category(LC_CTYPE, "LC_CTYPE");
        apply_category(LC_COLLATE, "LC_COLLATE");
        apply_category(LC_NUMERIC, "LC_NUMERIC");
        apply_category(LC_TIME, "LC_TIME");
    } else if (name == "LC_CTYPE") {
        apply_category(LC_CTYPE, "LC_CTYPE");
    } else if (name == "LC_COLLATE") {
        apply_category(LC_COLLATE, "LC_COLLATE");
    } else if (name == "LC_NUMERIC") {
        apply_category(LC_NUMERIC, "LC_NUMERIC");
    } else if (name == "LC_TIME") {
        apply_category(LC_TIME, "LC_TIME");
    }
}

bool set_shell_variable_value(const std::string& name, const std::string& value) {
    if (!shell) {
        return false;
    }
    auto* interpreter = shell->get_interpreter();
    if (!interpreter) {
        return false;
    }
    auto& variables = interpreter->get_variable_manager();
    if (!variables.writable(name)) {
        return false;
    }
    variables.set_environment_variable(name, value);
    variable_changed(name);
    return true;
}

// remove the global environment-map binding and its parser copy. this is not
// local-scope removal; callers targeting a local binding use the helper below.
bool unset_shell_variable_value(const std::string& name) {
    if (!shell) {
        return false;
    }
    auto* interpreter = shell->get_interpreter();
    if (!interpreter) {
        return false;
    }
    (void)env_vars().erase(name);
    if (name == "PATH") {
        cjsh_filesystem::reset_path_hash();
    }
    if (name == "OPTIND") {
        (void)set_shell_variable_value("GETOPTS_POS", "1");
    }
    if (name == "PIPESTATUS" || name == "_") {
        invalidate_special_var_cache();
    }

    mirror_unset_from_process_env(name);
    variable_changed(name);
    return true;
}

void mark_exported(const std::string& name) {
    exported_names.insert(name);
}

bool is_marked_exported(const std::string& name) {
    return !exported_names.empty() && exported_names.count(name) != 0;
}

void forget_exported(const std::string& name) {
    (void)exported_names.erase(name);
}

void unmark_exported(const std::string& name) {
    forget_exported(name);
    mirror_unset_from_process_env(name);
}

// merge explicit declarations with inherited environment entries, then sort so
// export listings are stable regardless of hash iteration or process-env order.
std::vector<std::string> exported_variable_names() {
    auto names = exported_names;
    for (char** env = cjsh_environ(); *env != nullptr; ++env) {
        std::string entry(*env);
        names.insert(entry.substr(0, entry.find('=')));
    }
    std::vector<std::string> result(names.begin(), names.end());
    std::sort(result.begin(), result.end());
    return result;
}

// produce reusable shell text: literal quotes require ending the single-quoted
// segment, emitting an escaped quote, and reopening the segment.
std::string quote_shell_value(const std::string& value) {
    std::string result = "'";
    for (const char c : value) {
        if (c == '\'') {
            result += "'\\''";
        } else {
            result += c;
        }
    }
    return result + "'";
}

namespace {

// The byte count of the printable character at offset, or 0 for a control
// character and for a byte that the locale cannot decode.
size_t printable_length(std::string_view value, size_t offset) {
    const auto byte = static_cast<unsigned char>(value[offset]);
    if (byte < 0x80) {
        return byte >= 0x20 && byte != 0x7f ? 1 : 0;
    }
    if (MB_CUR_MAX <= 1) {
        return 0;
    }
    std::mbstate_t state{};
    wchar_t wide = 0;
    const size_t length = std::mbrtowc(&wide, value.data() + offset, value.size() - offset, &state);
    if (length == 0 || length > value.size() - offset ||
        std::iswprint(static_cast<wint_t>(wide)) == 0) {
        return 0;
    }
    return length;
}

// Bash treats these characters as special in a word that it prints for reuse.
bool has_shell_meta(std::string_view value) {
    for (size_t i = 0; i < value.size(); ++i) {
        const char c = value[i];
        if (std::string_view(" \t\n'\"\\|&;()<>!{}*[?]^$`").find(c) != std::string_view::npos) {
            return true;
        }
        if (c == '~' && (i == 0 || value[i - 1] == '=' || value[i - 1] == ':')) {
            return true;
        }
        if (c == '#' && i == 0) {
            return true;
        }
    }
    return false;
}

}  // namespace

bool value_needs_ansi_quote(std::string_view value) {
    for (size_t i = 0; i < value.size();) {
        const size_t length = printable_length(value, i);
        if (length == 0) {
            return true;
        }
        i += length;
    }
    return false;
}

std::string quote_ansi_value(std::string_view value) {
    std::string result = "$'";
    for (size_t i = 0; i < value.size();) {
        const auto byte = static_cast<unsigned char>(value[i]);
        const char* escape = nullptr;
        switch (byte) {
            case 0x1b:
                escape = "\\E";
                break;
            case '\a':
                escape = "\\a";
                break;
            case '\b':
                escape = "\\b";
                break;
            case '\f':
                escape = "\\f";
                break;
            case '\n':
                escape = "\\n";
                break;
            case '\r':
                escape = "\\r";
                break;
            case '\t':
                escape = "\\t";
                break;
            case '\v':
                escape = "\\v";
                break;
            case '\\':
                escape = "\\\\";
                break;
            case '\'':
                escape = "\\'";
                break;
            default:
                break;
        }
        if (escape != nullptr) {
            result += escape;
            ++i;
            continue;
        }
        if (const size_t length = printable_length(value, i); length != 0) {
            result.append(value, i, length);
            i += length;
            continue;
        }
        result.push_back('\\');
        result.push_back(static_cast<char>('0' + ((byte >> 6) & 7)));
        result.push_back(static_cast<char>('0' + ((byte >> 3) & 7)));
        result.push_back(static_cast<char>('0' + (byte & 7)));
        ++i;
    }
    return result + "'";
}

std::string quote_declared_value(std::string_view value) {
    if (value_needs_ansi_quote(value)) {
        return quote_ansi_value(value);
    }
    std::string result = "\"";
    for (const char c : value) {
        if (c == '"' || c == '$' || c == '`' || c == '\\') {
            result.push_back('\\');
        }
        result.push_back(c);
    }
    return result + '"';
}

std::string format_array_assignment(const std::vector<std::pair<std::string, std::string>>& entries,
                                    bool associative) {
    std::string result = "(";
    for (const auto& [key, element] : entries) {
        if (!associative && result.size() > 1) {
            result.push_back(' ');
        }
        result.push_back('[');
        result += associative && (key == "@" || value_needs_ansi_quote(key) || has_shell_meta(key))
                      ? quote_declared_value(key)
                      : key;
        result += "]=";
        result += quote_declared_value(element);
        if (associative) {
            result.push_back(' ');
        }
    }
    return result + ')';
}

std::string quote_single_value(std::string_view value) {
    if (value_needs_ansi_quote(value)) {
        return quote_ansi_value(value);
    }
    // Bash prints one quote character as an escape and not as a quoted string.
    return value == "'" ? "\\'" : quote_shell_value(std::string(value));
}

std::string quote_reusable_value(std::string_view value) {
    if (value.empty()) {
        return "''";
    }
    if (value_needs_ansi_quote(value) || has_shell_meta(value)) {
        return quote_single_value(value);
    }
    return std::string(value);
}

std::string quote_trace_value(std::string_view value) {
    if (!config::is_posix_mode()) {
        return quote_reusable_value(value);
    }
    const bool plain =
        !value.empty() && std::all_of(value.begin(), value.end(), [](unsigned char ch) {
            return std::isalnum(ch) != 0 ||
                   std::string_view("_@%+=:,./-").find(static_cast<char>(ch)) !=
                       std::string_view::npos;
        });
    return plain ? std::string(value) : quote_shell_value(std::string(value));
}

std::string quote_backslash_value(std::string_view value) {
    if (value.empty()) {
        return "''";
    }
    if (value_needs_ansi_quote(value)) {
        return quote_ansi_value(value);
    }
    std::string result;
    for (size_t i = 0; i < value.size(); ++i) {
        const char c = value[i];
        if (std::string_view(" \t\n!\"$&'()*,;<>?[\\]^`{|}").find(c) != std::string_view::npos ||
            (c == '#' && i == 0) ||
            (c == '~' && (i == 0 || value[i - 1] == ':' || value[i - 1] == '='))) {
            result.push_back('\\');
        }
        result.push_back(c);
    }
    return result;
}

int set_process_env(const char* name, const char* value, int overwrite) {
    auto& env_set = process_env_names();
    env_set.record(name);
    const int rc = setenv(name, value, overwrite);
    if (rc == 0) {
        env_set.note_env_mutation();
    }
    return rc;
}

bool process_env_may_have(const std::string& name) {
    auto& env_set = process_env_names();
    if (env_set.might_contain(name)) {
        return true;
    }
    if (env_set.environ_unchanged()) {
        return false;
    }
    env_set.sync_from_environ();
    return env_set.might_contain(name);
}

// Preserve inherited and explicit exports. Allexport also exports new assignments.
void mirror_set_to_process_env(const std::string& name, const std::string& value) {
    const bool explicit_export =
        !exported_names.empty() && exported_names.find(name) != exported_names.end();
    const bool allexport = shell && shell->get_shell_option(ShellOption::Allexport);
    if ((explicit_export || allexport ||
         (process_env_names().might_contain(name) && getenv(name.c_str()) != nullptr)) &&
        is_valid_env_name(name)) {
        if (!explicit_export) {
            exported_names.insert(name);
        }
        (void)cjsh_env::set_process_env(name.c_str(), value.c_str(), 1);
        variable_changed(name);
        return;
    }
    if (!config::is_posix_mode() && is_process_mirrored_shell_var(name)) {
        (void)cjsh_env::set_process_env(name.c_str(), value.c_str(), 1);
    }
    variable_changed(name);
}

void mirror_unset_from_process_env(const std::string& name) {
    if (!exported_names.empty()) {
        exported_names.erase(name);
    }
    if (process_env_may_have(name) && unsetenv(name.c_str()) == 0) {
        process_env_names().note_env_mutation();
    }
    variable_changed(name);
}

// The variable manager resolves subscripts and local bindings before assignment.
bool set_shell_or_local_variable_value(Shell* shell, const std::string& name,
                                       const std::string& value) {
    auto* interpreter = shell != nullptr ? shell->get_interpreter() : nullptr;
    if (interpreter == nullptr) {
        return set_shell_variable_value(name, value);
    }
    if (!interpreter->get_variable_manager().assign_variable(name, value)) {
        return false;
    }
    variable_changed(name);
    return true;
}

bool unset_shell_or_local_variable_value(Shell* shell, const std::string& name) {
    if (shell != nullptr) {
        if (auto* interpreter = shell->get_interpreter();
            interpreter && interpreter->is_local_variable(name)) {
            (void)interpreter->unset_local_variable(name);
            return true;
        }
    }

    return unset_shell_variable_value(name);
}

void setup_path_variables(const std::string& paths_file, const std::string& paths_directory) {
    // read system paths before native startup files, which may override PATH.
    // clean invocations preserve PATH exactly, including empty and absent values.
    if (config::no_system_paths || config::no_config || config::secure_mode ||
        config::is_posix_mode() || config::no_exec) {
        return;
    }

    // preserve toolchain precedence and all PATH components in non-login shells
    // with a nonempty inherited PATH. use process state before shell vars exist.
    const char* inherited_path = getenv("PATH");
    if (!config::login_mode && inherited_path != nullptr && inherited_path[0] != '\0') {
        return;
    }

    // when rebuilding PATH, retain the first occurrence of each nonempty component.
    // unlike the early-return path above, this drops duplicates and empty entries.
    std::vector<std::string> paths;
    auto append_paths = [&](const std::string& value) {
        size_t start = 0;
        while (start < value.size()) {
            const size_t end = value.find(':', start);
            const std::string entry = value.substr(start, end - start);
            if (!entry.empty() && std::find(paths.begin(), paths.end(), entry) == paths.end()) {
                paths.push_back(entry);
            }
            if (end == std::string::npos) {
                break;
            }
            start = end + 1;
        }
    };
    auto read_paths_file = [&](const std::filesystem::path& file) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(file, ec)) {
            return;
        }
        std::ifstream stream(file);
        std::string line;
        while (std::getline(stream, line)) {
            line = string_utils::trim_ascii_whitespace_copy(line);
            if (!line.empty() && line.front() != '#') {
                append_paths(line);
            }
        }
    };

    // load the main system list before sorted drop-ins for deterministic precedence.
    // unreadable or non-regular files contribute nothing rather than aborting startup.
    read_paths_file(paths_file);
    std::vector<std::filesystem::path> path_files;
    std::error_code ec;
    std::filesystem::directory_iterator it(
        paths_directory, std::filesystem::directory_options::skip_permission_denied, ec);
    for (; !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
        if (it->path().filename().string().front() != '.') {
            path_files.push_back(it->path());
        }
    }
    std::sort(path_files.begin(), path_files.end());
    for (const auto& file : path_files) {
        read_paths_file(file);
    }

    // file entries are literal data; no shell expansion or external path_helper
    // process is needed. inherited components follow the system entries, and the
    // built-in search path is only a fallback when neither source supplied any.
    if (inherited_path != nullptr) {
        append_paths(inherited_path);
    }
    if (paths.empty()) {
        append_paths("/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin");
    }
    (void)cjsh_env::set_process_env("PATH", string_utils::join_strings(paths, ":").c_str(), 1);
}

namespace {

// return identity and shell defaults for the caller to publish, while installing
// some bootstrap values such as PWD, SHLVL, and prompts directly in process state.
std::vector<std::pair<std::string, std::string>> setup_user_system_vars(
    const struct passwd* pw, const std::string& directory) {
    std::vector<std::pair<std::string, std::string>> env_vars;

    // preserve caller identity labels, even when explicitly empty. only fill
    // absent labels from the real user's account database.
    if (getenv("USER") == nullptr && pw != nullptr) {
        (void)env_vars.emplace_back("USER", std::string(pw->pw_name));
    }
    if (getenv("LOGNAME") == nullptr && pw != nullptr) {
        (void)env_vars.emplace_back("LOGNAME", std::string(pw->pw_name));
    }

    // raw getenv here: HOME bootstrap before shell vars exist.
    // Native cjsh fills missing/empty HOME from passwd; POSIX and Bash preserve it.
    if (const char* current_home = getenv("HOME");
        current_home != nullptr &&
        (current_home[0] != '\0' || config::is_posix_mode() || config::is_bash_mode())) {
        (void)env_vars.emplace_back("HOME", std::string(current_home));
    } else if (!config::is_posix_mode() && !config::is_bash_mode() && pw != nullptr) {
        const std::string home_value(pw->pw_dir);
        (void)cjsh_env::set_process_env("HOME", home_value.c_str(), 1);
        (void)env_vars.emplace_back("HOME", home_value);
    }

    // a truncated name need not end in a zero byte, so keep one in reserve.
    char hostname[256] = {0};
    if (getenv("HOSTNAME") == nullptr && gethostname(hostname, sizeof(hostname) - 1) == 0) {
        cjsh_env::env_vars().insert_or_assign("HOSTNAME", hostname);
    }

    std::string current_path =
        directory.empty() ? cjsh_filesystem::safe_current_directory() : directory;
    // startup already resolved this through Built_ins. standalone callers retain
    // a logical PWD only if it is a logical path of the actual cwd.
    if (const char* inherited_pwd = getenv("PWD");
        directory.empty() && inherited_pwd &&
        cjsh_filesystem::names_current_directory(inherited_pwd)) {
        current_path = inherited_pwd;
    }

    (void)cjsh_env::set_process_env("PWD", current_path.c_str(), 1);
    // Like Bash, OLDPWD has the export attribute before its first value.
    cjsh_env::mark_exported("OLDPWD");
    if (getenv("IFS") != nullptr) {
        (void)env_vars.emplace_back("IFS", " \t\n");
    } else {
        cjsh_env::env_vars().insert_or_assign("IFS", " \t\n");
    }

    int shlvl = 1;
    // raw getenv here: each new shell increments the inherited nesting level;
    // a missing or unparsable value starts at one.
    if (const char* current_shlvl = getenv("SHLVL");
        current_shlvl != nullptr && numeric_utils::parse_int_strict(current_shlvl, shlvl) &&
        shlvl < INT_MAX) {
        shlvl = shlvl < 0 ? 1 : shlvl + 1;
    } else {
        shlvl = 1;
    }
    std::string shlvl_str = std::to_string(shlvl);
    (void)cjsh_env::set_process_env("SHLVL", shlvl_str.c_str(), 1);

    pipeline_status_utils::set_last_status_env(0);

    auto version_str = get_version();
    if (getenv("CJSH_VERSION") != nullptr) {
        (void)env_vars.emplace_back("CJSH_VERSION", version_str);
    } else {
        cjsh_env::env_vars().insert_or_assign("CJSH_VERSION", version_str);
    }

    if (config::is_posix_mode()) {
        if (getenv("POSIXLY_CORRECT") != nullptr) {
            (void)env_vars.emplace_back("POSIXLY_CORRECT", "1");
        } else {
            cjsh_env::env_vars().insert_or_assign("POSIXLY_CORRECT", "1");
        }
    }

    // raw getenv here: prompts are bootstrapped before shell vars exist. Keep default
    // prompt variables unexported in shell storage unless already exported in the environment.
    const char* inherited_ps1 = getenv("PS1");
    constexpr const char* legacy_default_ps1 = "\\S  [color=#5fd7ff]\\W[/color] \\g";
    if (inherited_ps1 == nullptr) {
        cjsh_env::env_vars().insert_or_assign("PS1", prompt::default_primary_prompt_template());
    } else if (std::strcmp(inherited_ps1, legacy_default_ps1) == 0) {
        std::string default_ps1 = prompt::default_primary_prompt_template();
        (void)cjsh_env::set_process_env("PS1", default_ps1.c_str(), 1);
    }

    // only absent secondary and trace prompts get defaults; explicit empty values
    // must remain empty, just as a custom primary prompt is preserved.
    if (getenv("PS2") == nullptr) {
        cjsh_env::env_vars().insert_or_assign("PS2", prompt::default_secondary_prompt_template());
    }

    if (getenv("PS4") == nullptr) {
        cjsh_env::env_vars().insert_or_assign("PS4", "+ ");
    }

    return env_vars;
}

}  // namespace

bool is_valid_env_name(const std::string& name) {
    return is_valid_identifier(name);
}

// an explicitly empty IFS disables delimiter splitting; only an unset IFS uses
// the shell's default whitespace delimiters.
std::string_view get_ifs_delimiters_view(std::string& storage) {
    static const std::string kIfsName = "IFS";
    static constexpr std::string_view kDefaultIfs = " \t\n";
    if (shell) {
        if (auto* interpreter = shell->get_interpreter()) {
            const auto lookup = interpreter->get_variable_manager().find_plain_scalar_ptr(kIfsName);
            if (lookup.resolved) {
                return lookup.value != nullptr ? std::string_view(*lookup.value) : kDefaultIfs;
            }
            if (auto value = interpreter->get_variable_manager().get_variable_if_set(kIfsName)) {
                storage = std::move(*value);
                return storage;
            }
            return kDefaultIfs;
        }
    }
    const char* value = getenv("IFS");
    return value != nullptr ? std::string_view(value) : kDefaultIfs;
}

std::string get_ifs_delimiters() {
    std::string storage;
    const std::string_view view = get_ifs_delimiters_view(storage);
    if (!storage.empty() && view.data() == storage.data()) {
        return storage;
    }
    return std::string(view);
}

// collect only the contiguous assignment prefix. after the first command word,
// assignment-looking tokens are ordinary arguments and must remain in argv.
size_t collect_env_assignments(const std::vector<std::string>& args,
                               std::vector<std::pair<std::string, std::string>>& env_assignments) {
    size_t cmd_start_idx = 0;
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string& token = args[i];
        std::string name;
        std::string value;
        if (parse_env_assignment(token, name, value)) {
            env_assignments.push_back({name, value});
            cmd_start_idx = i + 1;
            continue;
        }
        break;
    }
    return cmd_start_idx;
}

void PreparedCommand::set_args(std::vector<std::string> words, size_t assignment_count) {
    if (assignment_count == 0) {
        args = std::move(words);
        prefixed_args.clear();
        return;
    }
    prefixed_args = std::move(words);
    args.assign(prefixed_args.begin() + static_cast<std::ptrdiff_t>(assignment_count),
                prefixed_args.end());
}

PreparedCommand prepare_command(std::vector<std::string> args) {
    PreparedCommand command;
    const size_t start = collect_env_assignments(args, command.assignments);
    command.set_args(std::move(args), start);
    return command;
}

bool remove_readonly_assignments(std::vector<std::pair<std::string, std::string>>& env_assignments,
                                 bool has_command) {
    const auto first_removed =
        std::remove_if(env_assignments.begin(), env_assignments.end(), [](const auto& assignment) {
            return !readonly_manager_can_assign(assignment.first, "assignment");
        });
    const bool found = first_removed != env_assignments.end();
    env_assignments.erase(first_removed, env_assignments.end());
    return !found || (has_command && config::is_bash_mode());
}

// publish command-prefix values to the process environment only. parent-shell
// execution that needs restoration uses TemporaryEnvAssignmentScope instead.
void apply_env_assignments(
    const std::vector<std::pair<std::string, std::string>>& env_assignments) {
    for (const auto& env : env_assignments) {
        (void)cjsh_env::set_process_env(env.first.c_str(), env.second.c_str(), 1);
    }
}

std::vector<std::string> parse_shell_command(const std::string& command) {
    return command_line_utils::tokenize_shell_words(command);
}

// provide mutable, null-terminated strings for exec APIs without borrowing the
// caller's storage. returned pointers last only until the next call on this thread;
// the returned vector owns the pointer array, not the argument buffers.
std::vector<char*> build_exec_argv(const std::vector<std::string>& args) {
    static thread_local std::vector<std::unique_ptr<char[]>> arg_buffers;
    arg_buffers.clear();

    std::vector<char*> c_args;
    c_args.reserve(args.size() + 1);
    for (const auto& arg : args) {
        auto buf = std::make_unique<char[]>(arg.size() + 1);
        (void)std::memcpy(buf.get(), arg.c_str(), arg.size() + 1);
        c_args.push_back(buf.get());
        arg_buffers.push_back(std::move(buf));
    }
    c_args.push_back(nullptr);
    return c_args;
}

std::string pre_execution_prompt() {
    auto value = get_shell_variable_value("PS0");
    if (value == g_inherited_ps0) {
        return {};
    }
    return value;
}

// probe standard descriptors in order because stdin may be redirected while
// stdout or stderr still names a terminal. preserve each old dimension when the
// terminal reports zero rather than replacing useful values with unknown sizes.
bool update_terminal_dimensions() {
    struct winsize ws{};

    const int fds[] = {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO};
    bool updated = false;

    for (int fd : fds) {
        if (fd < 0) {
            continue;
        }

        if (ioctl(fd, TIOCGWINSZ, &ws) == 0 && (ws.ws_col > 0 || ws.ws_row > 0)) {
            updated = true;
            break;
        }
    }

    if (!updated) {
        return false;
    }

    if (ws.ws_col > 0) {
        (void)set_shell_variable_value("COLUMNS", std::to_string(ws.ws_col));
    }

    if (ws.ws_row > 0) {
        (void)set_shell_variable_value("LINES", std::to_string(ws.ws_row));
    }

    return updated;
}

// import process entries after bootstrap, then give the parser the same snapshot.
// this overlays existing shell variables; it does not erase shell-only bindings.
void sync_env_vars_from_system(Shell& shell) {
    auto& env_map = env_vars();
    char** const env_start = cjsh_environ();
    size_t env_count = 0;
    for (char** env = env_start; *env != nullptr; ++env) {
        ++env_count;
    }
    env_map.reserve(env_map.size() + env_count);
    for (char** env = env_start; *env != nullptr; ++env) {
        std::string_view env_str(*env);
        size_t eq_pos = env_str.find('=');
        if (eq_pos != std::string::npos) {
            env_map.insert_or_assign(std::string(env_str.substr(0, eq_pos)),
                                     std::string(env_str.substr(eq_pos + 1)));
        }
    }
    invalidate_special_var_cache();
}

std::unordered_map<std::string, std::string>& env_vars() {
    return g_env_vars;
}

// make assignment prefixes visible to a command in all three variable stores.
// persistent prefixes deliberately skip backups; other prefixes restore process
// and shell values independently because they may have differed before dispatch.
TemporaryEnvAssignmentScope::TemporaryEnvAssignmentScope(
    Shell* shell, const std::vector<std::pair<std::string, std::string>>& assignments, bool persist,
    bool mirror_process_env)
    : shell_(shell),
      mirror_process_env_(mirror_process_env),
      depth_(function_depth()),
      outer_(std::exchange(active_, this)) {
    if (!shell_) {
        return;
    }
    auto* variables = shell_->get_interpreter() == nullptr
                          ? nullptr
                          : &shell_->get_interpreter()->get_variable_manager();
    saved_exports_ = variables == nullptr ? 0 : variables->saved_export_count();
    if (!persist) {
        // repeated assignments to one name must restore its value from before
        // the entire prefix, not an intermediate value from another assignment.
        std::unordered_set<std::string> saved;
        const bool deduplicate = assignments.size() > 1;
        backups_.reserve(assignments.size());
        for (const auto& [name, value] : assignments) {
            if (deduplicate && !saved.insert(name).second) {
                continue;
            }
            Backup backup{name, std::nullopt, std::nullopt};
            if (mirror_process_env_ && process_env_may_have(name)) {
                if (const char* process_value = getenv(name.c_str())) {
                    backup.process_value = process_value;
                }
            }
            if (auto it = g_env_vars.find(name); it != g_env_vars.end()) {
                backup.shell_value = it->second;
            }
            if (variables != nullptr) {
                backup.hiding = variables->take_hiding_bindings(name);
            }
            backups_.push_back(std::move(backup));
        }
    }
    for (const auto& [name, value] : assignments) {
        if (persist && variables != nullptr && variables->is_local_variable(name)) {
            (void)variables->assign_variable(name, value);
        } else {
            g_env_vars[name] = value;
        }
        if (name == "PIPESTATUS" || name == "_") {
            invalidate_special_var_cache();
        }
        if (mirror_process_env_) {
            (void)cjsh_env::set_process_env(name.c_str(), value.c_str(), 1);
        }
        variable_changed(name);
    }
}

// restore both presence and value, then refresh the parser from the restored
// shell map. a persistent scope has no backups and leaves its assignments in place.
TemporaryEnvAssignmentScope::~TemporaryEnvAssignmentScope() {
    active_ = outer_;
    for (auto it = backups_.rbegin(); it != backups_.rend(); ++it) {
        restore(*it);
    }
}

void TemporaryEnvAssignmentScope::restore(Backup& backup) {
    if (mirror_process_env_) {
        if (backup.process_value) {
            (void)cjsh_env::set_process_env(backup.name.c_str(), backup.process_value->c_str(), 1);
        } else if (unsetenv(backup.name.c_str()) == 0) {
            process_env_names().note_env_mutation();
        }
    }
    if (backup.shell_value) {
        g_env_vars[backup.name] = *backup.shell_value;
    } else {
        (void)g_env_vars.erase(backup.name);
    }
    if (backup.name == "PIPESTATUS" || backup.name == "_") {
        invalidate_special_var_cache();
    }
    if (shell_->get_interpreter() != nullptr) {
        auto& variables = shell_->get_interpreter()->get_variable_manager();
        variables.restore_hiding_bindings(backup.name, std::move(backup.hiding));
        variables.correct_saved_export(backup.name, saved_exports_, backup.process_value);
    }
    if (backup.kept_value) {
        keep_after_restore(backup);
    }
    variable_changed(backup.name);
}

TemporaryEnvAssignmentScope* TemporaryEnvAssignmentScope::active_ = nullptr;

size_t TemporaryEnvAssignmentScope::function_depth() {
    return shell && shell->get_interpreter() != nullptr
               ? shell->get_interpreter()->get_variable_manager().function_scope_depth()
               : 0;
}

TemporaryEnvAssignmentScope::Backup* TemporaryEnvAssignmentScope::find(const std::string& name) {
    const auto it = std::find_if(backups_.begin(), backups_.end(),
                                 [&](const Backup& backup) { return backup.name == name; });
    return it == backups_.end() ? nullptr : &*it;
}

bool TemporaryEnvAssignmentScope::keep(const std::string& name,
                                       const std::optional<std::string>& value,
                                       bool make_readonly) {
    Backup* backup =
        active_ == nullptr || active_->depth_ != function_depth() ? nullptr : active_->find(name);
    if (backup == nullptr) {
        return false;
    }
    backup->kept_value = value ? *value : g_env_vars[name];
    backup->make_readonly = make_readonly;
    return true;
}

void TemporaryEnvAssignmentScope::keep_after_restore(const Backup& backup) const {
    auto& variables = shell_->get_interpreter()->get_variable_manager();
    if (variables.is_local_variable(backup.name)) {
        variables.mark_local_as_exported(backup.name);
    } else {
        mark_exported(backup.name);
    }
    (void)variables.assign_variable(backup.name, *backup.kept_value);
    if (backup.make_readonly) {
        variables.mark_readonly(backup.name);
    }
}

bool TemporaryEnvAssignmentScope::remove(const std::string& name) {
    for (TemporaryEnvAssignmentScope* scope = active_; scope != nullptr; scope = scope->outer_) {
        if (Backup* backup = scope->find(name)) {
            scope->restore(*backup);
            scope->backups_.erase(scope->backups_.begin() + (backup - scope->backups_.data()));
            return true;
        }
    }
    return false;
}

std::optional<std::string> TemporaryEnvAssignmentScope::value_for_local(const std::string& name) {
    // The prefix of a function call belongs to the scope outside the function.
    if (active_ == nullptr || active_->depth_ + 1 < function_depth() ||
        active_->find(name) == nullptr) {
        return std::nullopt;
    }
    return g_env_vars[name];
}

namespace {
std::uintptr_t g_stack_base = 0;
size_t g_stack_budget = 0;
}  // namespace

void record_stack_base(const void* base) {
    g_stack_base = reinterpret_cast<std::uintptr_t>(base);
    struct rlimit limit{};
    size_t size = 8U * 1024U * 1024U;
    if (getrlimit(RLIMIT_STACK, &limit) == 0 && limit.rlim_cur != RLIM_INFINITY &&
        limit.rlim_cur > 0) {
        size = static_cast<size_t>(limit.rlim_cur);
    }
    // the main thread rarely gets more than this, even with a larger limit.
    size = std::min<size_t>(size, 64U * 1024U * 1024U);
    g_stack_budget = size / 4 * 3;
}

bool stack_nearly_exhausted() {
    if (g_stack_base == 0) {
        return false;
    }
    // ASan can place local variables on a fake stack.
    const auto here = reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0));
    // stacks grow down on the platforms cjsh supports.
    const size_t used = here < g_stack_base ? g_stack_base - here : 0;
    return used > g_stack_budget;
}

namespace {
std::optional<int> g_exit_code;
}  // namespace

void request_exit() {
    detail::g_exit_flag = true;
}

void clear_exit_request() {
    detail::g_exit_flag = false;
    g_exit_code.reset();
}

void set_exit_code(int status) {
    g_exit_code = status;
}

std::optional<int> get_exit_code() {
    return g_exit_code;
}

void clear_exit_code() {
    g_exit_code.reset();
}

// a fatal script error ends a non-interactive shell in both dialects. request exit
// rather than terminating here so evaluation can unwind and cleanup can run.
// A subshell of an interactive shell behaves as a non-interactive shell, as POSIX requires.
int script_error_exit(int status) {
    if (status != 0 && (!config::interactive_mode || SignalHandler::is_forked_child())) {
        set_exit_code(status);
        request_exit();
    }
    return status;
}

// POSIX has no exception for an interactive shell. dash and Bash end that shell too.
int errexit_exit(int status) {
    if (status != 0 && (config::is_posix_mode() || config::is_bash_mode())) {
        set_exit_code(status);
        request_exit();
        return status;
    }
    return script_error_exit(status);
}

int parameter_error_exit() {
    int status = config::is_posix_mode() ? 2 : 1;
    if (status == 1 && !config::interactive_mode && config::execute_command &&
        !SignalHandler::is_forked_child()) {
        status = 127;
    }
    return script_error_exit(status);
}

// callers select errors that are fatal to a non-interactive POSIX shell.
int posix_error_exit(int status) {
    return config::is_posix_mode() ? script_error_exit(status) : status;
}

// The reference shells do not run the rest of the line in an interactive shell.
int posix_line_error_exit(int status) {
    if (!config::is_posix_mode()) {
        return status;
    }
    if (status != 0 && config::interactive_mode && !SignalHandler::is_forked_child() && shell &&
        shell->get_interpreter() != nullptr) {
        shell->get_interpreter()->abandon_line();
    }
    return script_error_exit(status);
}

// dash and yash end the shell with status 2. Bash continues with status 1.
int readonly_assignment_exit() {
    return config::is_posix_mode() ? posix_line_error_exit(2) : 1;
}

// replacing this shell via exec should not add a nesting level if the replacement
// is another shell. restore the previous process value if exec returns on failure.
ReplacementShellLevel::ReplacementShellLevel() {
    // only the exec environment changes; shell variables retain their current level.
    if (const char* value = getenv("SHLVL")) {
        previous = value;
        was_set = true;
        int level = 0;
        if (numeric_utils::parse_int_strict(previous, level) && level > 0) {
            (void)cjsh_env::set_process_env("SHLVL", std::to_string(level - 1).c_str(), 1);
        }
    }
}

ReplacementShellLevel::~ReplacementShellLevel() {
    if (was_set) {
        (void)cjsh_env::set_process_env("SHLVL", previous.c_str(), 1);
    } else if (unsetenv("SHLVL") == 0) {
        process_env_names().note_env_mutation();
    }
}

bool startup_active() {
    return g_startup_active;
}

void set_startup_active(bool value) {
    g_startup_active = value;
}

std::uint64_t command_sequence() {
    return g_command_sequence;
}

void increment_command_sequence() {
    ++g_command_sequence;
}

// reset invocation bookkeeping before startup. this is not a full variable-table
// reset and does not replace importing the environment into a newly created shell.
void reset_shell_state() {
    read_command_flush_buffer();
    exported_names.clear();
    detail::g_exit_flag = false;
    g_exit_code.reset();
    invalidate_special_var_cache();
    g_startup_active = true;
    g_command_sequence = 0;
}

}  // namespace cjsh_env

void remove_null_bytes(std::string& text) {
    (void)text.erase(std::remove(text.begin(), text.end(), '\0'), text.end());
}

namespace {
// Like Bash, take a file with a NUL byte in its first line as a program. After a #! line, the
// second line decides.
bool starts_like_binary(std::string_view text) {
    size_t end = text.find('\n');
    if (text.substr(0, 2) == "#!" && end != std::string_view::npos) {
        end = text.find('\n', end + 1);
    }
    return text.substr(0, end).find('\0') != std::string_view::npos;
}
}  // namespace

// execute a named script or standard input without entering the prompt loop.
// interactive -i invocations can still use this path. stdin streaming differs
// from whole-file execution because commands may consume their own input bytes.
int handle_non_interactive_mode(const std::string& script_file) {
    std::string script_content;

    if (!script_file.empty()) {
        auto read_result = cjsh_filesystem::read_file_content(script_file);
        if (!read_result.is_ok()) {
            // distinguish a missing script from one that cannot be read or is a
            // directory, using the conventional 127 and 126 invocation statuses.
            ErrorType error_type = ErrorType::FILE_NOT_FOUND;
            int exit_code = 127;

            std::error_code status_ec;
            auto status = std::filesystem::status(script_file, status_ec);
            const bool is_directory = !status_ec && std::filesystem::is_directory(status);
            const bool permission_denied =
                read_result.error().find("Permission denied") != std::string::npos;

            if (permission_denied) {
                error_type = ErrorType::PERMISSION_DENIED;
                exit_code = 126;
            } else if (is_directory ||
                       read_result.error().find("Is a directory") != std::string::npos) {
                error_type = ErrorType::RUNTIME_ERROR;
                exit_code = 126;
            }

            print_error({error_type,
                         script_file,
                         read_result.error(),
                         {"Check file path and permissions"}});
            return exit_code;
        }

        script_content = read_result.value();
        if (!config::is_posix_mode() && starts_like_binary(script_content)) {
            print_error({ErrorType::UNKNOWN_ERROR, script_file, "cannot execute binary file", {}});
            return 126;
        }
        remove_null_bytes(script_content);
    } else if (shell) {
        int status = 0;
        char buffer[4096];
        syntax::CompletenessCheck completeness;
        size_t line_offset = 0;
        size_t chunk_lines = 0;
        for (;;) {
            (void)shell->process_pending_signals();
            if (cjsh_env::exit_requested()) {
                return read_exit_code_or(status);
            }
            // Executed commands can read the next byte from standard input.
            read_command_flush_buffer();
            const bool syntax_only = shell->get_shell_option(ShellOption::Noexec);
            const ssize_t count = read(STDIN_FILENO, buffer, syntax_only ? sizeof(buffer) : 1);
            if (count < 0) {
                if (errno == EINTR || cjsh_filesystem::retry_blocking_read(STDIN_FILENO)) {
                    continue;
                }
                print_error_errno({ErrorType::RUNTIME_ERROR, "read", "standard input", {}});
                return 1;
            }
            if (count == 0) {
                break;
            }
            if (syntax_only) {
                script_content.append(buffer, static_cast<size_t>(count));
                continue;
            }
            if (buffer[0] == '\0') {
                continue;
            }
            script_content += buffer[0];
            if (buffer[0] != '\n') {
                continue;
            }
            ++chunk_lines;
            // comment-only and blank input should not replace the last command's
            // status with the success result of executing an empty block.
            // An alias can leave a command open, or close it. The expanded text decides
            // where the command ends.
            if (!shell->get_aliases().empty() &&
                (config::is_posix_mode() || shell->get_shell_option(ShellOption::ExpandAliases))) {
                completeness.reset();
                if (!completeness.complete(shell->get_parser()->expand_aliases(script_content),
                                           syntax::current_grammar_rules())) {
                    continue;
                }
            } else if (!completeness.complete(script_content, syntax::current_grammar_rules())) {
                continue;
            }
            const bool empty = completeness.empty();
            completeness.reset();
            if (empty) {
                // set -v also writes a line that has no command.
                if (shell->get_shell_option(ShellOption::Verbose)) {
                    std::cerr << script_content;
                }
                line_offset += chunk_lines;
                chunk_lines = 0;
                script_content.clear();
                continue;
            }
            status = shell->execute_commands(script_content, line_offset);
            line_offset += chunk_lines;
            chunk_lines = 0;
            if (shell_script_interpreter::detail::is_terminating_signal_exit_code(status)) {
                if (!config::interactive_mode) {
                    return read_exit_code_or(status);
                }
                shell_script_interpreter::detail::clear_shell_interrupt();
            }
            script_content.clear();
        }
        // submit a final unterminated line at EOF too. the interpreter owns any
        // syntax error for an incomplete construct left in the final buffer.
        if (!script_content.empty()) {
            status = shell->execute_commands(script_content, line_offset);
        }
        return read_exit_code_or(status);
    }

    // An explicit exit in a script file takes precedence over the last command status.
    if (!script_content.empty()) {
        int code = 1;
        if (shell) {
            auto* interpreter = shell->get_interpreter();
            std::string previous_error_source;
            if (interpreter != nullptr && !script_file.empty()) {
                previous_error_source = interpreter->get_error_source();
                interpreter->set_error_source(script_file);
                interpreter->push_call_frame("main", script_file, 0);
            }
            code = shell->execute_commands(script_content);
            if (interpreter != nullptr && !script_file.empty()) {
                interpreter->pop_call_frame();
                interpreter->set_error_source(previous_error_source);
            }
        }
        return read_exit_code_or(code);
    }

    return 0;
}

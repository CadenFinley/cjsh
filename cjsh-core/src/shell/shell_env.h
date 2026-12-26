/*
  shell_env.h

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

#ifndef CJSH_CORE_SRC_SHELL_SHELL_ENV_H
#define CJSH_CORE_SRC_SHELL_SHELL_ENV_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "variable_manager.h"

struct passwd;
class Shell;

namespace config {
enum class ExitConfirmationMode : std::uint8_t {
    Smart,
    Always,
    Never
};

extern bool login_mode;
extern bool interactive_mode;
extern bool force_interactive;
extern bool execute_command;
// The commands come from standard input: no -c option and no script operand.
extern bool commands_from_stdin;
extern std::string cmd_to_execute;
extern bool no_exec;
extern bool no_config;
extern bool no_system_paths;
extern std::string config_directory;
extern bool cache_persistence_enabled;
extern bool history_persistence_enabled;
extern bool colors_enabled;
extern bool source_enabled;
extern bool completions_enabled;
extern bool completion_learning_enabled;
extern std::optional<bool> smart_cd_override;
bool smart_cd_enabled();
extern bool extglob_enabled;
extern bool syntax_highlighting_enabled;
extern bool show_version;
extern bool show_help;
extern bool minimal_mode;
extern bool show_startup_time;
extern bool secure_mode;
extern bool show_title_line;
extern bool history_enabled;
extern bool history_expansion_enabled;
extern bool newline_after_execution;
extern bool suppress_sh_warning;
extern bool status_line_enabled;
extern bool status_reporting_enabled;
extern bool script_extension_interpreter_enabled;
extern bool error_suggestions_enabled;
extern bool prompt_vars_enabled;
extern long idle_timeout_seconds;
extern long prompt_refresh_seconds;
extern ExitConfirmationMode exit_confirmation_mode;
}  // namespace config

namespace cjsh_env {

void setup_environment_variables(const char* argv0 = nullptr);
void setup_path_variables(const std::string& paths_file = "/etc/paths",
                          const std::string& paths_directory = "/etc/paths.d");

std::string get_shell_variable_value(const std::string& name);
std::string get_shell_variable_value(const char* name);
bool shell_variable_is_set(const std::string& name);
bool shell_variable_is_set(const char* name);
bool set_shell_variable_value(const std::string& name, const std::string& value);
bool unset_shell_variable_value(const std::string& name);
bool set_shell_or_local_variable_value(Shell* shell, const std::string& name,
                                       const std::string& value);
bool unset_shell_or_local_variable_value(Shell* shell, const std::string& name);

std::string pre_execution_prompt();
bool update_terminal_dimensions();
void sync_env_vars_from_system(Shell& shell);
std::unordered_map<std::string, std::string>& env_vars();
void mirror_set_to_process_env(const std::string& name, const std::string& value);
// Call this instead of setenv: it records the name for process_env_may_have.
int set_process_env(const char* name, const char* value, int overwrite);
// False when NAME was never in the process environment, so getenv(NAME) is null.
// True means only that getenv may find it.
bool process_env_may_have(const std::string& name);
void mirror_unset_from_process_env(const std::string& name);
void mark_exported(const std::string& name);
void forget_exported(const std::string& name);  // Leaves the environment unchanged.
void unmark_exported(const std::string& name);
bool is_marked_exported(const std::string& name);
std::vector<std::string> exported_variable_names();
std::string quote_shell_value(const std::string& value);
// The value formats that bash prints. Each one gives $'...' text when the value
// has a character that is not printable.
bool value_needs_ansi_quote(std::string_view value);
std::string quote_ansi_value(std::string_view value);
// "..." text, as in the declare -p output.
std::string quote_declared_value(std::string_view value);
// The bare value when no character is special, or '...' text, as in the set output.
std::string quote_reusable_value(std::string_view value);
// The (...) text of an array, as in the declare -p and set output. Bash writes a
// space after each element of an associative array.
std::string format_array_assignment(const std::vector<std::pair<std::string, std::string>>& entries,
                                    bool associative);
// '...' text, as in the ${name@Q} result.
std::string quote_single_value(std::string_view value);
// One word of the xtrace output.
std::string quote_trace_value(std::string_view value);
// A backslash before each special character, as in the printf %q result.
std::string quote_backslash_value(std::string_view value);

namespace detail {
extern bool g_exit_flag;
extern std::uint64_t g_special_var_epoch;
}  // namespace detail

inline bool exit_requested() {
    return detail::g_exit_flag;
}

inline std::uint64_t special_var_epoch() {
    return detail::g_special_var_epoch;
}

inline void invalidate_special_var_cache() {
    ++detail::g_special_var_epoch;
}

void set_underscore_variable(std::string_view value);

// Record the main thread's stack position. Call it once, at the start of main.
void record_stack_base(const void* base);
// True when nested functions, eval, or source have used most of the main stack.
// Other shells crash with a stack overflow here. cjsh stops the command instead.
bool stack_nearly_exhausted();
void request_exit();
void clear_exit_request();
void set_exit_code(int status);
std::optional<int> get_exit_code();
void clear_exit_code();
// A fatal script error terminates a noninteractive shell in both dialects.
int script_error_exit(int status);
// An errexit failure ends the shell. The cjsh dialect keeps an interactive shell.
int errexit_exit(int status);
int parameter_error_exit();
// POSIX shell errors terminate a noninteractive execution environment, independent of -e.
int posix_error_exit(int status);
// An assignment or expansion error. An interactive POSIX shell skips the rest of the line.
int posix_line_error_exit(int status);
// The status after an assignment to a readonly variable. The error ends a POSIX shell.
int readonly_assignment_exit();

bool startup_active();
void set_startup_active(bool value);

std::uint64_t command_sequence();
void increment_command_sequence();

void reset_shell_state();

struct PreparedCommand {
    std::vector<std::string> args;
    std::vector<std::pair<std::string, std::string>> assignments;
    std::optional<bool> is_builtin;
    bool tail_exec = false;
    // `command -p`: search the default path of the system for the command.
    bool default_path = false;
    // The caller wrote the xtrace line. The `command` builtin sets this for the command it runs.
    bool traced = false;
    // The command as the user gave it, for the jobs list. Empty when the caller has only words.
    std::string job_text;

    void set_args(std::vector<std::string> words, size_t assignment_count);
    const std::vector<std::string>& original_args() const {
        return prefixed_args.empty() ? args : prefixed_args;
    }

   private:
    std::vector<std::string> prefixed_args;
};

PreparedCommand prepare_command(std::vector<std::string> args);

// Apply the effect of a new value of NAME, or of its removal: a locale or GLOBIGNORE.
void variable_changed(std::string_view name);
bool variable_has_effect(std::string_view name);
// The value of GLOBIGNORE that the shell assigned. Like Bash, a value from the environment has no
// effect.
const std::string& active_globignore();

class TemporaryEnvAssignmentScope {
   public:
    TemporaryEnvAssignmentScope(Shell* shell,
                                const std::vector<std::pair<std::string, std::string>>& assignments,
                                bool persist = false, bool mirror_process_env = true);
    ~TemporaryEnvAssignmentScope();
    TemporaryEnvAssignmentScope(const TemporaryEnvAssignmentScope&) = delete;
    TemporaryEnvAssignmentScope& operator=(const TemporaryEnvAssignmentScope&) = delete;
    // Keep the assignment of NAME after the builtin, as V=1 export V does. VALUE replaces the
    // assigned value. Return false if the prefix of the active builtin has no such name.
    static bool keep(const std::string& name, const std::optional<std::string>& value,
                     bool make_readonly);
    // The value that a new local variable gets from the prefix of the function call or builtin.
    static std::optional<std::string> value_for_local(const std::string& name);
    // Remove the innermost prefix assignment of NAME, which shows the previous variable again.
    static bool remove(const std::string& name);

   private:
    struct Backup {
        std::string name;
        std::optional<std::string> process_value;
        std::optional<std::string> shell_value;
        std::vector<VariableManager::HidingBinding> hiding;
        std::optional<std::string> kept_value;
        bool make_readonly = false;
    };
    Backup* find(const std::string& name);
    void restore(Backup& backup);
    void keep_after_restore(const Backup& backup) const;
    static size_t function_depth();

    Shell* shell_;
    bool mirror_process_env_ = true;
    std::vector<Backup> backups_;
    size_t depth_ = 0;
    size_t saved_exports_ = 0;
    TemporaryEnvAssignmentScope* outer_ = nullptr;
    static TemporaryEnvAssignmentScope* active_;
};

bool is_valid_env_name(const std::string& name);
std::string get_ifs_delimiters();
std::string_view get_ifs_delimiters_view(std::string& storage);
size_t collect_env_assignments(const std::vector<std::string>& args,
                               std::vector<std::pair<std::string, std::string>>& env_assignments);
void apply_env_assignments(const std::vector<std::pair<std::string, std::string>>& env_assignments);
// Report the readonly names in a prefix and remove them. True when execution can continue:
// Bash runs a command without the assignment, and dash and zsh stop it.
bool remove_readonly_assignments(std::vector<std::pair<std::string, std::string>>& env_assignments,
                                 bool has_command);
std::vector<std::string> parse_shell_command(const std::string& command);
std::vector<char*> build_exec_argv(const std::vector<std::string>& args);

class ReplacementShellLevel {
   public:
    ReplacementShellLevel();
    ~ReplacementShellLevel();
    ReplacementShellLevel(const ReplacementShellLevel&) = delete;
    ReplacementShellLevel& operator=(const ReplacementShellLevel&) = delete;

   private:
    std::string previous;
    bool was_set = false;
};

}  // namespace cjsh_env

// Bash and dash ignore a NUL byte in the text of a script.
void remove_null_bytes(std::string& text);

int handle_non_interactive_mode(const std::string& script_file);

#endif  // CJSH_CORE_SRC_SHELL_SHELL_ENV_H

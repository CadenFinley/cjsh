/*
  builtin.cpp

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

#include "builtin.h"

#include "builtin_help.h"

#include <sys/stat.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "alias_abbr_commands.h"
#include "approot_command.h"
#include "bash_compat_commands.h"
#include "bash_readline_commands.h"
#include "boolean_commands.h"
#include "cd_command.h"
#include "cjsh_filesystem.h"
#include "cjshopt_command.h"
#include "command_command.h"
#include "coproc_command.h"
#include "declare_command.h"
#include "directory_stack_commands.h"
#include "echo_command.h"
#include "error_out.h"
#include "eval_command.h"
#include "exec_command.h"
#include "exec_internal.h"
#include "exit_command.h"
#include "export_command.h"
#include "fc_command.h"
#include "firstboot_command.h"
#include "generate_completions_command.h"
#include "getopts_command.h"
#include "hash_command.h"
#include "help_command.h"
#include "history_command.h"
#include "hook_command.h"
#include "job_control_commands.h"
#include "local_command.h"
#include "loop_control_commands.h"
#include "printf_command.h"
#include "pwd_command.h"
#include "read_command.h"
#include "readonly_command.h"
#include "restart_command.h"
#include "runtime_commands.h"
#include "set_command.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "shopt_command.h"
#include "source_command.h"
#include "suggestion_utils.h"
#include "test_command.h"
#include "times_command.h"
#include "trap_command.h"
#include "type_which_command.h"
#include "ulimit_command.h"
#include "umask_command.h"
#include "version_command.h"
#include "widget_command.h"

namespace {

// Builtins run only on the main thread, so plain statics avoid thread_local overhead.
std::string regular_builtin;
bool executing_special_builtin = false;
// The number of special builtins that the command builtin runs now.
int command_prefix_depth = 0;

struct CommandPrefixScope {
    bool active;
    explicit CommandPrefixScope(bool value) : active(value) {
        command_prefix_depth += active ? 1 : 0;
    }
    ~CommandPrefixScope() {
        command_prefix_depth -= active ? 1 : 0;
    }
};

struct SpecialBuiltinScope {
    bool previous;
    explicit SpecialBuiltinScope(bool value) : previous(executing_special_builtin) {
        executing_special_builtin = value;
    }
    ~SpecialBuiltinScope() {
        executing_special_builtin = previous;
    }
};

constexpr std::uint8_t kFlagNone = 0;
constexpr std::uint8_t kFlagPosixSpecial = 1U << 0U;
constexpr std::uint8_t kFlagPosixRestricted = 1U << 1U;
constexpr std::uint8_t kFlagFirstBoot = 1U << 2U;
constexpr std::uint8_t kFlagCjshopt = 1U << 3U;
constexpr std::uint8_t kFlagNoSpecialAbort = 1U << 4U;
constexpr std::uint8_t kFlagPosixCustomReject = 1U << 5U;

bool is_posix_hidden_builtin(std::uint8_t flags) {
    return (flags & (kFlagPosixRestricted | kFlagPosixCustomReject)) != 0;
}

using BuiltinHandler = int (*)(Built_ins&, const std::vector<std::string>&);

struct BuiltinEntry {
    std::string_view name;
    BuiltinHandler handler;
    std::uint8_t flags;
};

bool is_posix_restricted_builtin(const std::string& name) {
    // Every name below starts with one of these characters.
    if (name.empty() ||
        std::string_view("abpduhvrwjgfcsq[elm").find(name.front()) == std::string_view::npos) {
        return false;
    }
    return name == "abbr" || name == "abbreviate" || name == "approot" || name == "pushd" ||
           name == "popd" || name == "dirs" || name == "unabbr" || name == "unabbreviate" ||
           name == "help" || name == "version" || name == "history" || name == "restart" ||
           name == "which" || name == "jobname" || name == "disown" ||
           name == "generate-completions" || name == "firstboot" || name == "hook" ||
           name == "cjsh-widget" || name == "shopt" || name == "builtin" || name == "quit" ||
           name == "bye" || name == "suspend" || name == "[[" || name == "bind" ||
           name == "caller" || name == "compgen" || name == "complete" || name == "compopt" ||
           name == "enable" || name == "let" || name == "logout" || name == "mapfile" ||
           name == "readarray";
}

int reject_posix_restricted_builtin(const std::string& name) {
    print_error({ErrorType::INVALID_ARGUMENT,
                 name,
                 "'" + name + "' is not available in POSIX mode",
                 {"Run without --posix to use cjsh-specific builtins"}});
    return 1;
}

const BuiltinEntry* find_builtin_entry(std::string_view name);

}  // namespace

struct BuiltinDispatch {
    static Shell* owner_shell(Built_ins& self) {
        return self.shell;
    }

    static int invoke_cd(Built_ins& self, const std::vector<std::string>& args) {
        return ::cd_command(args, self.current_directory, self.previous_directory, self.shell);
    }

    static int invoke_approot(Built_ins& self, const std::vector<std::string>& args) {
        return ::approot_command(args, self.current_directory, self.previous_directory, self.shell);
    }

    static int invoke_pushd(Built_ins& self, const std::vector<std::string>& args) {
        return ::pushd_command(args, self.current_directory, self.previous_directory, self.shell);
    }

    static int invoke_popd(Built_ins& self, const std::vector<std::string>& args) {
        return ::popd_command(args, self.current_directory, self.previous_directory, self.shell);
    }

    static int invoke_dirs(Built_ins& self, const std::vector<std::string>& args) {
        return ::dirs_command(args, self.current_directory, self.shell);
    }

    static int invoke_builtin(Built_ins& self, const std::vector<std::string>& args) {
        if (builtin_handle_help(
                args, {"Usage: builtin COMMAND [ARGS...]",
                       "Invoke a builtin command bypassing functions and PATH lookup."})) {
            return 0;
        }
        size_t cmd_index = 1;
        if (cmd_index < args.size() && args[cmd_index] == "--") {
            ++cmd_index;
        } else if (cmd_index < args.size() && args[cmd_index].size() > 1 &&
                   args[cmd_index][0] == '-') {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "builtin",
                         "invalid option: " + args[cmd_index],
                         {"Usage: builtin COMMAND [ARGS...]"}});
            return 2;
        }
        if (cmd_index >= args.size()) {
            if (config::is_bash_mode()) {
                return 0;
            }
            ErrorInfo error = {ErrorType::INVALID_ARGUMENT,
                               "builtin",
                               "missing command operand",
                               {"Usage: builtin COMMAND [ARGS...]"}};
            print_error(error);
            return 2;
        }

        const std::string& target_command = args[cmd_index];
        if (config::is_posix_mode() && is_posix_restricted_builtin(target_command)) {
            return reject_posix_restricted_builtin(target_command);
        }

        const BuiltinEntry* entry = find_builtin_entry(target_command);
        if (entry == nullptr || self.is_builtin_disabled(target_command)) {
            ErrorInfo error = {ErrorType::INVALID_ARGUMENT,
                               "builtin",
                               "'" + target_command + "' is not a builtin command",
                               {"Use 'help' to list available builtins"}};
            print_error(error);
            return 1;
        }

        std::vector<std::string> forwarded_args(
            args.begin() + static_cast<std::ptrdiff_t>(cmd_index), args.end());
        return entry->handler(self, forwarded_args);
    }
};

namespace {

int invoke_colon_builtin(Built_ins&, const std::vector<std::string>&) {
    return 0;
}

int invoke_true_builtin(Built_ins&, const std::vector<std::string>&) {
    return ::true_command();
}

int invoke_false_builtin(Built_ins&, const std::vector<std::string>&) {
    return ::false_command();
}

int invoke_help_builtin(Built_ins& self, const std::vector<std::string>& args) {
    return ::help_command(args, &self);
}

// Sorted lexicographically by name so all entries sharing a first byte are contiguous.
constexpr std::array<BuiltinEntry, 78> kBuiltins = {{
    {".", [](Built_ins&, const std::vector<std::string>& a) { return ::source_command(a); },
     kFlagPosixSpecial | kFlagNoSpecialAbort},
    {":", &invoke_colon_builtin, kFlagPosixSpecial},
    {"[", [](Built_ins&, const std::vector<std::string>& a) { return ::test_command(a); },
     kFlagNone},
    {"abbr",
     [](Built_ins& s, const std::vector<std::string>& a) {
         return ::abbr_command(a, BuiltinDispatch::owner_shell(s));
     },
     kFlagPosixRestricted},
    {"abbreviate",
     [](Built_ins& s, const std::vector<std::string>& a) {
         return ::abbr_command(a, BuiltinDispatch::owner_shell(s));
     },
     kFlagPosixRestricted},
    {"alias",
     [](Built_ins& s, const std::vector<std::string>& a) {
         return ::alias_command(a, BuiltinDispatch::owner_shell(s));
     },
     kFlagNone},
    {"approot", &BuiltinDispatch::invoke_approot, kFlagPosixRestricted},
    {"bg", [](Built_ins&, const std::vector<std::string>& a) { return ::bg_command(a); },
     kFlagNone},
    {"bind",
     [](Built_ins& s, const std::vector<std::string>& a) {
         return ::bind_command(a, BuiltinDispatch::owner_shell(s));
     },
     kFlagPosixRestricted},
    {"break", [](Built_ins&, const std::vector<std::string>& a) { return ::break_command(a); },
     kFlagPosixSpecial | kFlagNoSpecialAbort},
    {"builtin", &BuiltinDispatch::invoke_builtin, kFlagPosixRestricted},
    {"bye", [](Built_ins&, const std::vector<std::string>& a) { return ::exit_command(a); },
     kFlagPosixRestricted},
    {"caller",
     [](Built_ins& s, const std::vector<std::string>& a) {
         return ::caller_command(a, BuiltinDispatch::owner_shell(s));
     },
     kFlagPosixRestricted},
    {"cd", &BuiltinDispatch::invoke_cd, kFlagNone},
    {"cjsh-widget",
     [](Built_ins&, const std::vector<std::string>& a) { return ::widget_builtin(a); },
     kFlagPosixRestricted},
    {"cjshopt", [](Built_ins&, const std::vector<std::string>& a) { return ::cjshopt_command(a); },
     kFlagCjshopt},
    {"command",
     [](Built_ins& s, const std::vector<std::string>& a) {
         return ::command_command(a, BuiltinDispatch::owner_shell(s));
     },
     kFlagNone},
    {"compgen",
     [](Built_ins& s, const std::vector<std::string>& a) {
         return ::compgen_command(a, BuiltinDispatch::owner_shell(s));
     },
     kFlagPosixRestricted},
    {"complete",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::complete_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixRestricted},
    {"compopt",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::compopt_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixRestricted},
    {"continue",
     [](Built_ins&, const std::vector<std::string>& a) { return ::continue_command(a); },
     kFlagPosixSpecial | kFlagNoSpecialAbort},
    {"coproc",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::coproc_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixCustomReject},
    {"declare",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::declare_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixCustomReject},
    {"dirs", &BuiltinDispatch::invoke_dirs, kFlagPosixRestricted},
    {"disown", [](Built_ins&, const std::vector<std::string>& a) { return ::disown_command(a); },
     kFlagPosixRestricted},
    {"echo", [](Built_ins&, const std::vector<std::string>& a) { return ::echo_command(a); },
     kFlagNone},
    {"enable",
     [](Built_ins& s, const std::vector<std::string>& a) { return ::enable_command(a, &s); },
     kFlagPosixRestricted},
    {"eval",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::eval_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixSpecial | kFlagNoSpecialAbort},
    {"exec", [](Built_ins&, const std::vector<std::string>& a) { return ::exec_command(a); },
     kFlagPosixSpecial},
    {"exit", [](Built_ins&, const std::vector<std::string>& a) { return ::exit_command(a); },
     kFlagPosixSpecial},
    {"export",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::export_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixSpecial},
    {"false", &invoke_false_builtin, kFlagNone},
    {"fc",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::fc_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagNone},
    {"fg", [](Built_ins&, const std::vector<std::string>& a) { return ::fg_command(a); },
     kFlagNone},
    {"firstboot",
     [](Built_ins&, const std::vector<std::string>& a) { return ::firstboot_command(a); },
     kFlagPosixRestricted | kFlagFirstBoot},
    {"generate-completions",
     [](Built_ins& s,
        const std::vector<std::string>&
            a) { return ::generate_completions_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixRestricted},
    {"getopts",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::getopts_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagNone},
    {"hash", [](Built_ins&, const std::vector<std::string>& a) { return ::hash_command(a); },
     kFlagNone},
    {"help", &invoke_help_builtin, kFlagPosixRestricted},
    {"history", [](Built_ins&, const std::vector<std::string>& a) { return ::history_command(a); },
     kFlagPosixRestricted},
    {"hook",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::hook_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixRestricted},
    {"jobname", [](Built_ins&, const std::vector<std::string>& a) { return ::jobname_command(a); },
     kFlagPosixRestricted},
    {"jobs", [](Built_ins&, const std::vector<std::string>& a) { return ::jobs_command(a); },
     kFlagNone},
    {"kill", [](Built_ins&, const std::vector<std::string>& a) { return ::kill_command(a); },
     kFlagNone},
    {"let",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::let_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixRestricted},
    {"local",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::local_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixCustomReject},
    {"logout", [](Built_ins&, const std::vector<std::string>& a) { return ::logout_command(a); },
     kFlagPosixRestricted},
    {"mapfile",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::mapfile_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixRestricted},
    {"popd", &BuiltinDispatch::invoke_popd, kFlagPosixRestricted},
    {"printf", [](Built_ins&, const std::vector<std::string>& a) { return ::printf_command(a); },
     kFlagNone},
    {"pushd", &BuiltinDispatch::invoke_pushd, kFlagPosixRestricted},
    {"pwd", [](Built_ins&, const std::vector<std::string>& a) { return ::pwd_command(a); },
     kFlagNone},
    {"quit", [](Built_ins&, const std::vector<std::string>& a) { return ::exit_command(a); },
     kFlagPosixRestricted},
    {"read",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::read_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagNone},
    {"readarray",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::mapfile_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixRestricted},
    {"readonly",
     [](Built_ins&, const std::vector<std::string>& a) { return ::readonly_command(a); },
     kFlagPosixSpecial},
    {"restart", [](Built_ins&, const std::vector<std::string>& a) { return ::restart_command(a); },
     kFlagPosixRestricted},
    {"return", [](Built_ins&, const std::vector<std::string>& a) { return ::return_command(a); },
     kFlagPosixSpecial | kFlagNoSpecialAbort},
    {"set",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::set_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixSpecial},
    {"shift",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::shift_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixSpecial},
    {"shopt",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::shopt_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixRestricted},
    {"source", [](Built_ins&, const std::vector<std::string>& a) { return ::source_command(a); },
     kFlagPosixCustomReject},
    {"suspend", [](Built_ins&, const std::vector<std::string>& a) { return ::suspend_command(a); },
     kFlagPosixRestricted},
    {"test", [](Built_ins&, const std::vector<std::string>& a) { return ::test_command(a); },
     kFlagNone},
    {"times", [](Built_ins&, const std::vector<std::string>& a) { return ::times_command(a); },
     kFlagPosixSpecial},
    {"trap", [](Built_ins&, const std::vector<std::string>& a) { return ::trap_command(a); },
     kFlagPosixSpecial | kFlagNoSpecialAbort},
    {"true", &invoke_true_builtin, kFlagNone},
    {"type",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::type_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagNone},
    {"typeset",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::declare_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixCustomReject},
    {"ulimit", [](Built_ins&, const std::vector<std::string>& a) { return ::ulimit_command(a); },
     kFlagNone},
    {"umask", [](Built_ins&, const std::vector<std::string>& a) { return ::umask_command(a); },
     kFlagNone},
    {"unabbr",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::unabbr_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixRestricted},
    {"unabbreviate",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::unabbr_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixRestricted},
    {"unalias",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::unalias_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagNone},
    {"unset",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::unset_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixSpecial},
    {"version", [](Built_ins&, const std::vector<std::string>& a) { return ::version_command(a); },
     kFlagPosixRestricted},
    {"wait", [](Built_ins&, const std::vector<std::string>& a) { return ::wait_command(a); },
     kFlagNone},
    {"which",
     [](Built_ins& s, const std::vector<std::string>&
                          a) { return ::which_command(a, BuiltinDispatch::owner_shell(s)); },
     kFlagPosixRestricted},
}};

constexpr bool builtins_are_sorted() {
    for (size_t i = 1; i < kBuiltins.size(); ++i) {
        if (kBuiltins[i - 1].name >= kBuiltins[i].name) {
            return false;
        }
    }
    return true;
}
static_assert(builtins_are_sorted(), "kBuiltins must stay sorted by name");

struct FirstCharRange {
    std::uint8_t begin = 0;
    std::uint8_t end = 0;
};

constexpr auto kBuiltinRanges = [] {
    std::array<FirstCharRange, 128> ranges{};
    for (size_t i = 0; i < kBuiltins.size(); ++i) {
        const auto ch = static_cast<unsigned char>(kBuiltins[i].name[0]);
        if (ranges[ch].end == 0) {
            ranges[ch].begin = static_cast<std::uint8_t>(i);
        }
        ranges[ch].end = static_cast<std::uint8_t>(i + 1);
    }
    return ranges;
}();

const BuiltinEntry* find_builtin_entry(std::string_view name) {
    if (name.empty()) {
        return nullptr;
    }
    const auto first = static_cast<unsigned char>(name[0]);
    if (first >= kBuiltinRanges.size()) {
        return nullptr;
    }
    const FirstCharRange range = kBuiltinRanges[first];
    for (size_t i = range.begin; i < range.end; ++i) {
        if (kBuiltins[i].name == name) {
            if ((kBuiltins[i].flags & kFlagFirstBoot) != 0 && !cjsh_filesystem::is_first_boot()) {
                return nullptr;
            }
            return &kBuiltins[i];
        }
    }
    return nullptr;
}

}  // namespace

RegularBuiltinScope::RegularBuiltinScope(std::string name) : previous(std::move(regular_builtin)) {
    regular_builtin = std::move(name);
}

RegularBuiltinScope::~RegularBuiltinScope() {
    regular_builtin = std::move(previous);
}

int posix_special_builtin_error(int status) {
    return executing_special_builtin ? cjsh_env::posix_error_exit(status) : status;
}

int posix_eval_syntax_error(int status) {
    return command_prefix_depth == 0 ? posix_special_builtin_error(status) : status;
}

bool is_posix_special_builtin(const std::string& name) {
    const BuiltinEntry* entry = find_builtin_entry(name);
    return entry != nullptr && (entry->flags & kFlagPosixSpecial) != 0;
}

Built_ins::Built_ins() : shell(nullptr) {
}

Built_ins::~Built_ins() = default;

void Built_ins::set_shell(Shell* shell) {
    this->shell = shell;
}

std::string Built_ins::get_current_directory() const {
    return current_directory;
}

std::string Built_ins::get_previous_directory() const {
    return previous_directory;
}

void Built_ins::set_current_directory() {
    std::string physical_directory = cjsh_filesystem::safe_current_directory();
    current_directory = physical_directory;

    if (!cjsh_env::shell_variable_is_set("PWD")) {
        return;
    }

    std::string logical_directory = cjsh_env::get_shell_variable_value("PWD");
    if (logical_directory.empty() || logical_directory[0] != '/') {
        return;
    }

    struct stat logical_stat{};
    struct stat physical_stat{};
    if (stat(logical_directory.c_str(), &logical_stat) != 0 ||
        stat(physical_directory.c_str(), &physical_stat) != 0) {
        return;
    }

    if (logical_stat.st_dev == physical_stat.st_dev &&
        logical_stat.st_ino == physical_stat.st_ino) {
        current_directory = logical_directory;
    }
}

std::vector<std::string> Built_ins::get_builtin_commands() const {
    const bool first_boot = cjsh_filesystem::is_first_boot();
    const bool posix_mode = config::is_posix_mode();
    std::vector<std::string> names;
    names.reserve(kBuiltins.size());
    for (const auto& entry : kBuiltins) {
        if ((entry.flags & kFlagFirstBoot) != 0 && !first_boot) {
            continue;
        }
        if (posix_mode && is_posix_hidden_builtin(entry.flags)) {
            continue;
        }
        if (disabled_builtins.count(std::string(entry.name)) != 0) {
            continue;
        }
        names.emplace_back(entry.name);
    }
    return names;
}

bool Built_ins::has_builtin_entry(const std::string& cmd) const {
    const BuiltinEntry* entry = find_builtin_entry(cmd);
    if (entry == nullptr) {
        return false;
    }
    if (config::is_posix_mode() && is_posix_hidden_builtin(entry->flags)) {
        return false;
    }
    return true;
}

void Built_ins::disable_builtin(const std::string& cmd) {
    (void)disabled_builtins.insert(cmd);
}

void Built_ins::enable_builtin(const std::string& cmd) {
    (void)disabled_builtins.erase(cmd);
}

bool Built_ins::is_builtin_disabled(const std::string& cmd) const {
    return !disabled_builtins.empty() && disabled_builtins.count(cmd) != 0;
}

std::vector<std::pair<std::string, bool>> Built_ins::list_builtins_with_status(
    bool special_only) const {
    const bool first_boot = cjsh_filesystem::is_first_boot();
    const bool posix_mode = config::is_posix_mode();
    std::vector<std::pair<std::string, bool>> result;
    result.reserve(kBuiltins.size());
    for (const auto& entry : kBuiltins) {
        if ((entry.flags & kFlagFirstBoot) != 0 && !first_boot) {
            continue;
        }
        if (posix_mode && is_posix_hidden_builtin(entry.flags)) {
            continue;
        }
        if (special_only && (entry.flags & kFlagPosixSpecial) == 0) {
            continue;
        }
        const std::string name(entry.name);
        const bool enabled = disabled_builtins.count(name) == 0;
        result.emplace_back(name, enabled);
    }
    return result;
}

std::optional<int> Built_ins::try_builtin_command(const std::vector<std::string>& args) {
    if (args.empty()) {
        return std::nullopt;
    }

    if (is_builtin_disabled(args[0])) {
        return std::nullopt;
    }

    const BuiltinEntry* entry = find_builtin_entry(args[0]);
    if (entry != nullptr) {
        if (config::is_posix_mode()) {
            if (is_posix_hidden_builtin(entry->flags)) {
                if (!cjsh_filesystem::find_executable_in_path(args[0]).empty()) {
                    return std::nullopt;
                }
                if ((entry->flags & kFlagPosixRestricted) != 0) {
                    return reject_posix_restricted_builtin(args[0]);
                }
            } else if ((entry->flags & kFlagCjshopt) != 0 &&
                       (args.size() < 2 || args[1] != "dialect")) {
                return reject_posix_restricted_builtin(args[0]);
            }
        }
        const bool special = (entry->flags & kFlagPosixSpecial) != 0 && regular_builtin != args[0];
        // Consume the override so eval and dot do not suppress nested errors.
        std::optional<RegularBuiltinScope> nested_scope;
        if (!regular_builtin.empty()) {
            nested_scope.emplace(std::string{});
        }
        SpecialBuiltinScope special_scope(special);
        const CommandPrefixScope prefix_scope((entry->flags & kFlagPosixSpecial) != 0 && !special);
        const int status = entry->handler(*this, args);
        // eval and dot return ordinary command statuses as well as their own
        // errors. Their errors are marked at the point of detection.
        // trap reports a bad condition and continues, as dash, bash, and yash do.
        if (special && status > 0 && (entry->flags & kFlagNoSpecialAbort) == 0) {
            (void)cjsh_env::posix_error_exit(status);
        }
        return status;
    }
    return std::nullopt;
}

static int report_missing_builtin(const std::vector<std::string>& args) {
    if (args.empty()) {
        return 1;
    }
    print_error({ErrorType::COMMAND_NOT_FOUND, args[0], "",
                 suggestion_utils::generate_command_suggestions_if_enabled(args[0])});
    return 127;
}

int Built_ins::builtin_command(const std::vector<std::string>& args) {
    const auto status = try_builtin_command(args);
    return status ? *status : report_missing_builtin(args);
}

int Built_ins::is_builtin_command(const std::string& cmd) const {
    if (is_builtin_disabled(cmd)) {
        return 0;
    }
    const BuiltinEntry* entry = find_builtin_entry(cmd);
    if (entry == nullptr) {
        return 0;
    }
    if (config::is_posix_mode() && is_posix_hidden_builtin(entry->flags)) {
        return 0;
    }
    return 1;
}

std::optional<int> Built_ins::try_builtin_or_runtime_command(const std::vector<std::string>& args) {
    const auto status = !args.empty() && runtime_commands::is_runtime_command_name(args[0])
                            ? runtime_commands::execute_runtime_command(args, shell)
                            : try_builtin_command(args);
    // A later exec, fork, or signal must not lose, repeat, or reorder this output.
    return status ? exec_internal::flush_command_output(args[0], *status) : status;
}

int Built_ins::builtin_or_runtime_command(const std::vector<std::string>& args) {
    const auto status = try_builtin_or_runtime_command(args);
    return status ? *status : report_missing_builtin(args);
}

int Built_ins::is_builtin_or_runtime_command(const std::string& cmd) const {
    if (is_builtin_command(cmd) != 0) {
        return 1;
    }

    return runtime_commands::is_runtime_command_name(cmd) ? 1 : 0;
}

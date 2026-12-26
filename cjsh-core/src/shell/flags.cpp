/*
  flags.cpp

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

#include "flags.h"

#include <getopt.h>  // IWYU pragma: keep
#include <unistd.h>
#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "agent_mode.h"
#include "error_out.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "usage.h"

// translate the invocation into startup configuration before a Shell exists.
// return deferred shell options, display requests, and script arguments to cjsh.cpp;
// keep the original invocation separate from the positional parameters scripts can change.
namespace flags {

std::vector<std::string>& startup_args() {
    static std::vector<std::string> args;
    return args;
}

namespace {

constexpr int kOptNoCompletionLearning = 256;
constexpr int kOptNoSmartCd = 257;
constexpr int kOptNoScriptExtensionInterpreter = 258;
constexpr int kOptNoExec = 259;
constexpr int kOptPosix = 260;
constexpr int kOptNoErrorSuggestions = 261;
constexpr int kOptNoPromptVars = 262;
constexpr int kOptNoHistory = 263;
constexpr int kOptNoAgent = 264;
constexpr int kOptNoConfig = 265;
constexpr int kOptConfigDir = 266;
constexpr int kOptNoSystemPaths = 267;
constexpr int kOptDialect = 269;
constexpr int kOptVersion = 270;
constexpr int kOptHelp = 271;
constexpr int kOptNoColors = 272;
constexpr int kOptNoCompletions = 273;
constexpr int kOptMinimal = 274;
constexpr int kOptSecure = 275;
constexpr int kOptNoHistoryExpansion = 276;
constexpr int kOptScriptExtensionInterpreter = 277;
// $1 onward live here; $0 is managed through the shell variable environment.
// shift advances positional_offset instead of erasing, so a shift loop stays linear.
// positional_parameters[positional_offset] is $1.
std::vector<std::string> positional_parameters;
std::size_t positional_offset = 0;
bool positional_assigned = false;
// retain the launcher's leading-dash identity separately from mutable login mode.
bool login_shell_invocation = false;
bool sh_invocation = false;

// Use the invocation name so symlinks and login names select the same dialect.
std::string_view invocation_name(const char* arg0) {
    if (arg0 == nullptr) {
        return {};
    }

    std::string_view shell_name(arg0);
    const std::size_t slash_pos = shell_name.find_last_of('/');
    if (slash_pos != std::string_view::npos) {
        shell_name.remove_prefix(slash_pos + 1);
    }
    if (!shell_name.empty() && shell_name.front() == '-') {
        shell_name.remove_prefix(1);
    }

    return shell_name;
}

void detect_login_mode(char* argv[]) {
    // a leading dash in argv[0] marks a login invocation even without an explicit -l.
    login_shell_invocation = (argv != nullptr) && (argv[0] != nullptr) && argv[0][0] == '-';
    if (login_shell_invocation) {
        config::login_mode = true;
    }
}

void apply_minimal_mode() {
    // minimal mode reduces native interactive features as a group. it is not the
    // secure-mode policy and does not disable every startup or persistence path.
    config::minimal_mode = true;
    config::colors_enabled = false;
    config::source_enabled = false;
    config::completions_enabled = false;
    config::completion_learning_enabled = false;
    config::smart_cd_override = false;
    config::syntax_highlighting_enabled = false;
    config::show_startup_time = false;
    config::show_title_line = false;
    config::history_expansion_enabled = false;
    config::status_line_enabled = false;
    config::error_suggestions_enabled = false;
    config::prompt_vars_enabled = false;
}

}  // namespace

bool is_login_shell_invocation() {
    return login_shell_invocation;
}

// the interactive startup caller decides when this warning is appropriate;
// parsing an sh invocation alone must not print it for ordinary scripts.
void warn_if_invoked_via_sh() {
    if (sh_invocation && !config::suppress_sh_warning) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     ErrorSeverity::WARNING,
                     "sh",
                     "cjsh was invoked as sh, but it is not 100% POSIX compliant in its "
                     "interactive behaviors",
                     {"Pass --no-sh-warning to hide this warning"}});
    }
}

void save_startup_arguments(int argc, char* argv[]) {
    // copy argv while it is available so restart helpers retain the invocation
    // identity even after set or shift changes positional parameters.
    auto& args = startup_args();
    args.clear();
    for (int i = 0; i < argc; i++) {
        (void)args.emplace_back(argv[i]);
    }
}

// update process-wide startup settings as flags are encountered, but retain shell
// option changes in order for application after construction. parse errors return
// a status to cjsh.cpp without constructing subsystems or sourcing user files.
ParseResult parse_arguments(int argc, char* argv[]) {
    ParseResult result;

    detect_login_mode(argv);

    const auto invocation = invocation_name(argc > 0 ? argv[0] : nullptr);
    sh_invocation = invocation == "sh";
    auto selected_dialect = config::ShellDialect::Cjsh;
    if (sh_invocation) {
        selected_dialect = config::ShellDialect::Posix;
    } else if (invocation == "bash") {
        selected_dialect = config::ShellDialect::Bash;
    }

    // Early diagnostics use the last selector. Successful startup collects all flags first.
    const auto parse_error = [&selected_dialect](const ErrorInfo& error) {
        config::set_shell_dialect(selected_dialect);
        print_error(error);
    };
    bool read_stdin = false;
    bool has_c_option = false;

    static struct option long_options[] = {
        {"login", no_argument, nullptr, 'l'},
        {"interactive", no_argument, nullptr, 'i'},
        {"command", required_argument, nullptr, 'c'},
        {"no-exec", no_argument, nullptr, kOptNoExec},
        {"no-config", no_argument, nullptr, kOptNoConfig},
        {"config-dir", required_argument, nullptr, kOptConfigDir},
        {"no-system-paths", no_argument, nullptr, kOptNoSystemPaths},
        {"posix", no_argument, nullptr, kOptPosix},
        {"dialect", required_argument, nullptr, kOptDialect},
        {"version", no_argument, nullptr, kOptVersion},
        {"help", no_argument, nullptr, kOptHelp},
        {"no-colors", no_argument, nullptr, kOptNoColors},
        {"no-titleline", no_argument, nullptr, 'L'},
        {"show-startup-time", no_argument, nullptr, 'U'},
        {"no-source", no_argument, nullptr, 'N'},
        {"no-completions", no_argument, nullptr, kOptNoCompletions},
        {"no-completion-learning", no_argument, nullptr, kOptNoCompletionLearning},
        {"no-smart-cd", no_argument, nullptr, kOptNoSmartCd},
        {"script-extension-interpreter", no_argument, nullptr, kOptScriptExtensionInterpreter},
        {"no-script-extension-interpreter", no_argument, nullptr, kOptNoScriptExtensionInterpreter},
        {"no-syntax-highlighting", no_argument, nullptr, 'S'},
        {"no-error-suggestions", no_argument, nullptr, kOptNoErrorSuggestions},
        {"no-prompt-vars", no_argument, nullptr, kOptNoPromptVars},
        {"no-history", no_argument, nullptr, kOptNoHistory},
        {"no-agent", no_argument, nullptr, kOptNoAgent},
        {"minimal", no_argument, nullptr, kOptMinimal},
        {"secure", no_argument, nullptr, kOptSecure},
        {"no-history-expansion", no_argument, nullptr, kOptNoHistoryExpansion},
        {"no-sh-warning", no_argument, nullptr, 'W'},
        {nullptr, 0, nullptr, 0}};

    // stop getopt at the first operand rather than permuting script arguments.
    // suppress its diagnostics so missing operands and unknown flags use shell errors.
    const char* short_options = "+:";

    int option_index = 0;
    optind = 1;
    opterr = 0;

    while (true) {
        if (optind < argc) {
            const std::string arg(argv[optind]);
            // POSIX sh: a lone '-' ends option processing.
            if (arg == "-") {
                ++optind;
                break;
            }
            // parse short bundles ourselves to support shell-style + flags as
            // well as - flags. long options and -- still go through getopt below.
            if (arg.size() > 1 && (arg[0] == '+' || (arg[0] == '-' && arg[1] != '-'))) {
                ++optind;
                const bool enable = arg[0] == '-';
                for (std::size_t j = 1; j < arg.size(); ++j) {
                    const char flag = arg[j];
                    if (flag == 'c') {
                        if (!enable) {
                            parse_error({ErrorType::INVALID_ARGUMENT,
                                         "startup",
                                         "invalid option: +c",
                                         {get_usage()}});
                            result.should_exit = true;
                            result.exit_code =
                                selected_dialect == config::ShellDialect::Cjsh ? 1 : 2;
                            return result;
                        }
                        // POSIX sh: -c is a boolean option; its command string is the
                        // first operand after all options and any '--' or '-' terminator.
                        has_c_option = true;
                    } else if (flag == 'o' || flag == 'O') {
                        std::string operand = arg.substr(j + 1);
                        // with no attached name and no following operand, defer
                        // an option listing. + requests the reusable command form.
                        const bool next_is_listing_boundary =
                            optind >= argc ||
                            (flag == 'O' && (argv[optind][0] == '-' || argv[optind][0] == '+'));
                        if (operand.empty() && next_is_listing_boundary) {
                            result.option_queries.emplace_back(flag == 'O', !enable);
                            break;
                        }
                        if (operand.empty() && optind < argc) {
                            operand = argv[optind++];
                        }
                        if (operand.empty() && flag == 'o') {
                            parse_error({ErrorType::INVALID_ARGUMENT,
                                         "startup",
                                         "-o requires an option",
                                         {}});
                            result.should_exit = true;
                            result.exit_code = 2;
                            return result;
                        }
                        if (auto option = flag == 'O' ? parse_shopt_option(operand)
                                                      : parse_shell_option(operand);
                            option) {
                            result.shell_options.emplace_back(operand, enable);
                            // mirror noexec into startup configuration too; system
                            // PATH and startup-file gates consult this flag directly.
                            if (*option == ShellOption::Noexec) {
                                config::no_exec = enable;
                            }
                        } else {
                            parse_error({ErrorType::INVALID_ARGUMENT,
                                         "startup",
                                         "invalid shell option: " + operand,
                                         {}});
                            result.should_exit = true;
                            result.exit_code = 2;
                            return result;
                        }
                        break;
                    } else if (flag == 'i') {
                        config::force_interactive = enable;
                    } else if (flag == 's' || flag == 'l') {
                        if (!enable) {
                            parse_error({ErrorType::INVALID_ARGUMENT,
                                         "startup",
                                         "invalid option: +" + std::string(1, flag),
                                         {get_usage()}});
                            result.should_exit = true;
                            result.exit_code =
                                selected_dialect == config::ShellDialect::Cjsh ? 1 : 2;
                            return result;
                        }
                        if (flag == 's') {
                            read_stdin = true;
                        } else {
                            config::login_mode = true;
                        }
                    } else if (auto option = parse_shell_option_short(flag)) {
                        for (const auto& descriptor : get_shell_option_descriptors()) {
                            if (descriptor.option == *option) {
                                result.shell_options.emplace_back(descriptor.name, enable);
                            }
                        }
                        if (flag == 'n') {
                            config::no_exec = enable;
                        }
                    } else if (flag == 'L') {
                        config::show_title_line = !enable;
                    } else if (flag == 'U') {
                        config::show_startup_time = enable;
                    } else if (flag == 'N') {
                        config::source_enabled = !enable;
                    } else if (flag == 'S') {
                        config::syntax_highlighting_enabled = !enable;
                    } else if (flag == 'W') {
                        config::suppress_sh_warning = enable;
                    } else {
                        parse_error({ErrorType::INVALID_ARGUMENT,
                                     "startup",
                                     "invalid option: -" + std::string(1, flag),
                                     {get_usage()}});
                        result.should_exit = true;
                        result.exit_code = selected_dialect == config::ShellDialect::Cjsh ? 1 : 2;
                        return result;
                    }
                }
                continue;
            }
        }
        // getopt may leave optind on the current argument within a short-option bundle.
        const int argument_index = optind;
        const int c = getopt_long(argc, argv, short_options, long_options, &option_index);
        if (c == -1) {
            break;
        }
        switch (c) {
            case 'l':
                config::login_mode = true;
                break;
            case 'i':
                config::force_interactive = true;
                break;
            case 'c':
                config::execute_command = true;
                config::cmd_to_execute = optarg;
                config::interactive_mode = false;
                config::history_expansion_enabled = false;
                break;
            case kOptNoExec:
                result.shell_options.emplace_back("noexec", true);
                config::no_exec = true;
                break;
            case kOptNoConfig:
                config::no_config = true;
                break;
            case kOptConfigDir:
                // retain the raw override here; cjsh.cpp normalizes it after HOME
                // is initialized and before startup files can change directories.
                if (optarg[0] == '\0') {
                    parse_error({ErrorType::INVALID_ARGUMENT,
                                 "startup",
                                 "--config-dir requires a nonempty directory",
                                 {get_usage()}});
                    result.exit_code = 1;
                    result.should_exit = true;
                    return result;
                }
                config::config_directory = optarg;
                break;
            case kOptNoSystemPaths:
                config::no_system_paths = true;
                break;
            case kOptPosix:
                selected_dialect = config::ShellDialect::Posix;
                break;
            case kOptDialect: {
                auto dialect = config::parse_shell_dialect(optarg);
                if (!dialect) {
                    parse_error({ErrorType::INVALID_ARGUMENT,
                                 "startup",
                                 "invalid dialect: " + std::string(optarg),
                                 {"Use cjsh, posix, sh, or bash"}});
                    result.should_exit = true;
                    result.exit_code = 2;
                    return result;
                }
                selected_dialect = *dialect;
                break;
            }
            case kOptVersion:
                config::show_version = true;
                config::interactive_mode = false;
                break;
            case kOptHelp:
                config::show_help = true;
                config::interactive_mode = false;
                break;
            case kOptNoColors:
                config::colors_enabled = false;
                break;
            case 'L':
                config::show_title_line = false;
                break;
            case 'U':
                config::show_startup_time = true;
                break;
            case 'N':
                config::source_enabled = false;
                break;
            case kOptNoCompletions:
                config::completions_enabled = false;
                break;
            case kOptNoCompletionLearning:
                config::completion_learning_enabled = false;
                break;
            case kOptNoSmartCd:
                config::smart_cd_override = false;
                break;
            case kOptNoScriptExtensionInterpreter:
                config::script_extension_interpreter_enabled = false;
                break;
            case kOptScriptExtensionInterpreter:
                config::script_extension_interpreter_enabled = true;
                break;
            case 'S':
                config::syntax_highlighting_enabled = false;
                break;
            case kOptNoErrorSuggestions:
                config::error_suggestions_enabled = false;
                break;
            case kOptNoPromptVars:
                config::prompt_vars_enabled = false;
                break;
            case kOptNoHistory:
                config::history_enabled = false;
                config::history_expansion_enabled = false;
                break;
            case kOptNoAgent:
                agent_mode::disable_for_startup();
                break;
            case kOptMinimal:
                apply_minimal_mode();
                break;
            case kOptSecure:
                config::secure_mode = true;
                config::smart_cd_override = false;
                config::completion_learning_enabled = false;
                config::history_enabled = false;
                config::history_expansion_enabled = false;
                break;
            case kOptNoHistoryExpansion:
                config::history_expansion_enabled = false;
                break;
            case 'W':
                config::suppress_sh_warning = true;
                break;
            case ':':
            case '?': {
                std::string option =
                    (argument_index > 0 && argument_index < argc) ? argv[argument_index] : "";
                const std::string message = c == ':' ? "option requires an argument: " + option
                                                     : "invalid option: " + option;
                parse_error({ErrorType::INVALID_ARGUMENT, "startup", message, {get_usage()}});
                result.exit_code = selected_dialect == config::ShellDialect::Cjsh ? 1 : 2;
                result.should_exit = true;
                return result;
            }
            default:
                parse_error({ErrorType::INVALID_ARGUMENT,
                             std::string(1, static_cast<char>(c)),
                             "Unrecognized option",
                             {"Check command line arguments"}});
                result.exit_code = selected_dialect == config::ShellDialect::Cjsh ? 1 : 2;
                result.should_exit = true;
                return result;
        }
        if (config::execute_command) {
            break;
        }
    }

    if (has_c_option && !config::execute_command) {
        if (optind >= argc) {
            parse_error({ErrorType::INVALID_ARGUMENT,
                         "startup",
                         "option requires an argument: -c",
                         {get_usage()}});
            result.should_exit = true;
            result.exit_code = selected_dialect == config::ShellDialect::Cjsh ? 1 : 2;
            return result;
        }
        config::execute_command = true;
        config::cmd_to_execute = argv[optind++];
        config::interactive_mode = false;
        config::history_expansion_enabled = false;
    }

    // -s makes remaining operands positional parameters, not a script filename.
    // -c takes precedence: its first remaining operand supplies $0 through the
    // same script_file field that ordinary script invocation uses for its path.
    if (read_stdin && !config::execute_command) {
        for (int i = optind; i < argc; ++i) {
            result.script_args.emplace_back(argv[i]);
        }
    } else if (optind < argc) {
        result.script_file = argv[optind];
        config::interactive_mode = false;

        for (int i = optind + 1; i < argc; i++) {
            result.script_args.push_back(argv[i]);
        }
    }

    config::commands_from_stdin = !config::execute_command && !result.script_file;

    // --secure wins over options in any order: no history expansion and no
    // interpreter chosen from a file extension.
    if (config::secure_mode) {
        config::history_expansion_enabled = false;
        config::script_extension_interpreter_enabled = false;
        auto& options = result.shell_options;
        options.erase(
            std::remove_if(options.begin(), options.end(),
                           [](const auto& option) { return option.first == "histexpand"; }),
            options.end());
    }

    // input source and interactive behavior are separate decisions. redirected
    // stdin or stderr disables automatic interactivity, but -i overrides that decision
    // even for a supplied command or script; cjsh.cpp later decides whether to prompt.
    if (!config::force_interactive && (isatty(STDIN_FILENO) == 0 || isatty(STDERR_FILENO) == 0)) {
        config::interactive_mode = false;
        config::history_expansion_enabled = false;
    }

    if (config::force_interactive) {
        config::interactive_mode = true;
    }

    // Save the final startup settings before a dialect masks them.
    config::set_shell_dialect(selected_dialect);
    if (config::is_posix_mode()) {
        for (const auto& [shopt, reusable] : result.option_queries) {
            (void)reusable;
            if (shopt) {
                print_error({ErrorType::INVALID_ARGUMENT,
                             "startup",
                             "shopt is not available in POSIX mode",
                             {}});
                result.should_exit = true;
                result.exit_code = 2;
                return result;
            }
        }
    }
    // An exported SHELLOPTS turns its options on. A shell with other privileges than its user
    // does not trust the environment.
    if (const char* inherited = std::getenv("SHELLOPTS");
        inherited != nullptr && !config::is_posix_mode() && !config::secure_mode &&
        getuid() == geteuid() && getgid() == getegid()) {
        std::vector<std::pair<std::string, bool>> options;
        std::istringstream names(inherited);
        for (std::string name; std::getline(names, name, ':');) {
            if (parse_shell_option(name)) {
                options.emplace_back(name, true);
            }
        }
        result.shell_options.insert(result.shell_options.begin(), options.begin(), options.end());
    }
    for (const auto& [name, enabled] : result.shell_options) {
        (void)enabled;
        const auto option = parse_shopt_option(name);
        if ((config::is_posix_mode() &&
             (option || name == "braceexpand" || name == "histexpand" || name == "errtrace")) ||
            (!config::is_bash_mode() && option &&
             get_shell_option_descriptors()[static_cast<size_t>(*option)].bash_only)) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "startup",
                         config::is_posix_mode()
                             ? "option '" + name + "' is not available in POSIX mode"
                             : "invalid shell option: " + name,
                         {}});
            result.should_exit = true;
            result.exit_code = 2;
            break;
        }
    }

    return result;
}

namespace {

// remove the shifted prefix so the vector holds exactly $1 onward.
void compact_positional_parameters() {
    if (positional_offset == 0) {
        return;
    }
    (void)positional_parameters.erase(
        positional_parameters.begin(),
        positional_parameters.begin() + static_cast<std::ptrdiff_t>(positional_offset));
    positional_offset = 0;
}

}  // namespace

void set_positional_parameters(const std::vector<std::string>& params) {
    positional_parameters = params;
    positional_offset = 0;
    positional_assigned = true;
}

ScopedPositionalParameters::ScopedPositionalParameters(std::vector<std::string> params)
    : saved_(std::move(params)),
      saved_offset_(positional_offset),
      saved_assigned_(positional_assigned) {
    positional_parameters.swap(saved_);
    positional_offset = 0;
    positional_assigned = false;
}

void ScopedPositionalParameters::keep_assignment() {
    keep_ = positional_assigned;
}

ScopedPositionalParameters::~ScopedPositionalParameters() {
    if (keep_) {
        positional_assigned = false;
        return;
    }
    positional_parameters.swap(saved_);
    positional_offset = saved_offset_;
    positional_assigned = saved_assigned_;
}

// discard leading positional arguments without changing $0. this storage helper
// clears the list for counts at or beyond its size; builtin policy is handled by
// the caller before reaching this mutation.
int shift_positional_parameters(int count) {
    if (count < 0) {
        return 1;
    }

    if (static_cast<std::size_t>(count) >= get_positional_parameter_count()) {
        positional_parameters.clear();
        positional_offset = 0;
        return 0;
    }

    positional_offset += static_cast<std::size_t>(count);
    // compact once the dead prefix fills half the storage, so each shift is amortized O(count).
    if (positional_offset * 2 >= positional_parameters.size()) {
        compact_positional_parameters();
    }

    return 0;
}

const std::vector<std::string>& get_positional_parameters() {
    compact_positional_parameters();
    return positional_parameters;
}

std::string get_positional_parameter(std::size_t index) {
    return index < get_positional_parameter_count()
               ? positional_parameters[positional_offset + index]
               : std::string{};
}

std::size_t get_positional_parameter_count() {
    return positional_parameters.size() - positional_offset;
}

}  // namespace flags

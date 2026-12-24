/*
  cjshopt_toggle_commands.cpp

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

#include "cjshopt_registry.h"

#include "cjshopt_command.h"

#include "builtin_help.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "error_out.h"
#include "interpreter.h"
#include "isocline/isocline.h"
#include "numeric_utils.h"
#include "parser_utils.h"
#include "shell.h"
#include "shell_dialect.h"
#include "shell_env.h"
#include "status_line.h"
#include "string_utils.h"

namespace {
enum class ToggleRequest : std::uint8_t {
    Enable,
    Disable,
    Status
};

constexpr const char* kOn = "on";
constexpr const char* kOff = "off";
constexpr const char* kStatus = "status";

std::optional<int> handle_option_help_or_invalid_args(
    const std::vector<std::string>& args, std::string_view command, const char* missing_message,
    const std::vector<std::string>& usage_lines, const std::function<void()>& print_current = {}) {
    if (args.size() == 1) {
        print_error(
            {ErrorType::INVALID_ARGUMENT, std::string(command), missing_message, usage_lines});
        return 1;
    }
    if (builtin_handle_help_with_startup_guard(args, usage_lines)) {
        if (!cjsh_env::startup_active() && print_current) {
            print_current();
        }
        return 0;
    }
    if (args.size() != 2) {
        print_error({ErrorType::INVALID_ARGUMENT, std::string(command),
                     "Too many arguments provided", usage_lines});
        return 1;
    }
    return std::nullopt;
}

std::string normalize_option(const std::string& option) {
    return string_utils::to_lower_copy(option);
}

bool matches_token(const std::string& value, std::initializer_list<const char*> tokens) {
    return std::any_of(tokens.begin(), tokens.end(),
                       [&](const char* token) { return value == token; });
}

bool is_status_query(const std::string& option) {
    return option == kStatus || option == "--status";
}

template <typename PrintStatus>
bool handle_status_query(const std::string& option, PrintStatus print_status) {
    if (!is_status_query(option)) {
        return false;
    }
    if (!cjsh_env::startup_active()) {
        print_status();
    }
    return true;
}

std::optional<size_t> parse_line_count(const std::string& option) {
    long parsed = 0;
    if (option.empty() || !std::isdigit(static_cast<unsigned char>(option.front())) ||
        !numeric_utils::parse_long_strict(option, parsed)) {
        return std::nullopt;
    }
    return static_cast<size_t>(parsed);
}

int preview_lines_command(const std::vector<std::string>& args, const std::string& command,
                          size_t (*get_lines)(), size_t (*set_lines)(size_t)) {
    const std::vector<std::string> usage_lines = {
        cjshopt_subcommand_usage(command),
        "Use a positive integer to limit the preview to that many terminal rows.",
        "Use on to preview as many rows as the terminal allows."};
    if (auto result = handle_option_help_or_invalid_args(args, command, "Missing preview setting",
                                                         usage_lines)) {
        return *result;
    }

    const auto setting_text = [](size_t lines) {
        if (lines == SIZE_MAX) {
            return std::string("on");
        }
        return (lines == 0 ? std::string("off") : std::to_string(lines));
    };
    const std::string normalized = normalize_option(args[1]);
    if (handle_status_query(normalized, [&] {
            std::cout << command << " is set to " << setting_text(get_lines()) << ".\n";
        })) {
        return 0;
    }

    size_t lines = 0;
    if (matches_token(normalized, {"on", "enable", "enabled", "true", "--enable"})) {
        lines = SIZE_MAX;
    } else if (!matches_token(normalized, {"off", "disable", "disabled", "false", "--disable"})) {
        const auto count = parse_line_count(args[1]);
        if (!count.has_value() || *count == SIZE_MAX) {
            print_error({ErrorType::INVALID_ARGUMENT, command,
                         "Specify off or a supported positive line count.", usage_lines});
            return 1;
        }
        lines = *count;
    }

    (void)set_lines(lines);
    if (!cjsh_env::startup_active()) {
        const std::string setting = setting_text(get_lines());
        std::cout << command << " is set to " << setting << ".\n";
        std::cout << "Add `cjshopt " << command << " " << setting
                  << "` to your ~/.cjshrc to keep this setting.\n";
    }
    return 0;
}

std::optional<ToggleRequest> parse_toggle_request(const ToggleCommandConfig& config,
                                                  const std::string& normalized) {
    if (is_status_query(normalized)) {
        return ToggleRequest::Status;
    }
    if (matches_token(normalized, {kOn, "enable", "enabled", "true", "1", "--enable"})) {
        return ToggleRequest::Enable;
    }
    if (matches_token(normalized, {kOff, "disable", "disabled", "false", "0", "--disable"})) {
        return ToggleRequest::Disable;
    }

    std::string_view alias = normalized;
    if (alias.substr(0, 2) == "--") {
        alias.remove_prefix(2);
    }
    if (config.on_alias && alias == config.on_alias) {
        return ToggleRequest::Enable;
    }
    if (config.off_alias && alias == config.off_alias) {
        return ToggleRequest::Disable;
    }

    return std::nullopt;
}

std::string describe_status_hint_mode(ic_status_hint_mode_t mode) {
    switch (mode) {
        case IC_STATUS_HINT_OFF:
            return "hidden (never shown)";
        case IC_STATUS_HINT_NORMAL:
            return "normal (default: only when input and status are empty)";
        case IC_STATUS_HINT_TRANSIENT:
            return "transient (show when the status line is empty)";
        case IC_STATUS_HINT_PERSISTENT:
            return "persistent (always prepended above status lines)";
        default:
            return "unknown";
    }
}

const char* canonical_status_hint_token(ic_status_hint_mode_t mode) {
    switch (mode) {
        case IC_STATUS_HINT_OFF:
            return "off";
        case IC_STATUS_HINT_NORMAL:
            return "normal";
        case IC_STATUS_HINT_TRANSIENT:
            return "transient";
        case IC_STATUS_HINT_PERSISTENT:
            return "persistent";
        default:
            return "normal";
    }
}

std::string describe_menu_highlight_mode(ic_menu_highlight_mode_t mode) {
    switch (mode) {
        case IC_MENU_HIGHLIGHT_NONE:
            return "none (default: menu items are not syntax-highlighted)";
        case IC_MENU_HIGHLIGHT_SINGLE:
            return "single (highlight only the selected item)";
        case IC_MENU_HIGHLIGHT_ALL:
            return "all (highlight every rendered item)";
        case IC_MENU_HIGHLIGHT_REVERSE:
            return "reverse (highlight every rendered item except the selected item)";
        default:
            return "unknown";
    }
}

const char* canonical_menu_highlight_token(ic_menu_highlight_mode_t mode) {
    switch (mode) {
        case IC_MENU_HIGHLIGHT_NONE:
            return "none";
        case IC_MENU_HIGHLIGHT_SINGLE:
            return "single";
        case IC_MENU_HIGHLIGHT_ALL:
            return "all";
        case IC_MENU_HIGHLIGHT_REVERSE:
            return "reverse";
        default:
            return "none";
    }
}

std::optional<ic_menu_highlight_mode_t> parse_menu_highlight_mode(const std::string& normalized) {
    if (matches_token(normalized, {"none", "off", "disable", "disabled", "false", "0"})) {
        return IC_MENU_HIGHLIGHT_NONE;
    }
    if (matches_token(normalized, {"single", "selected", "selection", "cursor"})) {
        return IC_MENU_HIGHLIGHT_SINGLE;
    }
    if (matches_token(normalized, {"all", "on", "enable", "enabled", "true", "1"})) {
        return IC_MENU_HIGHLIGHT_ALL;
    }
    if (matches_token(normalized, {"reverse", "inverse", "inverted"})) {
        return IC_MENU_HIGHLIGHT_REVERSE;
    }
    return std::nullopt;
}

bool g_status_hint_preference_initialized = false;
ic_status_hint_mode_t g_status_hint_preference = IC_STATUS_HINT_NORMAL;

void ensure_status_hint_preference_initialized() {
    if (!g_status_hint_preference_initialized) {
        g_status_hint_preference = ic_get_status_hint_mode();
        g_status_hint_preference_initialized = true;
    }
}

void apply_effective_status_hint_mode() {
    ensure_status_hint_preference_initialized();
    if (config::status_line_enabled) {
        (void)ic_set_status_hint_mode(g_status_hint_preference);
    } else {
        (void)ic_set_status_hint_mode(IC_STATUS_HINT_OFF);
    }
}

int handle_toggle_command(const ToggleCommandConfig& config,
                          const std::vector<std::string>& usage_lines,
                          const std::vector<std::string>& args) {
    const std::string& command = args.front();
    if (auto result = handle_option_help_or_invalid_args(
            args, command, "Missing option argument", usage_lines, [&config] {
                std::cout << "Current: " << (config.get_current() ? "enabled" : "disabled") << '\n';
            })) {
        return *result;
    }

    const std::string& option = args[1];
    const std::string normalized = normalize_option(option);

    auto request = parse_toggle_request(config, normalized);
    if (!request.has_value()) {
        print_error(
            {ErrorType::INVALID_ARGUMENT, command, "Unknown option '" + option + "'", usage_lines});
        return 1;
    }

    if (*request == ToggleRequest::Status) {
        if (!cjsh_env::startup_active()) {
            const char* verb = config.status_label_is_plural ? "are" : "is";
            std::cout << config.status_label << ' ' << verb << " currently "
                      << (config.get_current() ? "enabled" : "disabled") << ".\n";
        }
        return 0;
    }

    bool enable = (*request == ToggleRequest::Enable);

    const bool previously_enabled = config.get_current();
    if (previously_enabled == enable) {
        return 0;
    }

    config.set_state(enable);

    if (!cjsh_env::startup_active()) {
        std::cout << config.status_label << ' ' << (enable ? "enabled" : "disabled") << ".\n";
        if (config.persist) {
            std::cout << "Add `cjshopt " << command << ' ' << (enable ? kOn : kOff)
                      << "` to your ~/.cjshrc to persist this change.\n";
        }
    }

    return 0;
}
}  // namespace

void set_status_line_enabled(bool enable) {
    config::status_line_enabled = enable;
    apply_effective_status_hint_mode();
}

CjshoptSubcommandDescriptor cjshopt_toggle(const char* name, const char* section, size_t help_order,
                                           ToggleHelp help, ToggleCommandConfig config,
                                           std::optional<ToggleExamples> examples,
                                           std::vector<std::string> details) {
    static const std::string arguments = std::string("<") + kOn + "|" + kOff + "|" + kStatus + ">";
    details.insert(details.begin(), "Usage: " + std::string(name) + " " + arguments);
    if (examples) {
        details.emplace_back("Examples:");
        auto add_example = [&](std::string option, const char* text) {
            option.resize(examples->width, ' ');
            details.push_back("  " + std::string(name) + " " + option + text);
        };
        add_example(kOn, examples->on ? examples->on : help.on);
        add_example(kOff, examples->off ? examples->off : help.off);
        add_example(kStatus, "Show the current setting");
    }

    return {name,
            [config = std::move(config),
             usage = std::move(details)](const std::vector<std::string>& args) {
                return handle_toggle_command(config, usage, args);
            },
            section,
            help_order,
            {{arguments.c_str(), {help.description}}},
            help.summary,
            help.value_summary,
            {{kOn, help.on}, {kOff, help.off}, {kStatus, "Show current setting"}}};
}

int history_preview_command(const std::vector<std::string>& args) {
    return preview_lines_command(args, "history-preview", ic_get_history_preview_lines,
                                 ic_set_history_preview_lines);
}

int exit_confirmation_command(const std::vector<std::string>& args) {
    static const std::vector<std::string> usage_lines = {
        cjshopt_subcommand_usage("exit-confirmation"),
        "Examples:",
        "  exit-confirmation smart   Confirm only when running or stopped jobs exist (default)",
        "  exit-confirmation always  Confirm every exit request",
        "  exit-confirmation never   Never confirm exit requests",
        "  exit-confirmation status  Show the current mode"};

    const auto canonical_mode_token = [](config::ExitConfirmationMode mode) -> const char* {
        switch (mode) {
            case config::ExitConfirmationMode::Smart:
                return "smart";
            case config::ExitConfirmationMode::Always:
                return "always";
            case config::ExitConfirmationMode::Never:
                return "never";
        }
        return "smart";
    };

    const auto describe_mode = [](config::ExitConfirmationMode mode) -> const char* {
        switch (mode) {
            case config::ExitConfirmationMode::Smart:
                return "confirm only when running or stopped jobs exist";
            case config::ExitConfirmationMode::Always:
                return "confirm every exit request";
            case config::ExitConfirmationMode::Never:
                return "never confirm exit requests";
        }
        return "confirm only when running or stopped jobs exist";
    };

    const auto parse_mode =
        [](const std::string& normalized) -> std::optional<config::ExitConfirmationMode> {
        if (matches_token(normalized, {"smart", "auto", "automatic", "default"})) {
            return config::ExitConfirmationMode::Smart;
        }
        if (matches_token(normalized, {"always", "all"})) {
            return config::ExitConfirmationMode::Always;
        }
        if (matches_token(normalized, {"never", "none", "off"})) {
            return config::ExitConfirmationMode::Never;
        }
        return std::nullopt;
    };

    if (auto result = handle_option_help_or_invalid_args(
            args, "exit-confirmation", "Missing option argument", usage_lines, [&] {
                const auto mode = config::exit_confirmation_mode;
                std::cout << "Current: " << canonical_mode_token(mode) << " ("
                          << describe_mode(mode) << ").\n";
            })) {
        return *result;
    }

    const std::string& option = args[1];
    const std::string normalized = normalize_option(option);
    if (handle_status_query(normalized, [&] {
            const auto mode = config::exit_confirmation_mode;
            std::cout << "Exit confirmation mode is currently " << canonical_mode_token(mode)
                      << " (" << describe_mode(mode) << ").\n";
        })) {
        return 0;
    }

    const auto requested_mode = parse_mode(normalized);
    if (!requested_mode.has_value()) {
        print_error({ErrorType::INVALID_ARGUMENT, "exit-confirmation",
                     "Unknown option '" + option + "'", usage_lines});
        return 1;
    }

    if (config::exit_confirmation_mode == *requested_mode) {
        return 0;
    }

    config::exit_confirmation_mode = *requested_mode;
    if (!cjsh_env::startup_active()) {
        std::cout << "Exit confirmation mode set to " << canonical_mode_token(*requested_mode)
                  << " (" << describe_mode(*requested_mode) << ").\n";
        std::cout << "Add `cjshopt exit-confirmation " << canonical_mode_token(*requested_mode)
                  << "` to your ~/.cjshrc to persist this change.\n";
    }

    return 0;
}

int dialect_command(const std::vector<std::string>& args) {
    if (args.size() == 1 || (args.size() == 2 && (args[1] == "status" || args[1] == "--status"))) {
        std::cout << config::shell_dialect_name() << '\n';
        return 0;
    }
    if (args.size() == 2) {
        if (auto dialect = config::parse_shell_dialect(args[1])) {
            config::set_shell_dialect(*dialect);
            return 0;
        }
    }
    print_error({ErrorType::INVALID_ARGUMENT,
                 "cjshopt dialect",
                 "invalid dialect",
                 {"Usage: cjshopt dialect <cjsh|posix|sh|bash|status>"}});
    return 2;
}

int line_numbers_command(const std::vector<std::string>& args) {
    static const std::vector<std::string> usage_lines = {
        cjshopt_subcommand_usage("line-numbers"),
        "Examples:",
        "  line-numbers on        Enable absolute line numbers in multiline input",
        "  line-numbers relative  Enable relative line numbers in multiline input",
        "  line-numbers off       Disable line numbers in multiline input",
        "  line-numbers status    Show the current setting"};

    const auto describe_status = [] {
        if (!ic_line_numbers_are_enabled()) {
            return std::string("Line numbers are currently disabled.");
        }
        if (ic_line_numbers_are_relative()) {
            return std::string("Line numbers are currently enabled (relative numbering).");
        }
        return std::string("Line numbers are currently enabled (absolute numbering).");
    };

    if (auto result = handle_option_help_or_invalid_args(args, "line-numbers",
                                                         "Missing option argument", usage_lines)) {
        return *result;
    }

    const std::string& option = args[1];
    const std::string normalized = normalize_option(option);

    enum class LineNumbersMode : std::uint8_t {
        Status,
        Off,
        Relative,
        Absolute
    };

    auto parse_line_numbers_mode = [&](const std::string& value) -> std::optional<LineNumbersMode> {
        if (matches_token(value, {"status", "--status"})) {
            return LineNumbersMode::Status;
        }
        if (matches_token(value, {"off", "disable", "disabled", "false", "0", "--disable"})) {
            return LineNumbersMode::Off;
        }
        if (matches_token(value, {"relative", "rel", "--relative"})) {
            return LineNumbersMode::Relative;
        }
        if (matches_token(value, {"absolute", "abs", "--absolute"}) ||
            matches_token(value, {"on", "enable", "enabled", "true", "1", "--enable"})) {
            return LineNumbersMode::Absolute;
        }
        return std::nullopt;
    };

    auto mode = parse_line_numbers_mode(normalized);
    if (!mode.has_value()) {
        print_error({ErrorType::INVALID_ARGUMENT, "line-numbers", "Unknown option '" + option + "'",
                     usage_lines});
        return 1;
    }

    if (*mode == LineNumbersMode::Status) {
        if (!cjsh_env::startup_active()) {
            std::cout << describe_status() << '\n';
        }
        return 0;
    }

    const bool was_enabled = ic_line_numbers_are_enabled();
    const bool was_relative = ic_line_numbers_are_relative();
    bool changed = false;

    switch (*mode) {
        case LineNumbersMode::Off:
            (void)ic_enable_line_numbers(false);
            changed = (was_enabled || was_relative);
            break;
        case LineNumbersMode::Relative:
            (void)ic_enable_relative_line_numbers(true);
            changed = (!was_enabled || !was_relative);
            break;
        case LineNumbersMode::Absolute:
            (void)ic_enable_line_numbers(true);
            (void)ic_enable_relative_line_numbers(false);
            changed = (!was_enabled || was_relative);
            break;
        case LineNumbersMode::Status:
            break;
    }

    if (!cjsh_env::startup_active() && changed) {
        std::cout << describe_status() << '\n';
        std::string persist_token;
        if (!ic_line_numbers_are_enabled()) {
            persist_token = "off";
        } else if (ic_line_numbers_are_relative()) {
            persist_token = "relative";
        } else {
            persist_token = "absolute";
        }
        std::cout << "Add `cjshopt line-numbers " << persist_token
                  << "` to your ~/.cjshrc to persist this change.\n";
    }

    return 0;
}

int hint_delay_command(const std::vector<std::string>& args) {
    static const std::vector<std::string> usage_lines = {
        cjshopt_subcommand_usage("hint-delay"),
        "Examples:",
        "  hint-delay 100    Set hint delay to 100 milliseconds",
        "  hint-delay 0      Show hints immediately",
        "  hint-delay status Show the current delay setting",
        "Values above 5000 milliseconds are clamped to 5000."};

    if (auto result = handle_option_help_or_invalid_args(args, "hint-delay", "Missing delay value",
                                                         usage_lines)) {
        return *result;
    }

    const std::string& option = args[1];
    std::string normalized = normalize_option(option);

    if (handle_status_query(normalized, [&] {
            std::cout << "Hint delay is currently " << ic_get_hint_delay() << " milliseconds.\n";
        })) {
        return 0;
    }

    long delay_ms = 0;
    if (!numeric_utils::parse_long_strict(option, delay_ms) || delay_ms < 0) {
        print_error({ErrorType::INVALID_ARGUMENT, "hint-delay",
                     "Invalid delay value '" + option + "' (expected a non-negative integer)",
                     usage_lines});
        return 1;
    }

    (void)ic_set_hint_delay(delay_ms);
    const long applied_delay = ic_get_hint_delay();

    if (!cjsh_env::startup_active()) {
        if (applied_delay != delay_ms) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         ErrorSeverity::WARNING,
                         "hint-delay",
                         "Hint delay exceeds the supported maximum; using " +
                             std::to_string(applied_delay) + " milliseconds instead.",
                         {}});
        }
        std::cout << "Hint delay set to " << applied_delay << " milliseconds.\n";
        std::cout << "Add `cjshopt hint-delay " << applied_delay
                  << "` to your ~/.cjshrc to persist this change.\n";
    }
    return 0;
}

int idle_timeout_command(const std::vector<std::string>& args) {
    static const std::vector<std::string> usage_lines = {
        cjshopt_subcommand_usage("idle-timeout"),
        "Examples:", "  idle-timeout 120     Run idle hooks after 120 seconds without input",
        "  idle-timeout off     Disable idle hooks",
        "  idle-timeout status  Show the current timeout"};

    if (auto result = handle_option_help_or_invalid_args(args, "idle-timeout",
                                                         "Missing timeout value", usage_lines)) {
        return *result;
    }

    const std::string normalized = normalize_option(args[1]);
    if (handle_status_query(normalized, [&] {
            if (config::idle_timeout_seconds <= 0) {
                std::cout << "Idle hooks are disabled.\n";
            } else {
                std::cout << "Idle hooks run after " << config::idle_timeout_seconds
                          << (config::idle_timeout_seconds == 1 ? " second" : " seconds")
                          << " without terminal input.\n";
            }
        })) {
        return 0;
    }

    long timeout_seconds = 0;
    if (normalized != "off" && normalized != "disable" && normalized != "disabled" &&
        normalized != "0") {
        if (!numeric_utils::parse_long_strict(args[1], timeout_seconds) || timeout_seconds < 1 ||
            timeout_seconds > LONG_MAX / 1000) {
            print_error({ErrorType::INVALID_ARGUMENT, "idle-timeout",
                         "Timeout must be a positive whole number of seconds or 'off'",
                         usage_lines});
            return 1;
        }
    }

    config::idle_timeout_seconds = timeout_seconds;
    (void)ic_set_idle_timeout(timeout_seconds * 1000);

    if (!cjsh_env::startup_active()) {
        if (timeout_seconds == 0) {
            std::cout << "Idle hooks disabled.\n";
        } else {
            std::cout << "Idle hooks will run after " << timeout_seconds
                      << (timeout_seconds == 1 ? " second" : " seconds")
                      << " without terminal input.\n";
        }
        std::cout << "Add `cjshopt idle-timeout "
                  << (timeout_seconds == 0 ? "off" : std::to_string(timeout_seconds))
                  << "` to your ~/.cjshrc to persist this change.\n";
    }
    return 0;
}

int prompt_refresh_command(const std::vector<std::string>& args) {
    static const std::vector<std::string> usage_lines = {
        cjshopt_subcommand_usage("prompt-refresh"),
        "Examples:", "  prompt-refresh 1       Redraw the prompt every second, such as for \\t",
        "  prompt-refresh off     Disable live prompt refresh",
        "  prompt-refresh status  Show the current interval"};

    if (auto result = handle_option_help_or_invalid_args(args, "prompt-refresh",
                                                         "Missing interval value", usage_lines)) {
        return *result;
    }

    const std::string normalized = normalize_option(args[1]);
    if (handle_status_query(normalized, [&] {
            if (config::prompt_refresh_seconds <= 0) {
                std::cout << "Live prompt refresh is disabled.\n";
            } else {
                std::cout << "The prompt refreshes every " << config::prompt_refresh_seconds
                          << (config::prompt_refresh_seconds == 1 ? " second" : " seconds")
                          << ".\n";
            }
        })) {
        return 0;
    }

    long interval_seconds = 0;
    if (normalized != "off" && normalized != "disable" && normalized != "disabled" &&
        normalized != "0") {
        if (!numeric_utils::parse_long_strict(args[1], interval_seconds) || interval_seconds < 1 ||
            interval_seconds > LONG_MAX / 1000) {
            print_error({ErrorType::INVALID_ARGUMENT, "prompt-refresh",
                         "Interval must be a positive whole number of seconds or 'off'",
                         usage_lines});
            return 1;
        }
    }

    // The next readline call applies the interval.
    config::prompt_refresh_seconds = interval_seconds;

    if (!cjsh_env::startup_active()) {
        if (interval_seconds == 0) {
            std::cout << "Live prompt refresh disabled.\n";
        } else {
            std::cout << "The prompt will refresh every " << interval_seconds
                      << (interval_seconds == 1 ? " second" : " seconds") << ".\n";
        }
        std::cout << "Add `cjshopt prompt-refresh "
                  << (interval_seconds == 0 ? "off" : std::to_string(interval_seconds))
                  << "` to your ~/.cjshrc to persist this change.\n";
    }
    return 0;
}

int multiline_start_lines_command(const std::vector<std::string>& args) {
    static const std::vector<std::string> usage_lines = {
        cjshopt_subcommand_usage("multiline-start-lines"),
        "Examples:", "  multiline-start-lines 1    Start editing on the first prompt line",
        "  multiline-start-lines 2    Start with two prompt lines (cursor on line 2)",
        "  multiline-start-lines status   Show the current setting"};

    if (auto result = handle_option_help_or_invalid_args(args, "multiline-start-lines",
                                                         "Missing line count", usage_lines)) {
        return *result;
    }

    const std::string& option = args[1];
    std::string normalized = normalize_option(option);

    if (handle_status_query(normalized, [&] {
            const size_t current = ic_get_multiline_start_line_count();
            std::cout << "Multiline prompts currently start with " << current << " line"
                      << (current == 1 ? "" : "s") << ".\n";
        })) {
        return 0;
    }

    long parsed = 0;
    if (!numeric_utils::parse_long_strict(option, parsed) || parsed < 1) {
        print_error({ErrorType::INVALID_ARGUMENT, "multiline-start-lines",
                     "Invalid line count '" + option + "' (expected a positive integer)",
                     usage_lines});
        return 1;
    }
    const size_t requested = static_cast<size_t>(parsed);

    (void)ic_set_multiline_start_line_count(requested);
    const size_t applied = ic_get_multiline_start_line_count();

    if (!cjsh_env::startup_active()) {
        if (applied != requested) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         ErrorSeverity::WARNING,
                         "multiline-start-lines",
                         "Line count exceeds the supported maximum; using " +
                             std::to_string(applied) + " instead.",
                         {}});
        }
        std::cout << "Multiline prompts will now start with " << applied << " line"
                  << (applied == 1 ? "" : "s") << ".\n";
        std::cout << "Add `cjshopt multiline-start-lines " << applied
                  << "` to your ~/.cjshrc to persist this change.\n";
    }

    return 0;
}

namespace {
int max_lines_command(const std::vector<std::string>& args, const std::string& command,
                      const std::string& label, size_t (*get_line_count)(),
                      size_t (*set_line_count)(size_t),
                      const std::vector<std::string>& usage_lines) {
    if (auto result =
            handle_option_help_or_invalid_args(args, command, "Missing line count", usage_lines)) {
        return *result;
    }

    const std::string& option = args[1];
    const std::string normalized = normalize_option(option);

    if (handle_status_query(normalized, [&] {
            const size_t current = get_line_count();
            std::cout << label << " currently shows up to " << current << " line"
                      << (current == 1 ? "" : "s") << ".\n";
        })) {
        return 0;
    }

    const auto count = parse_line_count(option);
    if (!count.has_value()) {
        print_error({ErrorType::INVALID_ARGUMENT, command,
                     "Invalid line count '" + option + "' (expected a positive integer)",
                     usage_lines});
        return 1;
    }
    const size_t requested = *count;

    if (requested == 0) {
        print_error(
            {ErrorType::INVALID_ARGUMENT, command, "Line count must be at least 1", usage_lines});
        return 1;
    }

    (void)set_line_count(requested);
    const size_t applied = get_line_count();

    if (!cjsh_env::startup_active()) {
        if (applied != requested) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         ErrorSeverity::WARNING,
                         command,
                         "Line count exceeds the supported maximum; using " +
                             std::to_string(applied) + " instead.",
                         {}});
        }
        std::cout << label << " will now show up to " << applied << " line"
                  << (applied == 1 ? "" : "s") << ".\n";
        std::cout << "Add `cjshopt " << command << " " << applied
                  << "` to your ~/.cjshrc to persist this change.\n";
    }

    return 0;
}
}  // namespace

int multiline_max_lines_command(const std::vector<std::string>& args) {
    static const std::vector<std::string> usage_lines = {
        cjshopt_subcommand_usage("multiline-max-lines"),
        "Examples:", "  multiline-max-lines 15       Show up to 15 multiline input rows",
        "  multiline-max-lines 5        Use a compact five-row viewport",
        "  multiline-max-lines status   Show the current setting"};
    return max_lines_command(args, "multiline-max-lines", "Multiline input",
                             ic_get_multiline_max_line_count, ic_set_multiline_max_line_count,
                             usage_lines);
}

int completion_menu_max_lines_command(const std::vector<std::string>& args) {
    static const std::vector<std::string> usage_lines = {
        cjshopt_subcommand_usage("completion-menu-max-lines"),
        "Limit content rows in active and passive completion menus (default: 15).",
        "Use a positive count; values above 256 are clamped to 256.",
        "Ctrl+J temporarily toggles the open menu to full terminal height."};
    return max_lines_command(args, "completion-menu-max-lines", "Completion menu",
                             ic_get_completion_menu_max_line_count,
                             ic_set_completion_menu_max_line_count, usage_lines);
}

int history_menu_max_lines_command(const std::vector<std::string>& args) {
    static const std::vector<std::string> usage_lines = {
        cjshopt_subcommand_usage("history-menu-max-lines"),
        "Limit history menu content rows, including expanded previews (default: 15).",
        "Use a positive count; values above 256 are clamped to 256.",
        "Ctrl+J temporarily toggles the open menu to full terminal height."};
    return max_lines_command(args, "history-menu-max-lines", "History menu",
                             ic_get_history_menu_max_line_count, ic_set_history_menu_max_line_count,
                             usage_lines);
}

int command_palette_max_lines_command(const std::vector<std::string>& args) {
    static const std::vector<std::string> usage_lines = {
        cjshopt_subcommand_usage("command-palette-max-lines"),
        "Limit command palette content rows (default: 15).",
        "Use a positive count; values above 256 are clamped to 256.",
        "Ctrl+J temporarily toggles the open menu to full terminal height."};
    return max_lines_command(args, "command-palette-max-lines", "Command palette",
                             ic_get_command_palette_max_line_count,
                             ic_set_command_palette_max_line_count, usage_lines);
}

int custom_menu_max_lines_command(const std::vector<std::string>& args) {
    static const std::vector<std::string> usage_lines = {
        cjshopt_subcommand_usage("custom-menu-max-lines"),
        "Limit custom menu content rows, including expanded previews (default: 15).",
        "Use a positive count; values above 256 are clamped to 256.",
        "Ctrl+J temporarily toggles the open menu to full terminal height."};
    return max_lines_command(args, "custom-menu-max-lines", "Custom menu",
                             ic_get_custom_menu_max_line_count, ic_set_custom_menu_max_line_count,
                             usage_lines);
}

int multiline_bottom_lines_command(const std::vector<std::string>& args) {
    static const std::vector<std::string> usage_lines = {
        cjshopt_subcommand_usage("multiline-bottom-lines"),
        "Examples:", "  multiline-bottom-lines 3        Keep a three-row cursor margin",
        "  multiline-bottom-lines 0        Disable the cursor margin",
        "  multiline-bottom-lines status   Show the current setting"};

    if (auto result = handle_option_help_or_invalid_args(args, "multiline-bottom-lines",
                                                         "Missing line count", usage_lines)) {
        return *result;
    }

    const std::string& option = args[1];
    const std::string normalized = normalize_option(option);

    if (handle_status_query(normalized, [&] {
            const size_t current = ic_get_multiline_bottom_line_count();
            std::cout << "Multiline input currently uses a cursor margin of up to " << current
                      << " content line" << (current == 1 ? "" : "s") << ".\n";
        })) {
        return 0;
    }

    const auto count = parse_line_count(option);
    if (!count.has_value()) {
        print_error({ErrorType::INVALID_ARGUMENT, "multiline-bottom-lines",
                     "Invalid line count '" + option + "' (expected a non-negative integer)",
                     usage_lines});
        return 1;
    }
    const size_t requested = *count;

    (void)ic_set_multiline_bottom_line_count(requested);
    const size_t applied = ic_get_multiline_bottom_line_count();

    if (!cjsh_env::startup_active()) {
        if (applied != requested) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         ErrorSeverity::WARNING,
                         "multiline-bottom-lines",
                         "Line count exceeds the supported maximum; using " +
                             std::to_string(applied) + " instead.",
                         {}});
        }
        std::cout << "Multiline input will now use a cursor margin of up to " << applied
                  << " content line" << (applied == 1 ? "" : "s") << ".\n";
        std::cout << "Add `cjshopt multiline-bottom-lines " << applied
                  << "` to your ~/.cjshrc to persist this change.\n";
    }

    return 0;
}

int completion_preview_command(const std::vector<std::string>& args) {
    return preview_lines_command(args, "completion-preview", ic_get_completion_preview_lines,
                                 ic_set_completion_preview_lines);
}

int menu_highlighting_command(const std::vector<std::string>& args) {
    static const std::vector<std::string> usage_lines = {
        cjshopt_subcommand_usage("menu-highlighting"),
        "Examples:",
        "  menu-highlighting none    Keep completion/history menu items unhighlighted",
        "  menu-highlighting single  Highlight only the selected menu item",
        "  menu-highlighting all     Highlight every rendered menu item",
        "  menu-highlighting reverse Highlight every rendered item except the selected one",
        "  menu-highlighting status  Show the current mode"};

    if (auto result = handle_option_help_or_invalid_args(
            args, "menu-highlighting", "Missing option argument", usage_lines, [] {
                std::cout << "Current: "
                          << describe_menu_highlight_mode(ic_get_menu_highlight_mode()) << '\n';
            })) {
        return *result;
    }

    const std::string& option = args[1];
    const std::string normalized = normalize_option(option);
    if (handle_status_query(normalized, [&] {
            std::cout << "Menu highlighting mode is currently "
                      << describe_menu_highlight_mode(ic_get_menu_highlight_mode()) << ".\n";
        })) {
        return 0;
    }

    std::optional<ic_menu_highlight_mode_t> requested = parse_menu_highlight_mode(normalized);
    if (!requested.has_value()) {
        print_error({ErrorType::INVALID_ARGUMENT, "menu-highlighting",
                     "Unknown option '" + option + "'", usage_lines});
        return 1;
    }

    const ic_menu_highlight_mode_t previous = ic_get_menu_highlight_mode();
    if (previous == *requested) {
        return 0;
    }

    (void)ic_set_menu_highlight_mode(*requested);

    if (!cjsh_env::startup_active()) {
        std::cout << "Menu highlighting set to " << canonical_menu_highlight_token(*requested)
                  << ".\n";
        std::cout << "Add `cjshopt menu-highlighting " << canonical_menu_highlight_token(*requested)
                  << "` to your ~/.cjshrc to persist this change.\n";
    }

    return 0;
}

int line_wrap_marker_command(const std::vector<std::string>& args) {
    static const std::vector<std::string> usage_lines = {
        cjshopt_subcommand_usage("line-wrap-marker"),
        "The marker must be one printable Unicode character, or '' to disable it.",
        "Examples:",
        "  line-wrap-marker '>'     Set the symbol at wrapped line ends",
        "  line-wrap-marker ''      Hide the symbol at wrapped line ends",
        "  line-wrap-marker status  Show the current marker"};

    if (auto result = handle_option_help_or_invalid_args(args, "line-wrap-marker",
                                                         "Missing marker argument", usage_lines)) {
        return *result;
    }

    const bool status = is_status_query(normalize_option(args[1]));
    if (!status && !ic_set_line_wrap_marker(args[1].c_str())) {
        print_error({ErrorType::INVALID_ARGUMENT, "line-wrap-marker",
                     "Marker must be empty or one printable Unicode character with positive "
                     "display width",
                     usage_lines});
        return 1;
    }

    if (!cjsh_env::startup_active()) {
        const char* current = ic_get_line_wrap_marker();
        const std::string marker = (current == nullptr ? "" : current);
        const std::string quoted = (marker == "'" ? "\"'\"" : "'" + marker + "'");
        std::cout << "Line wrap marker " << (status ? "is currently " : "set to ") << quoted
                  << (marker.empty() ? " (disabled).\n" : ".\n");
        if (!status) {
            std::cout << "Add `cjshopt line-wrap-marker " << quoted
                      << "` to your ~/.cjshrc to persist this change.\n";
        }
    }
    return 0;
}

int status_hints_command(const std::vector<std::string>& args) {
    static const std::vector<std::string> usage_lines = {
        cjshopt_subcommand_usage("status-hints"),
        "Examples:",
        "  status-hints off          Never display the underlined status hints",
        "  status-hints normal       Only show hints when the buffer and status are blank "
        "(default)",
        "  status-hints transient    Show hints when the status line is empty",
        "  status-hints persistent   Always prepend hints above other status messages",
        "  status-hints status       Show the current mode"};

    ensure_status_hint_preference_initialized();

    if (auto result = handle_option_help_or_invalid_args(
            args, "status-hints", "Missing option argument", usage_lines, [] {
                std::cout << "Current: " << describe_status_hint_mode(ic_get_status_hint_mode())
                          << '\n';
            })) {
        return *result;
    }

    const std::string& option = args[1];
    const std::string normalized = normalize_option(option);

    enum class StatusHintsMode : std::uint8_t {
        Status,
        Off,
        Normal,
        Transient,
        Persistent
    };

    auto parse_status_hints_mode = [&](const std::string& value) -> std::optional<StatusHintsMode> {
        if (matches_token(value, {"status", "--status"})) {
            return StatusHintsMode::Status;
        }
        if (matches_token(value, {"off", "disable", "disabled", "never", "hidden", "--disable"})) {
            return StatusHintsMode::Off;
        }
        if (matches_token(value, {"normal", "minimal", "empty-only", "default"})) {
            return StatusHintsMode::Normal;
        }
        if (matches_token(value, {"transient", "auto"})) {
            return StatusHintsMode::Transient;
        }
        if (matches_token(value, {"persistent", "always", "always-on", "on"})) {
            return StatusHintsMode::Persistent;
        }
        return std::nullopt;
    };

    auto mode = parse_status_hints_mode(normalized);
    if (!mode.has_value()) {
        print_error({ErrorType::INVALID_ARGUMENT, "status-hints", "Unknown option '" + option + "'",
                     usage_lines});
        return 1;
    }

    if (*mode == StatusHintsMode::Status) {
        if (!cjsh_env::startup_active()) {
            if (config::status_line_enabled) {
                std::cout << "Status hints are currently "
                          << describe_status_hint_mode(g_status_hint_preference) << ".\n";
            } else {
                std::cout << "Status hints preference is "
                          << describe_status_hint_mode(g_status_hint_preference)
                          << ", but the status line toggle is off so the banner stays hidden.\n";
            }
        }
        return 0;
    }

    ic_status_hint_mode_t target = IC_STATUS_HINT_NORMAL;
    switch (*mode) {
        case StatusHintsMode::Off:
            target = IC_STATUS_HINT_OFF;
            break;
        case StatusHintsMode::Normal:
            target = IC_STATUS_HINT_NORMAL;
            break;
        case StatusHintsMode::Transient:
            target = IC_STATUS_HINT_TRANSIENT;
            break;
        case StatusHintsMode::Persistent:
            target = IC_STATUS_HINT_PERSISTENT;
            break;
        case StatusHintsMode::Status:
            break;
    }

    const bool preference_changed = (g_status_hint_preference != target);
    g_status_hint_preference = target;

    if (!preference_changed) {
        if (!cjsh_env::startup_active() && !config::status_line_enabled) {
            std::cout << "Status hints stay hidden because the status line toggle is off.\n";
        }
        return 0;
    }

    apply_effective_status_hint_mode();

    if (!cjsh_env::startup_active()) {
        if (config::status_line_enabled) {
            std::cout << "Status hints set to " << describe_status_hint_mode(target) << ".\n";
            std::cout << "Add `cjshopt status-hints " << canonical_status_hint_token(target)
                      << "` to your ~/.cjshrc to persist this change.\n";
        } else {
            std::cout << "Stored status hint mode set to " << describe_status_hint_mode(target)
                      << ", but the status line toggle is off so nothing is shown.\n";
            std::cout << "Re-enable it with `cjshopt status-line on` to display the banner.\n";
        }
    }

    return 0;
}

int status_line_callback_command(const std::vector<std::string>& args) {
    static const std::vector<std::string> usage_lines = {
        cjshopt_subcommand_usage("status-line-callback"), "Examples:",
        "  status-line-callback my_status_banner  Run my_status_banner before drawing the status "
        "row",
        "  status-line-callback off               Disable custom status-line callback output",
        "  status-line-callback status            Show the current callback setting"};

    auto print_current_state = [] {
        const std::string current_callback = status_line::get_user_status_callback_function();
        if (current_callback.empty()) {
            std::cout << "Status-line callback is currently disabled.\n";
            return;
        }

        if (config::status_line_enabled) {
            std::cout << "Status-line callback function is currently '" << current_callback
                      << "'.\n";
            return;
        }

        std::cout << "Status-line callback function is currently '" << current_callback
                  << "', but the status-line toggle is off so callback output is hidden.\n";
    };

    if (auto result = handle_option_help_or_invalid_args(args, "status-line-callback",
                                                         "Missing option argument", usage_lines,
                                                         print_current_state)) {
        return *result;
    }

    const std::string& option = args[1];
    const std::string normalized = normalize_option(option);

    if (handle_status_query(normalized, [&] { print_current_state(); })) {
        return 0;
    }

    if (matches_token(normalized, {"off", "disable", "disabled", "none", "clear", "--disable"})) {
        const bool had_callback = !status_line::get_user_status_callback_function().empty();
        status_line::clear_user_status_callback_function();

        if (!cjsh_env::startup_active() && had_callback) {
            std::cout << "Status-line callback disabled.\n";
            std::cout << "Add `cjshopt status-line-callback off` to your ~/.cjshrc to persist this "
                         "change.\n";
        }
        return 0;
    }

    if (!is_valid_identifier(option)) {
        print_error({ErrorType::INVALID_ARGUMENT,
                     "status-line-callback",
                     "Invalid function name '" + option + "'",
                     {"Function names must start with a letter or underscore and contain only "
                      "letters, digits, and underscores."}});
        return 1;
    }

    status_line::set_user_status_callback_function(option);

    bool function_exists = false;
    if (shell != nullptr) {
        if (ShellScriptInterpreter* interpreter = shell->get_interpreter();
            interpreter != nullptr) {
            function_exists = interpreter->has_function(option);
        }
    }

    if (!cjsh_env::startup_active()) {
        if (config::status_line_enabled) {
            std::cout << "Status-line callback set to '" << option << "'.\n";
        } else {
            std::cout << "Status-line callback set to '" << option
                      << "', but the status-line toggle is off so callback output stays hidden.\n";
            std::cout << "Re-enable it with `cjshopt status-line on` to display callback output.\n";
        }

        if (!function_exists) {
            print_error({ErrorType::RUNTIME_ERROR,
                         ErrorSeverity::WARNING,
                         "status-line-callback",
                         "Function '" + option +
                             "' is not defined yet; define it in this session or in ~/.cjshrc.",
                         {}});
        }

        std::cout << "Add `cjshopt status-line-callback " << option
                  << "` to your ~/.cjshrc to persist this change.\n";
    }

    return 0;
}

int mouse_clicking_command(const std::vector<std::string>& args) {
    static const std::vector<std::string> usage_lines = {
        cjshopt_subcommand_usage("mouse-clicking"),
        "Examples:",
        "  mouse-clicking all-off   Never capture mouse events, including in menus",
        "  mouse-clicking off       Capture mouse events only in interactive menus",
        "  mouse-clicking simple    Start with mouse capture enabled; toggle manually",
        "  mouse-clicking smart     Start enabled with automatic suspend/resume",
        "  mouse-clicking status    Show the current mode"};

    const auto describe_mode = [](ic_mouse_clicking_mode_t mode) -> const char* {
        switch (mode) {
            case IC_MOUSE_CLICKING_DISABLED:
                return "all mouse clicking disabled";
            case IC_MOUSE_CLICKING_MENU_ONLY:
                return "editing capture off; interactive menus only";
            case IC_MOUSE_CLICKING_SIMPLE:
                return "manual toggle only";
            case IC_MOUSE_CLICKING_SMART:
                return "auto suspend/resume";
            default:
                return "auto suspend/resume";
        }
    };

    const auto canonical_mode_token = [](ic_mouse_clicking_mode_t mode) -> const char* {
        switch (mode) {
            case IC_MOUSE_CLICKING_DISABLED:
                return "all-off";
            case IC_MOUSE_CLICKING_MENU_ONLY:
                return "off";
            case IC_MOUSE_CLICKING_SIMPLE:
                return "simple";
            case IC_MOUSE_CLICKING_SMART:
                return "smart";
            default:
                return "smart";
        }
    };

    const auto parse_mode =
        [](const std::string& normalized) -> std::optional<ic_mouse_clicking_mode_t> {
        if (matches_token(normalized, {"all-off", "alloff", "disabled", "none"})) {
            return IC_MOUSE_CLICKING_DISABLED;
        }
        if (matches_token(normalized,
                          {"off", "disable", "false", "0", "--disable", "menu-only", "menus"})) {
            return IC_MOUSE_CLICKING_MENU_ONLY;
        }
        if (matches_token(normalized,
                          {"simple", "on", "enable", "enabled", "true", "1", "--enable"})) {
            return IC_MOUSE_CLICKING_SIMPLE;
        }
        if (matches_token(normalized, {"smart", "auto", "automatic"})) {
            return IC_MOUSE_CLICKING_SMART;
        }
        return std::nullopt;
    };

    if (auto result = handle_option_help_or_invalid_args(args, "mouse-clicking",
                                                         "Missing option argument", usage_lines)) {
        return *result;
    }

    const std::string& option = args[1];
    const std::string normalized = normalize_option(option);

    if (handle_status_query(normalized, [&] {
            ic_mouse_clicking_mode_t mode = ic_get_mouse_clicking_mode();
            std::cout << "Mouse clicking mode is currently " << canonical_mode_token(mode) << " ("
                      << describe_mode(mode) << ").\n";
        })) {
        return 0;
    }

    std::optional<ic_mouse_clicking_mode_t> requested_mode = parse_mode(normalized);
    if (!requested_mode.has_value()) {
        print_error({ErrorType::INVALID_ARGUMENT, "mouse-clicking",
                     "Unknown option '" + option + "'", usage_lines});
        return 1;
    }

    ic_mouse_clicking_mode_t current_mode = ic_get_mouse_clicking_mode();
    if (current_mode == *requested_mode) {
        return 0;
    }

    (void)ic_set_mouse_clicking_mode(*requested_mode);

    if (!cjsh_env::startup_active()) {
        std::cout << "Mouse clicking mode set to " << canonical_mode_token(*requested_mode) << " ("
                  << describe_mode(*requested_mode) << ").\n";
        std::cout << "Add `cjshopt mouse-clicking " << canonical_mode_token(*requested_mode)
                  << "` to your ~/.cjshrc to persist this change.\n";
    }

    return 0;
}

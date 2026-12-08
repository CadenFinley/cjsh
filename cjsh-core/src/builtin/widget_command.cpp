/*
  widget_command.cpp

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

#include "widget_command.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "browser.h"
#include "builtin_help.h"
#include "error_out.h"
#include "isocline.h"
#include "keybindings.h"

namespace {

const std::vector<std::string>& widget_help_lines() {
    static const std::vector<std::string> lines = {
        "Usage: cjsh-widget <subcommand> [args...]",
        "",
        "Subcommands:",
        "  get-buffer         Get current input buffer content",
        "  set-buffer <text>  Set input buffer to specified text",
        "  get-cursor         Get current cursor position",
        "  set-cursor <pos>   Set cursor position (byte offset)",
        "  insert <text>      Insert text at cursor position",
        "  append <text>      Append text to end of buffer",
        "  clear              Clear the input buffer",
        "  open-browser       Open the input buffer in the browser",
        "  action <name>      Execute a built-in editor action",
        "  accept             Accept the current line (like pressing Enter)",
        "",
        "Environment variables available in keybindings:",
        "  CJSH_LINE          Current buffer content (like READLINE_LINE/BUFFER)",
        "  CJSH_POINT         Current cursor position (like READLINE_POINT/CURSOR)"};
    return lines;
}

int report_no_active_readline_session() {
    print_error({ErrorType::RUNTIME_ERROR,
                 ErrorSeverity::ERROR,
                 "cjsh-widget",
                 "no active readline session",
                 {"This widget requires an active interactive cjsh session."}});
    return 1;
}

int report_buffer_update_failure() {
    print_error({ErrorType::RUNTIME_ERROR,
                 ErrorSeverity::ERROR,
                 "cjsh-widget",
                 "failed to update buffer",
                 {"Verify the session is interactive and try again."}});
    return 1;
}

std::string join_widget_text(const std::vector<std::string>& args) {
    std::string text;
    for (size_t i = 2; i < args.size(); ++i) {
        if (i > 2) {
            text += ' ';
        }
        text += args[i];
    }
    return text;
}

}  // namespace

int widget_builtin(const std::vector<std::string>& args) {
    if (builtin_handle_help(args, widget_help_lines())) {
        return 0;
    }
    if (args.size() < 2) {
        print_error({ErrorType::INVALID_ARGUMENT, "cjsh-widget", "missing subcommand",
                     widget_help_lines()});
        return 1;
    }

    const std::string& subcommand = args[1];

    if (subcommand == "open-browser") {
        return browser::open_buffer() ? 0 : report_no_active_readline_session();
    }

    if (subcommand == "get-buffer") {
        const char* buffer = ic_get_buffer();
        if (buffer == nullptr) {
            return report_no_active_readline_session();
        }
        std::cout << buffer;
        return 0;
    }

    if (subcommand == "set-buffer") {
        if (args.size() < 3) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "cjsh-widget",
                         "set-buffer requires text argument",
                         {"Usage: cjsh-widget set-buffer <text>"}});
            return 1;
        }

        std::string text = join_widget_text(args);

        if (!ic_set_buffer(text.c_str())) {
            return report_no_active_readline_session();
        }
        return 0;
    }

    if (subcommand == "get-cursor") {
        size_t pos = 0;
        if (!ic_get_cursor_pos(&pos)) {
            return report_no_active_readline_session();
        }
        std::cout << pos;
        return 0;
    }

    if (subcommand == "set-cursor") {
        if (args.size() < 3) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "cjsh-widget",
                         "set-cursor requires position argument",
                         {"Usage: cjsh-widget set-cursor <position>"}});
            return 1;
        }

        if (args[2].empty()) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "cjsh-widget",
                         "invalid position: " + args[2],
                         {"Position must be a non-negative integer"}});
            return 1;
        }

        errno = 0;
        char* endptr;
        long pos = strtol(args[2].c_str(), &endptr, 10);
        if (errno == ERANGE || *endptr != '\0' || pos < 0) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "cjsh-widget",
                         "invalid position: " + args[2],
                         {"Position must be a non-negative integer"}});
            return 1;
        }

        if (!ic_set_cursor_pos((size_t)pos)) {
            return report_no_active_readline_session();
        }
        return 0;
    }

    if (subcommand == "insert") {
        if (args.size() < 3) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "cjsh-widget",
                         "insert requires text argument",
                         {"Usage: cjsh-widget insert <text>"}});
            return 1;
        }

        const char* buffer = ic_get_buffer();
        size_t cursor_pos = 0;

        if (!buffer || !ic_get_cursor_pos(&cursor_pos)) {
            return report_no_active_readline_session();
        }

        std::string text = join_widget_text(args);

        std::string buf_str(buffer);
        std::string new_buffer = buf_str.substr(0, cursor_pos) + text + buf_str.substr(cursor_pos);

        if (!ic_set_buffer(new_buffer.c_str())) {
            return report_buffer_update_failure();
        }

        (void)ic_set_cursor_pos(cursor_pos + text.length());
        return 0;
    }

    if (subcommand == "append") {
        if (args.size() < 3) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "cjsh-widget",
                         "append requires text argument",
                         {"Usage: cjsh-widget append <text>"}});
            return 1;
        }

        const char* buffer = ic_get_buffer();
        if (!buffer) {
            return report_no_active_readline_session();
        }

        std::string text = join_widget_text(args);

        std::string new_buffer = std::string(buffer) + text;

        if (!ic_set_buffer(new_buffer.c_str())) {
            return report_buffer_update_failure();
        }
        return 0;
    }

    if (subcommand == "clear") {
        if (!ic_set_buffer("")) {
            return report_no_active_readline_session();
        }
        return 0;
    }

    if (subcommand == "action") {
        if (args.size() < 3) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "cjsh-widget",
                         "action requires an editor action name",
                         {"Usage: cjsh-widget action <name>",
                          "Use 'cjshopt keybind --help' to list editor actions."}});
            return 1;
        }

        const ic_key_action_t action = ic_key_action_from_name(args[2].c_str());
        if (action == IC_KEY_ACTION__MAX || action == IC_KEY_ACTION_RUNOFF) {
            print_error({ErrorType::INVALID_ARGUMENT,
                         "cjsh-widget",
                         "unknown or non-executable editor action: " + args[2],
                         {"Use 'cjshopt keybind --help' to list editor actions."}});
            return 1;
        }
        if (!ic_execute_key_action(action)) {
            return report_no_active_readline_session();
        }
        return 0;
    }

    if (subcommand == "accept") {
        if (!ic_request_submit()) {
            return report_no_active_readline_session();
        }
        return 0;
    }

    print_error({ErrorType::INVALID_ARGUMENT,
                 "cjsh-widget",
                 "unknown subcommand: " + subcommand,
                 {"Use 'cjsh-widget --help' to see available subcommands"}});
    return 1;
}

/*
  help_command.cpp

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

#include "help_command.h"

#include <cstddef>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "builtin.h"
#include "builtin_help.h"
#include "cjsh_filesystem.h"
#include "error_out.h"
#include "usage.h"
#include "version_command.h"

namespace {
std::string get_help() {
    const std::string separator(80, '-');
    std::ostringstream output;

    auto heading = [&](const std::string& title) {
        output << "\n" << title << "\n" << separator << "\n";
    };

    output << "\nCJSH QUICK REFERENCE\n" << separator << "\n";
    output << get_version_message();
    output << "POSIX shell scripting meets modern shell features\n";

    heading("Project source");
    output << "  Git repository:  https://github.com/CadenFinley/cjsh\n";
    output << "  Documentation:   https://cadenfinley.github.io/cjsh/\n";

    heading("Built-in commands");
    struct BuiltinInfo {
        const char* name;
        const char* description;
    };

    std::vector<BuiltinInfo> builtins = {
        // Navigation and file system
        {"cd", "Change the current directory (smart cd by default)"},
        {"approot",
         "Jump to or print cjsh config/cache/history/firstboot/completion/executable roots"},
        {"pushd", "Push the current directory onto a stack"},
        {"popd", "Pop the top directory from the stack"},
        {"dirs", "Display the directory stack"},
        {"pwd", "Print the current working directory"},

        // Output and formatting
        {"echo", "Print arguments separated by spaces"},
        {"printf", "Format and print data using printf-style specifiers"},

        // Shell control
        {"help", "Display this overview"},
        {"version", "Show cjsh version and build information"},
        {"exit / quit / bye", "Leave the shell with an optional exit status"},
        {"restart", "Re-exec cjsh in place (use --no-flags for a fresh launch)"},

        // Script execution
        {"eval", "Evaluate a string as shell code"},
        {"exec", "Replace the shell process with another program"},
        {"source / .", "Execute commands from a file in the current shell"},
        {"coproc", "Run a command asynchronously with a two-way pipe"},
        {"command", "Execute command bypassing functions and aliases"},
        {"builtin", "Run a builtin directly, bypassing functions and PATH"},

        // Variables and environment
        {"set", "Adjust shell options or positional parameters"},
        {"shopt", "Set, unset, or display shell behavior options"},
        {"shift", "Rotate positional parameters to the left"},
        {"export", "Set or display environment variables"},
        {"unset", "Remove environment variables"},
        {"local", "Declare local variables inside functions"},
        {"declare / typeset", "Set variable attributes and values"},
        {"readonly", "Mark variables as read-only"},

        // Input/output
        {"read", "Read user input into variables"},
        {"getopts", "Parse positional parameters as short options"},

        // Aliases and abbreviations
        {"alias", "Create or list command aliases"},
        {"unalias", "Remove command aliases"},
        {"abbr", "Create or list command abbreviations"},
        {"unabbr", "Remove command abbreviations"},

        // Command lookup and caching
        {"type", "Explain how a command name will be resolved"},
        {"which", "Locate commands and executables"},
        {"hash", "Cache command lookups or display the cache"},
        {"generate-completions", "Regenerate cached completion metadata"},

        // History
        {"history", "Display command history"},
        {"fc", "Fix command - edit and re-execute commands from history"},

        // Job control
        {"jobs", "List background jobs"},
        {"jobname", "Assign a friendly display name to a job"},
        {"fg", "Bring a job to the foreground"},
        {"bg", "Resume a job in the background"},
        {"wait", "Wait for jobs or processes to finish"},
        {"kill", "Send signals to jobs or processes"},
        {"disown", "Detach jobs so they survive after cjsh exits"},
        {"suspend", "Suspend this shell; -f permits login shells"},

        // System
        {"umask", "Show or set the file creation mask"},
        {"ulimit", "Set or show resource limits"},
        {"trap", "Set signal handlers or list existing traps"},
        {"times", "Show CPU usage for the shell and its children"},

        // Flow control
        {"break", "Exit the current loop"},
        {"continue", "Skip to the next loop iteration"},
        {"return", "Exit the current function with an optional status"},

        // Testing and conditionals
        {"test / [", "Evaluate POSIX test expressions"},
        {":", "No-op command that always succeeds"},
        {"true", "Return success (exit code 0)"},
        {"false", "Return failure (exit code 1)"},

        // Shell customization
        {"cjshopt", "Generate config files and adjust cjsh options"},
        {"cjsh-widget", "Drive the line editor from shell code"},
        {"hook", "Manage shell hooks (precmd, preexec, chpwd, idle)"}};

    if (cjsh_filesystem::is_first_boot()) {
        builtins.insert(builtins.begin() + 12,
                        {"firstboot", "Suppress the welcome banner by creating its marker"});
    }

    output << std::left;
    constexpr int column_width = 22;
    for (const auto& item : builtins) {
        output << "  " << std::setw(column_width) << item.name << item.description << "\n";
    }
    output << "\n  Note: Use 'help <command>' to see detailed usage for a builtin.\n";

    heading("Shell scripting features");
    output << "  - POSIX-style functions with local variables and return codes.\n";
    output << "  - Conditionals with if/elif/else/fi plus test, [, and [[ expressions.\n";
    output << "  - Loop constructs (for/while/until) and loop controls (break/continue).\n";
    output << "  - Command substitution $(...), pipelines, redirection, and here-strings.\n";
    output << "  - Script tooling: source plus built-in inspection utilities like 'type',\n"
              "    'which', and 'hash' for verifying commands before execution.\n";

    heading("Startup and shutdown");
    output << "  Startup sequence:\n";
    output << "    1. ~/.cjshenv is sourced if present (or CJSH_ENV if set), unless secure.\n";
    output << "    2. Login shells load ~/.cjprofile (if present), unless secure.\n";
    output << "    3. Interactive mode initializes colors and sources ~/.cjshrc\n"
              "       unless disabled with --no-source or secure mode.\n";
    output << "    4. History storage uses the final CJSH_HISTORY_FILE; the prompt loop then\n"
              "       initializes the editor and completions.\n";
    output << "  Shutdown sequence:\n";
    output << "    - Registered EXIT traps run before teardown.\n";
    output << "    - ~/.cjlogout is sourced for login shells when it exists, unless secure.\n";
    output << "    - History is flushed and shell resources are released before exit.\n";

    heading("Primary cjsh directories");
    output << "  ~/.cjshenv          Optional environment script sourced at startup.\n";
    output << "  ~/.cjprofile        Login configuration sourced before interactive setup.\n";
    output
        << "  ~/.cjshrc           Interactive configuration (aliases, prompt/editor settings).\n";
    output << "  ~/.cjlogout         Optional logout script sourced on exit.\n";
    output << "  ~/.config/cjsh/     Optional alternate config root for generated files.\n";
    output << "  ~/.cache/cjsh/      Cache directory (history.txt, exec cache).\n";
    output << "  ~/.cache/cjsh/.first_boot  Marker used to suppress the first-run banner.\n";
    output << "  approot [target]    Jump directly to cjsh config/cache/history/"
              "firstboot/completion roots or the cjsh executable,\n"
              "                      or print one with approot --print/--file.\n";

    heading("cjsh invocation and startup flags");
    output << get_usage();

    heading("Isocline line editing");
    output << "  - cjsh embeds the isocline line editor for multiline input, highlighting,\n"
              "    and completion popups.\n";
    output << "  - Press <Tab> for context-aware completions and suggestions.\n";
    output << "  - Press F1 at the prompt for key binding help.\n";
    output << "  - Incremental history search (Ctrl+R) and other readline-style shortcuts are "
              "available.\n";
    output << "  - Configuration such as syntax colors can be adjusted via 'cjshopt style_def'.\n";

    output << "\n" << separator << "\n";
    return output.str();
}
bool print_builtin_static_help(std::string_view name) {
    if (name == ":") {
        std::cout << "Usage: :\n"
                     "Null command that does nothing and succeeds.\n"
                     "Any additional arguments are ignored.\n";
        return true;
    }
    if (name == "true") {
        std::cout << "Usage: true\n"
                     "Return a successful status (exit code 0).\n"
                     "Any additional arguments are ignored.\n";
        return true;
    }
    if (name == "false") {
        std::cout << "Usage: false\n"
                     "Return a failing status (exit code 1).\n"
                     "Any additional arguments are ignored.\n";
        return true;
    }
    if (name == "echo") {
        std::cout << "Usage: echo [-neE] [STRING ...]\n"
                     "Display the STRING(s) to standard output.\n\n"
                     "  -n     do not output the trailing newline\n"
                     "  -e     enable interpretation of backslash escapes\n"
                     "  -E     disable interpretation of backslash escapes (default)\n";
        return true;
    }
    if (name == "test" || name == "[") {
        std::cout << "Usage: test EXPRESSION\n"
                     "       [ EXPRESSION ]\n"
                     "Evaluate a POSIX conditional expression and return 0 (true) or 1 (false).\n";
        return true;
    }
    if (name == "[[") {
        std::cout << "Usage: [[ EXPRESSION ]]\n"
                     "Evaluate an extended conditional expression without word splitting or "
                     "pathname expansion.\n";
        return true;
    }
    if (name == "help") {
        std::cout << "Usage: help [BUILTIN ...]\n"
                     "Display the CJSH overview or detailed usage for each named BUILTIN.\n";
        return true;
    }
    return false;
}
}  // namespace

int help_command() {
    std::cout << get_help();
    return 0;
}

int help_command(const std::vector<std::string>& args, Built_ins* builtins) {
    if (builtin_handle_help(
            args, {"Usage: help [BUILTIN ...]",
                   "Display the CJSH overview or detailed usage for each named BUILTIN."})) {
        return 0;
    }
    size_t start = 1;
    if (start < args.size() && args[start] == "--") {
        ++start;
    } else if (start < args.size() && args[start].size() > 1 && args[start][0] == '-') {
        print_error({ErrorType::INVALID_ARGUMENT, "help", "invalid option: " + args[start], {}});
        return 2;
    }
    if (start >= args.size()) {
        return help_command();
    }

    int status = 0;
    for (size_t i = start; i < args.size(); ++i) {
        const std::string& topic = args[i];
        if (print_builtin_static_help(topic)) {
            continue;
        }
        if (builtins != nullptr && builtins->is_builtin_command(topic) != 0) {
            const ScopedBuiltinHelpRequest help_request;
            (void)builtins->builtin_command({topic, "--help"});
            continue;
        }
        print_error({ErrorType::INVALID_ARGUMENT,
                     "help",
                     "no help topics match '" + topic + "'",
                     {"Run 'help' with no arguments to list available builtins"}});
        status = 1;
    }
    return status;
}

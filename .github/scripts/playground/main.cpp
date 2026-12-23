#include <string>
#include <vector>

#include "boolean_commands.h"
#include "echo_command.h"
#include "shell_env.h"

// The playground has no startup files or shell variables.
bool cjsh_env::shell_variable_is_set(const std::string&) {
    return false;
}

bool cjsh_env::startup_active() {
    return false;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        return 2;
    }
    std::vector<std::string> args(argv + 1, argv + argc);
    if (args[0] == "echo") {
        return echo_command(args);
    }
    if (args[0] == "true") {
        return true_command();
    }
    if (args[0] == "false") {
        return false_command();
    }
    return 127;
}

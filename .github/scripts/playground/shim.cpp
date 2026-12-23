#include <unistd.h>

// These definitions replace Emscripten process stubs that stop an interactive shell.
extern "C" {

// Emscripten reports parent 1. The shell treats that value as a lost parent and exits.
pid_t __syscall_getppid() {
    return 2;
}

// Emscripten reports terminal group 0 and process group 42. The shell needs equal values to own the terminal.
pid_t tcgetpgrp(int) {
    return getpgrp();
}

int tcsetpgrp(int, pid_t) {
    return 0;
}

}

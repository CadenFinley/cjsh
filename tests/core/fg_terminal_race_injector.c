/*
  fg_terminal_race_injector.c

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

  This test-only tcsetpgrp interposer terminates a selected stopped process group immediately
  before fg hands it the terminal, then returns EINVAL so the shell must refresh the child status
  and recover from the race.
  Its waitpid interposer can also return EINTR with a stop report still pending, checking that
  general SIGCHLD processing leaves the report for the foreground waiter.
*/

#define _DARWIN_C_SOURCE
#define _GNU_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#if !defined(__APPLE__)
#include <sys/syscall.h>
#endif

static volatile sig_atomic_t injection_fired = 0;
static pid_t shell_pid = 0;

static void delay_forked_child(void) {
    const struct timespec delay = {0, 600000000};
    (void)nanosleep(&delay, NULL);
}

__attribute__((constructor)) static void prevent_preload_inheritance(void) {
    shell_pid = getpid();
    if (getenv("CJSH_TEST_DELAY_FORKED_CHILDREN") != NULL) {
        (void)pthread_atfork(NULL, NULL, delay_forked_child);
    }
#if defined(__APPLE__)
    (void)unsetenv("DYLD_INSERT_LIBRARIES");
#else
    (void)unsetenv("LD_PRELOAD");
#endif
}

static pid_t read_target_pgid(const char* path) {
    char buffer[32];
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }

    ssize_t length = read(fd, buffer, sizeof(buffer) - 1);
    (void)close(fd);
    if (length <= 0) {
        return -1;
    }

    buffer[length] = '\0';
    char* end = NULL;
    long parsed = strtol(buffer, &end, 10);
    if (end == buffer || parsed <= 0) {
        return -1;
    }
    return (pid_t)parsed;
}

static void wait_until_child_status_is_ready(pid_t pid) {
    const struct timespec retry_delay = {0, 1000000};

    for (int attempt = 0; attempt < 2000; ++attempt) {
        siginfo_t info;
        info.si_pid = 0;
        if (waitid(P_PID, (id_t)pid, &info, WEXITED | WNOHANG | WNOWAIT) == 0 &&
            info.si_pid == pid) {
            return;
        }
        (void)nanosleep(&retry_delay, NULL);
    }
}

static void record_injection(const char* path) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        return;
    }
    (void)write(fd, "triggered\n", 10);
    (void)close(fd);
}

static int injected_setpgid(pid_t pid, pid_t pgid) {
    const char* mode = getenv("CJSH_TEST_SETPGID_MODE");
    const char* result_path = getenv("CJSH_TEST_SETPGID_RESULT_FILE");
    const pid_t target_pid = pid == 0 ? getpid() : pid;
    const int is_child = getpid() != shell_pid;
    const int inject = mode != NULL && result_path != NULL && target_pid != shell_pid;

    if (inject && strcmp(mode, "denied") == 0) {
        // Keep the child in the inherited group, regardless of which side runs first.
        if (!is_child) {
            return 0;
        }
        record_injection(result_path);
        errno = EPERM;
        return -1;
    }

#if defined(__APPLE__)
    const int result = setpgid(pid, pgid);
#else
    const int result = (int)syscall(SYS_setpgid, pid, pgid);
#endif
    if (inject && is_child && strcmp(mode, "already-grouped") == 0 && result == 0) {
        // Reproduce EPERM after the parent's/child's requested group is established.
        record_injection(result_path);
        errno = EPERM;
        return -1;
    }
    return result;
}

static int injected_tcsetpgrp(int fd, pid_t pgrp) {
    const char* target_path = getenv("CJSH_TEST_FG_RACE_TARGET_FILE");
    const char* arm_path = getenv("CJSH_TEST_FG_RACE_ARM_FILE");
    const char* result_path = getenv("CJSH_TEST_FG_RACE_RESULT_FILE");

    if (!injection_fired && target_path != NULL && arm_path != NULL && result_path != NULL &&
        access(arm_path, F_OK) == 0 && read_target_pgid(target_path) == pgrp) {
        injection_fired = 1;

        (void)kill(-pgrp, SIGTERM);
        (void)kill(-pgrp, SIGCONT);
        wait_until_child_status_is_ready(pgrp);
        record_injection(result_path);

        errno = EINVAL;
        return -1;
    }

    return ioctl(fd, TIOCSPGRP, &pgrp);
}

static pid_t injected_waitpid(pid_t pid, int* status, int options) {
    const char* cleanup_marker = getenv("CJSH_TEST_CLEANUP_RETRY_FILE");
    if (cleanup_marker != NULL && pid == -1 && options == WNOHANG) {
        if (!injection_fired) {
            injection_fired = 1;
            errno = EINTR;
            return -1;
        }
        record_injection(cleanup_marker);
    }
    const char* early_signal = getenv("CJSH_TEST_SIGNAL_BEFORE_WAIT");
    if (early_signal != NULL && !injection_fired && getpid() == shell_pid && pid != -1) {
        // The shell already checked for signals, but does not wait yet.
        injection_fired = 1;
        (void)kill(getpid(), (int)strtol(early_signal, NULL, 10));
    }
    const char* result_path = getenv("CJSH_TEST_WAIT_STOP_RACE_RESULT_FILE");
    // The foreground wait polls one job. The general reaper polls every child.
    if (!injection_fired && result_path != NULL && pid != 0 && (options & WUNTRACED) != 0 &&
        ((options & WNOHANG) == 0 || pid != -1)) {
        // Leave a stop report pending, then interrupt the foreground wait. The
        // general SIGCHLD processor must not steal that report from its waiter.
        const idtype_t type = (pid == -1 ? P_ALL : (pid < 0 ? P_PGID : P_PID));
        const id_t id = (pid == -1 ? 0 : (id_t)(pid < 0 ? -pid : pid));
        siginfo_t info = {0};
        int result;
        do {
            result = waitid(type, id, &info, WSTOPPED | WEXITED | WNOWAIT);
        } while (result < 0 && errno == EINTR);
        if (result == 0 && info.si_code == CLD_STOPPED) {
            injection_fired = 1;
            record_injection(result_path);
            (void)raise(SIGCHLD);
            errno = EINTR;
            return -1;
        }
    }
    return wait4(pid, status, options, NULL);
}

#if defined(__APPLE__)
#define DYLD_INTERPOSE(replacement, replacee)                                  \
    __attribute__((used)) static struct {                                      \
        const void* replacement;                                               \
        const void* replacee;                                                  \
    } _interpose_##replacee __attribute__((section("__DATA,__interpose"))) = { \
        (const void*)&replacement, (const void*)&replacee};

DYLD_INTERPOSE(injected_tcsetpgrp, tcsetpgrp)
DYLD_INTERPOSE(injected_waitpid, waitpid)
DYLD_INTERPOSE(injected_setpgid, setpgid)
#else
int setpgid(pid_t pid, pid_t pgid) {
    return injected_setpgid(pid, pgid);
}

int tcsetpgrp(int fd, pid_t pgrp_id) {
    return injected_tcsetpgrp(fd, pgrp_id);
}

pid_t waitpid(pid_t pid, int* stat_loc, int options) {
    return injected_waitpid(pid, stat_loc, options);
}
#endif

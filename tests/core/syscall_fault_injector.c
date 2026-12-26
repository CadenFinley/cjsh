/*
  syscall_fault_injector.c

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
// Make a chosen call of one system function fail, to test how the shell handles the error.
//
// CJSH_TEST_FAULT is "function:skip:count:errno:process". The injector lets SKIP calls pass, and
// the next COUNT calls fail with ERRNO. PROCESS is "shell" or "child". The count starts when the
// script runs "umask 0123", which does not change the mask here. The first fault makes the file
// CJSH_TEST_FAULT_MARK, so that a test knows that the fault happened.
#define _DARWIN_C_SOURCE
#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

static const char* fault_name;
static const char* fault_process;
static char fault_mark[1024];
static int fault_skip;
static int fault_count;
static int fault_errno;
static int seen;
static bool armed;
static pid_t shell_pid;

static const char* next_field(char** fields) {
    const char* field = strsep(fields, ":");
    if (field == NULL) {
        _exit(125);
    }
    return field;
}

__attribute__((constructor)) static void read_fault(void) {
    const char* fault = getenv("CJSH_TEST_FAULT");
    shell_pid = getpid();
    if (fault != NULL) {
        char* fields = strdup(fault);
        fault_name = next_field(&fields);
        fault_skip = (int)strtol(next_field(&fields), NULL, 10);
        fault_count = (int)strtol(next_field(&fields), NULL, 10);
        fault_errno = (int)strtol(next_field(&fields), NULL, 10);
        fault_process = next_field(&fields);
    }
    const char* mark = getenv("CJSH_TEST_FAULT_MARK");
    if (mark != NULL) {
        (void)snprintf(fault_mark, sizeof(fault_mark), "%s", mark);
    }
    // The programs that the shell starts run without the injector.
    (void)unsetenv("CJSH_TEST_FAULT");
    (void)unsetenv("CJSH_TEST_FAULT_MARK");
    (void)unsetenv("DYLD_INSERT_LIBRARIES");
}

static bool must_fail(const char* name) {
    if (!armed || fault_name == NULL || strcmp(name, fault_name) != 0 ||
        (getpid() == shell_pid) != (strcmp(fault_process, "shell") == 0)) {
        return false;
    }
    const int call = seen++;
    if (call < fault_skip || call >= fault_skip + fault_count) {
        return false;
    }
    const int mark = open(fault_mark, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (mark >= 0) {
        (void)close(mark);
    }
    errno = fault_errno;
    return true;
}

static mode_t injected_umask(mode_t mask) {
    if (mask == 0123) {
        armed = true;
        return 0;
    }
    return umask(mask);
}

static int injected_open(const char* path, int flags, ...) {
    va_list args;
    va_start(args, flags);
    const int mode = (flags & O_CREAT) != 0 ? va_arg(args, int) : 0;
    va_end(args);
    return must_fail("open") ? -1 : open(path, flags, mode);
}

static int injected_fcntl(int fd, int command, ...) {
    va_list args;
    va_start(args, command);
    void* argument = va_arg(args, void*);
    va_end(args);
    return must_fail("fcntl") ? -1 : fcntl(fd, command, argument);
}

// posix_spawn returns the error number.
static int injected_posix_spawn(pid_t* pid, const char* path,
                                const posix_spawn_file_actions_t* actions,
                                const posix_spawnattr_t* attributes, char* const argv[],
                                char* const envp[]) {
    return must_fail("posix_spawn") ? errno
                                    : posix_spawn(pid, path, actions, attributes, argv, envp);
}

// The system closes the descriptor also when close reports an error.
static int injected_close(int fd) {
    const bool fail = must_fail("close");
    const int result = close(fd);
    if (fail) {
        errno = fault_errno;
        return -1;
    }
    return result;
}

static char* injected_mkdtemp(char* path) {
    return must_fail("mkdtemp") ? NULL : mkdtemp(path);
}

static char* injected_getcwd(char* path, size_t size) {
    return must_fail("getcwd") ? NULL : getcwd(path, size);
}

#if defined(__APPLE__)
#define INTERPOSE_SECTION __attribute__((section("__DATA,__interpose")))
#else
#define INTERPOSE_SECTION
#endif

#define INTERPOSE(function)                                                        \
    __attribute__((used)) static struct {                                          \
        const void* replacement;                                                   \
        const void* original;                                                      \
    } interpose_##function INTERPOSE_SECTION = {(const void*)&injected_##function, \
                                                (const void*)&function};

#define FAULT(type, function, parameters, arguments)           \
    static type injected_##function parameters {               \
        return must_fail(#function) ? -1 : function arguments; \
    }                                                          \
    INTERPOSE(function)

INTERPOSE(umask)
INTERPOSE(open)
INTERPOSE(fcntl)
INTERPOSE(close)
INTERPOSE(posix_spawn)
INTERPOSE(mkdtemp)
INTERPOSE(getcwd)
FAULT(pid_t, fork, (void), ())
FAULT(int, pipe, (int fds[2]), (fds))
FAULT(int, dup, (int fd), (fd))
FAULT(int, dup2, (int from, int to), (from, to))
FAULT(int, chmod, (const char* path, mode_t mode), (path, mode))
FAULT(int, fchmod, (int fd, mode_t mode), (fd, mode))
FAULT(int, mkfifo, (const char* path, mode_t mode), (path, mode))
FAULT(int, mkstemp, (char* path), (path))
FAULT(int, unlink, (const char* path), (path))
FAULT(int, rename, (const char* from, const char* to), (from, to))
FAULT(int, fsync, (int fd), (fd))
FAULT(int, ftruncate, (int fd, off_t size), (fd, size))
FAULT(int, fstat, (int fd, struct stat* status), (fd, status))
FAULT(int, stat, (const char* path, struct stat* status), (path, status))
FAULT(off_t, lseek, (int fd, off_t offset, int origin), (fd, offset, origin))
FAULT(ssize_t, read, (int fd, void* data, size_t size), (fd, data, size))
FAULT(ssize_t, pread, (int fd, void* data, size_t size, off_t offset), (fd, data, size, offset))
FAULT(ssize_t, write, (int fd, const void* data, size_t size), (fd, data, size))
FAULT(int, poll, (struct pollfd * fds, nfds_t count, int timeout), (fds, count, timeout))
FAULT(pid_t, waitpid, (pid_t pid, int* status, int options), (pid, status, options))
FAULT(int, kill, (pid_t pid, int signal), (pid, signal))
FAULT(int, setpgid, (pid_t pid, pid_t group), (pid, group))
FAULT(int, tcsetpgrp, (int fd, pid_t group), (fd, group))
FAULT(int, tcgetattr, (int fd, struct termios* modes), (fd, modes))
FAULT(int, tcsetattr, (int fd, int when, const struct termios* modes), (fd, when, modes))
FAULT(int, posix_openpt, (int flags), (flags))
FAULT(int, grantpt, (int fd), (fd))
FAULT(int, chdir, (const char* path), (path))
FAULT(int, execve, (const char* path, char* const argv[], char* const envp[]), (path, argv, envp))
FAULT(int, getrlimit, (int resource, struct rlimit* limit), (resource, limit))
FAULT(int, setrlimit, (int resource, const struct rlimit* limit), (resource, limit))

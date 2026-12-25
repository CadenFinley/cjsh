/*
  terminal_contract_driver.c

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

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include "common.h"

#include "attr.h"
#include "bbcode.h"
#include "env.h"
#include "isocline.h"
#include "stringbuf.h"
#include "term.h"
#include "tty.h"

static volatile sig_atomic_t handled;
static volatile sig_atomic_t mask_ok;

static void catch_signal(int signum) {
    sigset_t mask;
    (void)sigprocmask(SIG_SETMASK, NULL, &mask);
    mask_ok = sigismember(&mask, SIGUSR1);
    handled = signum;
    (void)write(STDERR_FILENO, "HANDLED\n", 8);
}

static void catch_siginfo(int signum, siginfo_t* info, void* context) {
    (void)context;
    if (info != NULL && info->si_signo == signum) {
        catch_signal(signum);
    }
}

static bool matches_osc(const char* response, void* arg) {
    (void)arg;
    return strcmp(response, "4;0;rgb:ff/ff/ff") == 0;
}

static int write_terminal_styles(const char* palette) {
    if (setenv("COLORTERM", palette, 1) != 0 || unsetenv("NO_COLOR") != 0) {
        return 2;
    }
    ic_env_t* env = ic_get_env();
    term_t* term = env->term;
    term_start_raw(term);
    char header[32];
    (void)snprintf(header, sizeof(header), "STYLES:%d\n", term_get_color_bits(term));
    term_write(term, header);
    term_set_attr(term, bbcode_style(env->bbcode, "bold"));
    term_writeln(term, "style");
    term_color(term, color_from_ansi256(9));
    term_bgcolor(term, color_from_ansi256(12));
    term_writeln(term, "ansi");
    term_color(term, color_from_ansi256(1));
    term_bgcolor(term, color_from_ansi256(4));
    term_writeln(term, "basic");
    term_color(term, ic_rgb(0x123456));
    term_bgcolor(term, ic_rgb(0x654321));
    term_writeln(term, "rgb");
    term_underline_color(term, color_from_ansi256(9));
    term_underline_color(term, ic_rgb(0x123456));
    term_underline_color(term, color_from_ansi256(256));
    term_writeln(term, "underline-color");
    term_bold(term, true);
    term_italic(term, true);
    term_underline(term, true);
    term_reverse(term, true);
    term_writeln(term, "flags");
    term_bold(term, false);
    term_italic(term, false);
    term_underline(term, false);
    term_reverse(term, false);
    term_attr_reset(term);
    term_writeln(term, "reset");
    term_flush(term);
    term_end_raw(term, false);
    return 0;
}

static int write_styled_text(void) {
    if (setenv("COLORTERM", "truecolor", 1) != 0 || unsetenv("NO_COLOR") != 0) {
        return 2;
    }
    ic_env_t* env = ic_get_env();
    term_start_raw(env->term);
    term_writeln(env->term, "PRINT:");
    ic_style_def("compound", "ansi-sgr=\"1;31;44\"");
    bbcode_style_open(env->bbcode, "compound");
    bbcode_printf(env->bbcode, "%s=%d", "value", 17);
    bbcode_style_close(env->bbcode, NULL);
    ic_println(" plain");
    const char padded[] = "[width=\"6;right;.\"]ok[/]";
    if (bbcode_column_width(env->bbcode, padded) != 6) {
        return 1;
    }
    bbcode_print(env->bbcode, padded);
    ic_println("[ansi-sgr=\"3;4\"]both[/]");
    ic_println("[max-width=\"6;right;.;on\"]abcdefgh[/]");
    ic_println("[max-width=\"6;left;.;on\"]abcdefgh[/]");
    ic_println("[width=\"6;center;.\"]ok[/]");
    term_flush(env->term);
    term_end_raw(env->term, false);
    return 0;
}

static code_t decode_escape(tty_t* tty, const char* suffix) {
    if (!tty_replay_typeahead(tty, (const uint8_t*)suffix, strlen(suffix))) {
        return KEY_NONE;
    }
    return tty_read_esc(tty, 0, 0);
}

static int check_terminal_keys(void) {
    alloc_t memory = {malloc, realloc, free};
    tty_t* tty = tty_new(&memory, STDIN_FILENO);
    if (tty == NULL) {
        return 1;
    }
    const struct {
        const char* suffix;
        code_t key;
    } keys[] = {
        {"[2~", KEY_INS},
        {"[4~", KEY_END},
        {"[5~", KEY_PAGEUP},
        {"[6~", KEY_PAGEDOWN},
        {"[7~", KEY_HOME},
        {"[8~", KEY_END},
        {"[11~", KEY_F2},
        {"[16~", KEY_F5},
        {"[17~", KEY_F6},
        {"[24~", KEY_F12},
        {"[28~", KEY_F(15)},
        {"[34~", KEY_F(20)},
        {"[E", '5'},
        {"[L", KEY_INS},
        {"[1;1M", KEY_F1},
        {"[M", KEY_NONE},
        {"[N", KEY_F2},
        {"[O", KEY_EVENT_FOCUS_OUT},
        {"[P", KEY_F4},
        {"[Q", KEY_F5},
        {"[1;2R", KEY_F6 | KEY_MOD_SHIFT},
        {"[S", KEY_F7},
        {"[T", KEY_F8},
        {"[U", KEY_PAGEDOWN},
        {"[V", KEY_PAGEUP},
        {"[W", KEY_F11},
        {"[X", KEY_F12},
        {"[Y", KEY_END},
        {"[Z", KEY_TAB | KEY_MOD_SHIFT},
        {"OA", KEY_UP},
        {"OB", KEY_DOWN},
        {"OC", KEY_RIGHT},
        {"OD", KEY_LEFT},
        {"OE", '5'},
        {"OF", KEY_END},
        {"OH", KEY_HOME},
        {"OI", KEY_TAB},
        {"OM", KEY_LINEFEED},
        {"OT", KEY_F5},
        {"OU", KEY_F6},
        {"OV", KEY_F7},
        {"OW", KEY_F8},
        {"OX", KEY_F9},
        {"OY", KEY_F10},
        {"OZ", KEY_TAB | KEY_MOD_SHIFT},
        {"Oa", KEY_UP},
        {"Ob", KEY_DOWN},
        {"Oc", KEY_RIGHT},
        {"Od", KEY_LEFT},
        {"Oj", '*'},
        {"Ok", '+'},
        {"Ol", ','},
        {"Om", '-'},
        {"On", KEY_DEL},
        {"Oo", '/'},
        {"Op", KEY_INS},
        {"Oq", KEY_END},
        {"Or", KEY_DOWN},
        {"Os", KEY_PAGEDOWN},
        {"Ot", KEY_LEFT},
        {"Ou", '5'},
        {"Ov", KEY_RIGHT},
        {"Ow", KEY_HOME},
        {"Ox", KEY_UP},
        {"Oy", KEY_PAGEUP},
        {"[[P", KEY_F4},
        {"oC", KEY_RIGHT | KEY_MOD_CTRL},
        {"?P", KEY_F1},
        {"[I", KEY_EVENT_FOCUS_IN},
        {"[@", KEY_DEL},
        {"[3^", KEY_DEL | KEY_MOD_CTRL},
        {"[3$", KEY_DEL | KEY_MOD_SHIFT},
        {"[3@", KEY_DEL | KEY_MOD_SHIFT | KEY_MOD_CTRL},
        {"[a", KEY_UP | KEY_MOD_SHIFT},
        {"[5D", KEY_LEFT | KEY_MOD_CTRL},
        {"O2P", KEY_F1 | KEY_MOD_SHIFT},
        {"[1;9C", KEY_RIGHT | KEY_MOD_ALT},
        {"\x1b[D", KEY_LEFT | KEY_MOD_ALT},
        {"[233u", 233},
        {"[1114112u", KEY_NONE},
        {"[800~", KEY_NONE},
        {"[<", '[' | KEY_MOD_ALT},
        {"[2", KEY_NONE},
        {"[1;", KEY_NONE},
        {"]title\x07", KEY_NONE},
        {"]title\x1b\\", KEY_NONE},
    };
    bool ok = true;
    uint8_t pending = 0;
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        const code_t actual = decode_escape(tty, keys[i].suffix);
        if (actual != keys[i].key) {
            (void)fprintf(stderr, "Key %zu: expected %u, got %u\n", i, (unsigned)keys[i].key,
                          (unsigned)actual);
            ok = false;
        }
        (void)tty_discard_pushback(tty);
    }

    const struct {
        const char* suffix;
        code_t key;
        tty_mouse_action_t action;
        code_t modifiers;
    } mouse[] = {
        {"[M\x20\x24\x27", KEY_EVENT_MOUSE_OTHER, TTY_MOUSE_ACTION_LEFT_PRESS, 0},
        {"[M\x23\x24\x27", KEY_EVENT_MOUSE_OTHER, TTY_MOUSE_ACTION_LEFT_RELEASE, 0},
        {"[<0;4;7m", KEY_EVENT_MOUSE_OTHER, TTY_MOUSE_ACTION_LEFT_RELEASE, 0},
        {"[<32;4;7M", KEY_EVENT_MOUSE_OTHER, TTY_MOUSE_ACTION_LEFT_DRAG, 0},
        {"[<35;4;7M", KEY_EVENT_MOUSE_OTHER, TTY_MOUSE_ACTION_OTHER, 0},
        {"[<92;4;7M", KEY_EVENT_MOUSE_WHEEL_UP, TTY_MOUSE_ACTION_WHEEL_UP,
         KEY_MOD_SHIFT | KEY_MOD_ALT | KEY_MOD_CTRL},
        {"[<65;4;7M", KEY_EVENT_MOUSE_WHEEL_DOWN, TTY_MOUSE_ACTION_WHEEL_DOWN, 0},
        {"[<66;4;7M", KEY_EVENT_MOUSE_OTHER, TTY_MOUSE_ACTION_OTHER, 0},
    };
    for (size_t i = 0; i < sizeof(mouse) / sizeof(mouse[0]); i++) {
        const code_t actual = decode_escape(tty, mouse[i].suffix);
        tty_mouse_event_t event;
        if (actual != (mouse[i].key | mouse[i].modifiers) ||
            !tty_get_last_mouse_event(tty, &event) || event.action != mouse[i].action ||
            event.column != 4 || event.row != 7 || event.modifiers != mouse[i].modifiers) {
            (void)fprintf(stderr, "Mouse event %zu differs from expected\n", i);
            ok = false;
        }
    }
    if (decode_escape(tty, "O\x1b") != ('O' | KEY_MOD_ALT) || !tty_cpop(tty, &pending) ||
        pending != KEY_ESC) {
        (void)fprintf(stderr, "Alt+O consumed the next escape byte\n");
        ok = false;
    }
    const uint8_t multibyte[] = {0xCE, 0xBB};
    code_t decoded = KEY_NONE;
    const bool unicode_read = tty_replay_typeahead(tty, multibyte, sizeof(multibyte)) &&
                              tty_read_timeout(tty, 0, &decoded) && decoded == 0x03BB;
    const uint8_t malformed[] = {0xC2, 'A'};
    const bool malformed_read = tty_replay_typeahead(tty, malformed, sizeof(malformed)) &&
                                tty_read_timeout(tty, 0, &decoded) &&
                                decoded == (code_t)unicode_from_raw(0xC2) &&
                                tty_read_timeout(tty, 0, &decoded) && decoded == 'A';
    if (!unicode_read || !malformed_read) {
        (void)fprintf(stderr, "UTF-8 input did not preserve decoded and trailing keys\n");
        ok = false;
    }
    tty_free(tty);
    (void)printf("KEYS:%d\n", ok);
    (void)printf("UTF8:%d\n", unicode_read && malformed_read);
    return ok ? 0 : 1;
}

static int check_terminal_attributes(void) {
    const char indexed[] = "\x1b[1;3;4;7;38;5;1;48;5;12;58;5;10m";
    const attr_t indexed_attr = attr_from_esc_sgr(indexed, sizeof(indexed) - 1);
    const char rgb[] = "\x1b[38:2:18:52:86;48;2;101;67;33;58;2;1;2;300m";
    const attr_t rgb_attr = attr_from_esc_sgr(rgb, sizeof(rgb) - 1);
    const char reset[] = "\x1b[22;23;24;27;39;49;59m";
    const attr_t reset_attr = attr_from_esc_sgr(reset, sizeof(reset) - 1);
    const char basic[] = "\x1b[34;42m";
    const attr_t basic_attr = attr_from_esc_sgr(basic, sizeof(basic) - 1);
    const char bright[] = "\x1b[95;106m";
    const attr_t bright_attr = attr_from_esc_sgr(bright, sizeof(bright) - 1);
    const char ignored[] = "\x1b[999m";
    const char overflow[] = "\x1b[99999999999999999999;31m";

    bool ok = indexed_attr.x.color == IC_ANSI_MAROON && indexed_attr.x.bgcolor == IC_ANSI_BLUE &&
              indexed_attr.x.underline_color == IC_ANSI_LIME && indexed_attr.x.bold == IC_ON &&
              indexed_attr.x.italic == IC_ON && indexed_attr.x.underline == IC_ON &&
              indexed_attr.x.reverse == IC_ON && rgb_attr.x.color == IC_RGB(0x123456) &&
              rgb_attr.x.bgcolor == IC_RGB(0x654321) &&
              rgb_attr.x.underline_color == IC_RGB(0x0102ff) &&
              attr_is_eq(attr_update_with(indexed_attr, reset_attr), attr_default()) &&
              basic_attr.x.color == IC_ANSI_NAVY && basic_attr.x.bgcolor == IC_ANSI_GREEN &&
              bright_attr.x.color == IC_ANSI_MAGENTA && bright_attr.x.bgcolor == IC_ANSI_CYAN &&
              attr_is_eq(attr_from_esc_sgr("\x1b[m", 3), attr_default()) &&
              attr_is_none(attr_from_esc_sgr(ignored, sizeof(ignored) - 1)) &&
              attr_from_esc_sgr(overflow, sizeof(overflow) - 1).x.color == IC_ANSI_MAROON &&
              attr_is_none(attr_from_esc_sgr("\x1b[31", 4)) && attr_is_none(attr_from_sgr(NULL, 0));
    if (!ok) {
        (void)fprintf(stderr, "Parsed terminal attributes differ from expected\n");
    }

    alloc_t memory = {malloc, realloc, free};
    attrbuf_t* attrs = attrbuf_new(&memory);
    stringbuf_t* text = sbuf_new(&memory);
    if (attrs == NULL || text == NULL) {
        attrbuf_free(attrs);
        sbuf_free(text);
        return 1;
    }
    const ssize_t length = attrbuf_append_n(text, attrs, "abc", 3, basic_attr);
    attrbuf_brace_skip_at_set(attrs, 1);
    attrbuf_insert_at(attrs, 1, 2, bright_attr);
    attrbuf_update_at(attrs, 0, 1, indexed_attr);
    attrbuf_insert_at(attrs, -1, 1, basic_attr);
    attrbuf_delete_at(attrs, 4, 100);
    const attr_t* entries = attrbuf_attrs(attrs, 4);
    if (length != 3 || attrbuf_len(attrs) != 4 || !attr_is_eq(entries[0], indexed_attr) ||
        !attr_is_eq(entries[1], bright_attr) || !attr_is_eq(entries[2], bright_attr) ||
        !attr_is_eq(entries[3], basic_attr) || !attrbuf_brace_skip_at(attrs, 3) ||
        attrbuf_brace_skip_at(attrs, 1) || !attr_is_none(attrbuf_attr_at(attrs, 4))) {
        (void)fprintf(stderr, "Editing attributes did not preserve styles and brace flags\n");
        ok = false;
    }
    attrbuf_clear(attrs);
    ok = attrbuf_len(attrs) == 0 && ok;
    attrbuf_free(attrs);
    sbuf_free(text);
    (void)printf("ATTRIBUTES:%d\n", ok);
    return ok ? 0 : 1;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        return 2;
    }
    const char* scenario = argv[1];
    if (strcmp(scenario, "dimensions") == 0) {
        term_t* term = ic_get_env()->term;
        printf("%zd x %zd\n", term_get_width(term), term_get_height(term));
        return 0;
    }
    if (strcmp(scenario, "styles") == 0 && argc == 3) {
        return write_terminal_styles(argv[2]);
    }
    if (strcmp(scenario, "print") == 0) {
        return write_styled_text();
    }
    if (strcmp(scenario, "keys") == 0) {
        return check_terminal_keys();
    }
    if (strcmp(scenario, "attributes") == 0) {
        return check_terminal_attributes();
    }
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    sigemptyset(&action.sa_mask);
    sigaddset(&action.sa_mask, SIGUSR1);
    action.sa_handler = SIG_DFL;
    if (strcmp(scenario, "ignore") == 0) {
        action.sa_handler = SIG_IGN;
    } else if (strcmp(scenario, "custom") == 0 || strcmp(scenario, "reset") == 0) {
        action.sa_handler = catch_signal;
        if (strcmp(scenario, "reset") == 0) {
            action.sa_flags = SA_RESETHAND;
        }
    } else if (strcmp(scenario, "siginfo") == 0) {
        action.sa_sigaction = catch_siginfo;
        action.sa_flags = SA_SIGINFO;
    }
    const int signals[] = {SIGINT, SIGTERM, SIGHUP};
    for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); ++i) {
        (void)sigaction(signals[i], &action, NULL);
    }
    if (strcmp(scenario, "reset") == 0) {
        struct sigaction observed;
        (void)sigaction(SIGINT, NULL, &observed);
        // Darwin applies SA_RESETHAND but omits it from the returned action,
        // so libraries cannot discover it when wrapping an existing handler.
        if ((observed.sa_flags & SA_RESETHAND) == 0) {
            (void)printf("UNREPORTED_RESETHAND\nSIGNAL_READY\n");
            (void)fflush(stdout);
            // Wait for the peer to consume the skip marker before closing the
            // PTY: Darwin can discard queued output when the last slave closes.
            (void)getchar();
            return 77;
        }
    }

    alloc_t memory = {malloc, realloc, free};
    tty_t* tty = tty_new(&memory, STDIN_FILENO);
    if (tty == NULL) {
        return 3;
    }
    // Allow the Python PTY peer to be scheduled between query and response on
    // busy CI runners. Incomplete escape sequences still time out promptly.
    tty_set_esc_delay(tty, 1000, 100);
    if (strcmp(scenario, "background") == 0) {
        if (!tty_start_raw(tty)) {
            return 6;
        }
        (void)signal(SIGTTOU, SIG_IGN);
        int release_pipe[2];
        if (pipe(release_pipe) != 0) {
            return 7;
        }
        const pid_t helper = fork();
        if (helper < 0) {
            return 8;
        }
        if (helper == 0) {
            (void)close(release_pipe[1]);
            (void)setpgid(0, 0);
            char byte;
            while (read(release_pipe[0], &byte, 1) < 0 && errno == EINTR) {
            }
            _exit(0);
        }
        (void)close(release_pipe[0]);
        (void)setpgid(helper, helper);
        struct termios cooked;
        if (tcgetattr(STDIN_FILENO, &cooked) != 0) {
            return 11;
        }
        cooked.c_lflag |= ICANON | ECHO;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &cooked) != 0 ||
            tcsetpgrp(STDIN_FILENO, helper) != 0) {
            return 12;
        }
        (void)write(STDERR_FILENO, "BACKGROUND_READY\n", 17);
        (void)raise(SIGSTOP);
        struct termios resumed;
        const int modes_ok = tcgetattr(STDIN_FILENO, &resumed) == 0 &&
                             (resumed.c_lflag & (ICANON | ECHO)) == (ICANON | ECHO);
        const int owner_ok = tcgetpgrp(STDIN_FILENO) == helper;
        (void)printf("BACKGROUND:%d:%d\n", modes_ok, owner_ok);
        (void)fflush(stdout);
        (void)tcsetpgrp(STDIN_FILENO, getpgrp());
        (void)close(release_pipe[1]);
        (void)waitpid(helper, NULL, 0);
        tty_free(tty);
        return modes_ok && owner_ok ? 0 : 13;
    } else if (strcmp(scenario, "query") == 0 || strcmp(scenario, "osc") == 0 ||
               strcmp(scenario, "osc-late") == 0) {
        term_t* term = term_new(&memory, tty, true, true, STDOUT_FILENO);
        if (term == NULL) {
            return 4;
        }
        (void)tty_start_raw(tty);
        (void)write(STDERR_FILENO, "QUERY_READY\n", 12);
        ssize_t row = 0, column = 0;
        bool matched;
        if (strcmp(scenario, "osc") == 0 || strcmp(scenario, "osc-late") == 0) {
            char response[128];
            (void)write(STDOUT_FILENO, "\x1b]4;0;?\x07", 8);
            matched = tty_read_esc_response_with_timeout(
                tty, ']', true, response, sizeof(response), matches_osc, NULL,
                strcmp(scenario, "osc-late") == 0 ? 40 : -1);
        } else {
            matched = term_query_cursor_pos(term, &row, &column);
        }
        (void)printf("QUERY:%d:%zd:%zd\n", matched, row, column);
        (void)fflush(stdout);
        if (strcmp(scenario, "osc-late") == 0) {
            const code_t key = tty_read(tty);
            (void)printf("LATE_KEY:%u\n", (unsigned)key);
        }
        long length = 0;
        if (argc > 2) {
            char* end = NULL;
            errno = 0;
            length = strtol(argv[2], &end, 10);
            if (errno != 0 || end == argv[2] || *end != '\0' || length < 0 || length > INT_MAX) {
                return 2;
            }
        }
        for (int i = 0; i < length; ++i) {
            uint8_t c = 0;
            if (!tty_readc_noblock(tty, &c, 1000)) {
                return 5;
            }
            (void)printf("%02x", (unsigned)c);
        }
        (void)printf("\nREPLAY_DONE\n");
        term_free(term);
    } else {
        (void)tty_start_raw(tty);
        if (strcmp(scenario, "fork-signal") == 0) {
            const pid_t child = fork();
            if (child == 0) {
                (void)raise(SIGINT);
                _exit(1);
            }
            int child_status = 0;
            if (child < 0 || waitpid(child, &child_status, 0) != child ||
                !WIFSIGNALED(child_status) || WTERMSIG(child_status) != SIGINT) {
                tty_free(tty);
                return 7;
            }
        }
        (void)write(STDERR_FILENO, "SIGNAL_READY\n", 13);
        while (tty_read(tty) != KEY_ENTER) {
        }
        (void)printf("HANDLER:%d:%d\n", (int)handled, (int)mask_ok);
    }
    tty_free(tty);
    struct sigaction restored;
    (void)sigaction(SIGINT, NULL, &restored);
    const bool restore_ok =
        strcmp(scenario, "reset") == 0
            ? restored.sa_handler == SIG_DFL
            : ((restored.sa_flags & SA_SIGINFO) == (action.sa_flags & SA_SIGINFO) &&
               restored.sa_handler == action.sa_handler &&
               sigismember(&restored.sa_mask, SIGUSR1) == 1);
    (void)printf("RESTORED:%d\n", restore_ok);
    return restore_ok ? 0 : 6;
}

/*
  isocline_readline.c

  This file is part of isocline

  MIT License

  Copyright (c) 2026 Caden Finley
  Copyright (c) 2021 Daan Leijen
  Largely modified for CJ's Shell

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

// Strict C11 hides pselect() and the signal mask functions on glibc.
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bbcode.h"
#include "common.h"
#include "completions.h"
#include "env.h"
#include "env_internal.h"
#include "isocline.h"
#include "isocline_typeahead.h"
#include "keycodes.h"
#include "stringbuf.h"
#include "term.h"
#include "tty.h"

// Ask the shell if the plain read continues. The shell gives a stop event or an interrupt
// event through ic_push_key_event(), as it does for the editor.
static ic_readline_disposition_t plain_read_event(ic_env_t* env) {
    ic_keycode_t event = KEY_NONE;
    if (env->readline_event_callback != NULL) {
        env->plain_read_event = &event;
        env->readline_event_callback(env->readline_event_arg);
        env->plain_read_event = NULL;
    }
    if (event == IC_KEY_EVENT_STOP) {
        return IC_READLINE_DISPOSITION_STOP;
    }
    if (event == IC_KEY_EVENT_INTERRUPT) {
        return IC_READLINE_DISPOSITION_INTERRUPT;
    }
    return IC_READLINE_DISPOSITION_SUBMIT;
}

// Read a block from a FIFO without a wait. Return -1 when there is no input, or no FIFO.
// macOS reports the end of a FIFO to pselect() only one time, and a command can take that report.
// A read still returns 0 then. Commands share the descriptor, so its flags change only here.
static ssize_t plain_read_fifo(ic_env_t* env) {
    struct stat status;
    const int flags = fcntl(STDIN_FILENO, F_GETFL);
    if (flags < 0 || fstat(STDIN_FILENO, &status) != 0 || !S_ISFIFO(status.st_mode) ||
        fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) != 0) {
        return -1;
    }
    const ssize_t count = read(STDIN_FILENO, env->plain_input, sizeof(env->plain_input));
    (void)fcntl(STDIN_FILENO, F_SETFL, flags);
    return count;
}

// Wait for input, and read a block of it. The caller blocks all signals. Only pselect() and read()
// use the WAITING mask, so a signal that comes after the event check ends the wait.
static ic_readline_disposition_t plain_read_block(ic_env_t* env, const sigset_t* waiting) {
    const ic_readline_disposition_t disposition = plain_read_event(env);
    if (disposition != IC_READLINE_DISPOSITION_SUBMIT) {
        return disposition;
    }
    ssize_t count = plain_read_fifo(env);
    bool ended = (count == 0);
    if (count < 0) {
        fd_set input;
        FD_ZERO(&input);
        FD_SET(STDIN_FILENO, &input);
        if (pselect(STDIN_FILENO + 1, &input, NULL, NULL, NULL, waiting) < 0 && errno == EINTR) {
            return IC_READLINE_DISPOSITION_SUBMIT;
        }
        // Another process can take the input after the wait. A signal must end the read then.
        sigset_t blocked;
        (void)pthread_sigmask(SIG_SETMASK, waiting, &blocked);
        count = read(STDIN_FILENO, env->plain_input, sizeof(env->plain_input));
        ended = (count == 0 || (count < 0 && errno != EINTR));
        (void)pthread_sigmask(SIG_SETMASK, &blocked, NULL);
    }
    env->plain_input_next = 0;
    env->plain_input_length = (count > 0 ? count : 0);
    return ended ? IC_READLINE_DISPOSITION_EOF : IC_READLINE_DISPOSITION_SUBMIT;
}

// Read one line without the editor. The result is the line, the token of an interrupt or
// of the end of the input, or NULL.
static char* ic_getline(ic_env_t* env, ic_readline_disposition_t* disposition) {
    stringbuf_t* sb = sbuf_new(env->mem);
    sigset_t blocked;
    sigset_t previous;
    (void)sigfillset(&blocked);
    (void)pthread_sigmask(SIG_SETMASK, &blocked, &previous);
    // The event callback prints job notices. Hold SIGCHLD, so that no notice splits the line.
    sigset_t waiting = previous;
    (void)sigaddset(&waiting, SIGCHLD);
    // The shell can hold an event that came before this read, as it can for the editor.
    *disposition = plain_read_event(env);
    while (*disposition == IC_READLINE_DISPOSITION_SUBMIT) {
        if (env->plain_input_next == env->plain_input_length) {
            *disposition = plain_read_block(env, &waiting);
            continue;
        }
        const char c = env->plain_input[env->plain_input_next++];
        if (c == '\n') {
            break;
        }
        (void)sbuf_append_char(sb, c);
    }
    (void)pthread_sigmask(SIG_SETMASK, &previous, NULL);
    // The end of the input submits a partial line. It is not permanent on a terminal, so the
    // next read asks again.
    if (*disposition == IC_READLINE_DISPOSITION_EOF && sbuf_len(sb) > 0) {
        *disposition = IC_READLINE_DISPOSITION_SUBMIT;
    }
    if (*disposition == IC_READLINE_DISPOSITION_SUBMIT) {
        char* line = sbuf_free_dup(sb);
        if (line == NULL) {
            *disposition = IC_READLINE_DISPOSITION_ERROR;
        }
        return line;
    }
    sbuf_free(sb);
    if (*disposition == IC_READLINE_DISPOSITION_STOP) {
        return NULL;
    }
    return mem_strdup(env->mem, *disposition == IC_READLINE_DISPOSITION_EOF
                                    ? IC_READLINE_TOKEN_CTRL_D
                                    : IC_READLINE_TOKEN_CTRL_C);
}

static ic_readline_result_t ic_readline_with_status_impl(const char* prompt_text,
                                                         const char* inline_right_text,
                                                         const char* initial_input,
                                                         size_t initial_cursor_pos,
                                                         bool initial_cursor_pos_set) {
    ic_readline_result_t result = {
        .input = NULL,
        .disposition = IC_READLINE_DISPOSITION_ERROR,
        .tty_active = false,
        .tty_lost = false,
        .cursor_pos = 0,
    };

    ic_env_t* env = ic_get_env();
    if (env == NULL) {
        return result;
    }

    env->last_readline_disposition = IC_READLINE_DISPOSITION_ERROR;
    env->last_readline_cursor_pos = 0;
    result.tty_active = (env->tty != NULL);
    result.tty_lost = (env->tty != NULL && tty_lost_terminal(env->tty));

    if (!env->noedit) {
        const char* effective_initial_input = initial_input;
        bool using_typeahead_initial_input = false;

        if (effective_initial_input == NULL) {
            ic_typeahead_prepare_for_readline(env);
            effective_initial_input = ic_typeahead_pending_initial_input(env);
            using_typeahead_initial_input = (effective_initial_input != NULL);
        }

        if (effective_initial_input != NULL) {
            ic_env_set_initial_input(env, effective_initial_input, initial_cursor_pos,
                                     initial_cursor_pos_set && !using_typeahead_initial_input);
        }

        result.input = ic_editline(env, prompt_text, inline_right_text);

        ic_env_clear_initial_input(env);
        if (using_typeahead_initial_input) {
            ic_typeahead_clear();
        }

        result.disposition = env->last_readline_disposition;
        result.cursor_pos = env->last_readline_cursor_pos;
        if (result.disposition != IC_READLINE_DISPOSITION_SUBMIT) {
            ic_term_abort_input_region(env);
        }
        result.tty_lost = (env->tty != NULL && tty_lost_terminal(env->tty));
        return result;
    }

    if (env->tty != NULL && env->term != NULL) {
        term_start_raw(env->term);
        ic_term_mark_prompt_start(env, false);
        if (prompt_text != NULL) {
            term_write(env->term, prompt_text);
        }
        term_write(env->term, env->prompt_marker);
        ic_term_mark_input_start(env);
        term_flush(env->term);
        term_end_raw(env->term, false);
    }

    result.input = ic_getline(env, &result.disposition);
    // The editor asks the shell if a command is complete, and adds a line when it is not.
    // Without the editor, read the next lines here. The continuation marker is their prompt.
    while (env->continuation_check_callback != NULL &&
           result.disposition == IC_READLINE_DISPOSITION_SUBMIT &&
           !env->continuation_check_callback(result.input, env->continuation_check_arg)) {
        if (env->tty != NULL && env->term != NULL) {
            term_start_raw(env->term);
            term_write(env->term,
                       env->cprompt_marker != NULL ? env->cprompt_marker : env->prompt_marker);
            term_flush(env->term);
            term_end_raw(env->term, false);
        }
        ic_readline_disposition_t next_disposition;
        char* next = ic_getline(env, &next_disposition);
        if (next_disposition == IC_READLINE_DISPOSITION_INTERRUPT ||
            next_disposition == IC_READLINE_DISPOSITION_STOP) {
            // An interrupt or a stop drops the incomplete command.
            mem_free(env->mem, result.input);
            result.input = next;
            result.disposition = next_disposition;
            break;
        }
        if (next_disposition != IC_READLINE_DISPOSITION_SUBMIT) {
            // The input ended. The shell reports the incomplete command.
            mem_free(env->mem, next);
            break;
        }
        stringbuf_t* joined = sbuf_new(env->mem);
        if (joined == NULL) {
            mem_free(env->mem, next);
            break;
        }
        (void)sbuf_append(joined, result.input);
        (void)sbuf_append_char(joined, '\n');
        (void)sbuf_append(joined, next);
        mem_free(env->mem, result.input);
        mem_free(env->mem, next);
        result.input = sbuf_free_dup(joined);
        if (result.input == NULL) {
            result.disposition = IC_READLINE_DISPOSITION_ERROR;
        }
    }
    if (result.disposition == IC_READLINE_DISPOSITION_INTERRUPT && env->tty != NULL &&
        env->term != NULL) {
        // The terminal shows the interrupt character and stays on the line of the prompt.
        term_start_raw(env->term);
        term_write(env->term, "\n");
        term_flush(env->term);
        term_end_raw(env->term, false);
    }
    result.cursor_pos = (result.input == NULL ? 0 : to_size_t(ic_strlen(result.input)));
    if (result.disposition != IC_READLINE_DISPOSITION_SUBMIT) {
        ic_term_abort_input_region(env);
    }
    env->last_readline_disposition = result.disposition;
    result.tty_lost = (env->tty != NULL && tty_lost_terminal(env->tty));
    return result;
}

ic_public ic_readline_result_t ic_readline_with_status(const char* prompt_text,
                                                       const char* inline_right_text,
                                                       const char* initial_input) {
    return ic_readline_with_status_impl(prompt_text, inline_right_text, initial_input, 0, false);
}

ic_public ic_readline_result_t ic_readline_with_status_at_cursor(const char* prompt_text,
                                                                 const char* inline_right_text,
                                                                 const char* initial_input,
                                                                 size_t initial_cursor_pos) {
    return ic_readline_with_status_impl(prompt_text, inline_right_text, initial_input,
                                        initial_cursor_pos, true);
}

ic_public void ic_print_prompt(const char* prompt_text, bool continuation_line) {
    ic_env_t* env = ic_get_env();
    if (env == NULL || env->term == NULL || env->bbcode == NULL) {
        return;
    }

    term_start_raw(env->term);
    ic_term_mark_prompt_start(env, continuation_line);

    const char* text = (prompt_text != NULL ? prompt_text : "");

    bbcode_style_open(env->bbcode, "ic-prompt");

    if (!continuation_line) {
        bbcode_print(env->bbcode, text);
    } else {
        ic_emit_continuation_indent(env, text);
    }

    bbcode_print(env->bbcode, (continuation_line ? env->cprompt_marker : env->prompt_marker));

    bbcode_style_close(env->bbcode);
    ic_term_mark_input_start(env);
    term_flush(env->term);
}

ic_public char* ic_readline_ex(const char* prompt_text, ic_completer_fun_t* completer,
                               void* completer_arg, ic_highlight_fun_t* highlighter,
                               void* highlighter_arg) {
    ic_env_t* env = ic_get_env();
    if (env == NULL) {
        return NULL;
    }
    ic_completer_fun_t* prev_completer;
    void* prev_completer_arg;
    completions_get_completer(env->completions, &prev_completer, &prev_completer_arg);
    ic_highlight_fun_t* prev_highlighter = env->highlighter;
    void* prev_highlighter_arg = env->highlighter_arg;
    if (completer != NULL) {
        ic_set_default_completer(completer, completer_arg);
    }
    if (highlighter != NULL) {
        ic_set_default_highlighter(highlighter, highlighter_arg);
    }
    char* res = ic_readline_with_status_impl(prompt_text, NULL, "", 0, false).input;
    ic_set_default_completer(prev_completer, prev_completer_arg);
    ic_set_default_highlighter(prev_highlighter, prev_highlighter_arg);
    return res;
}

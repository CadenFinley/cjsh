/*
  test_allocation_failures.c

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

// Run each edit session two times for each allocation that it makes. In the first run, only that
// allocation fails. In the second run, all later allocations fail too. The editor must survive
// the failures, and the next session must give the correct line.

#define _XOPEN_SOURCE 700  // posix_openpt, grantpt, unlockpt and ptsname
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif

#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "common.h"
#include "env.h"
#include "isocline.h"
#include "keybindings.h"
#include "keycodes.h"
#include "tty.h"

static ic_malloc_fun_t* real_malloc;
static ic_realloc_fun_t* real_realloc;
static long allocation_count;
static long failing_allocation;
static bool all_later_fail;

static bool allocation_fails(void) {
    ++allocation_count;
    return failing_allocation > 0 && (allocation_count == failing_allocation ||
                                      (all_later_fail && allocation_count > failing_allocation));
}

static void* checked_malloc(size_t size) {
    return allocation_fails() ? NULL : real_malloc(size);
}

static void* checked_realloc(void* block, size_t size) {
    return allocation_fails() ? NULL : real_realloc(block, size);
}

static bool open_terminal(int* primary) {
    *primary = posix_openpt(O_RDWR | O_NOCTTY);
    if (*primary < 0 || grantpt(*primary) != 0 || unlockpt(*primary) != 0) {
        return false;
    }
    const char* name = ptsname(*primary);
    const int secondary = (name == NULL ? -1 : open(name, O_RDWR | O_NOCTTY));
    const struct winsize size = {.ws_row = 24, .ws_col = 60};
    return secondary >= 0 && ioctl(secondary, TIOCSWINSZ, &size) == 0 &&
           dup2(secondary, STDIN_FILENO) >= 0 && dup2(secondary, STDOUT_FILENO) >= 0;
}

static void* discard_output(void* arg) {
    char buffer[4096];
    while (read(*(const int*)arg, buffer, sizeof(buffer)) > 0) {
    }
    return NULL;
}

static void complete_words(ic_completion_env_t* cenv, const char* prefix) {
    static const char* const words[] = {"alpha", "alphabet", "almond", "alto two", "always"};
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
        if (ic_istarts_with(words[i], prefix) &&
            !ic_add_completion_prim_with_source(cenv, words[i], words[i], "a word", "test",
                                                (long)strlen(prefix), 0)) {
            return;
        }
    }
}

static void completer(ic_completion_env_t* cenv, const char* prefix) {
    ic_complete_word(cenv, prefix, complete_words, NULL);
}

static void highlighter(ic_highlight_env_t* henv, const char* input, void* arg) {
    (void)arg;
    ic_highlight(henv, 0, (long)strcspn(input, " "), "ic-info");
}

static const char* status_message(const char* input, void* arg) {
    (void)arg;
    return input[0] == '\0' ? NULL : "[b]status[/b]";
}

static bool show_menu(ic_keycode_t key, void* arg) {
    (void)arg;
    static const ic_menu_item_t items[] = {
        {"first item", "the first", "one"},
        {"second item", "the second\nwith two lines", "two"},
        {"third item", NULL, NULL},
    };
    size_t selected = 0;
    if (key == IC_KEY_F3 && ic_show_menu("pick: ", items, 3, &selected)) {
        (void)ic_set_buffer(items[selected].label);
    }
    return true;
}

static void complete_files(ic_completion_env_t* cenv, const char* prefix) {
    ic_complete_filename(cenv, prefix, '/', NULL, NULL);
}

static void complete_numbers(ic_completion_env_t* cenv, const char* prefix) {
    char number[8];
    for (int i = 100; i < 130; ++i) {
        (void)snprintf(number, sizeof(number), "%d", i);
        if (ic_starts_with(number, prefix) &&
            !ic_add_completion_prim_with_source(cenv, number, number, NULL, "number",
                                                (long)strlen(prefix), 0)) {
            return;
        }
    }
}

static bool run_loop_request(ic_keycode_t key, void* arg) {
    (void)arg;
    switch (key) {
        case IC_KEY_F3:
            return ic_queue_notification("a notification");
        case IC_KEY_F4:
            return ic_current_loop_advance_with_prompt("next", "[b]old[/b]", "old right");
        case IC_KEY_F5:
            return ic_current_loop_reset("new text", "new prompt", "new right");
        default:
            ic_notify_resize();
            return ic_push_key_event(IC_KEY_EVENT_RESIZE);
    }
}

static bool run_palette_entry(const ic_command_palette_entry_t* entry, void* arg) {
    (void)arg;
    return ic_set_buffer(entry->id);
}

static char directory[] = "cjsh-allocation.XXXXXX";
static const char* right_prompt;
static const char* initial_input;

static void prepare_history(void) {
    static const ic_history_metadata_t metadata[] = {
        {"timestamp", "0"}, {"frequency", "0"}, {"exit", "1"}, {"directory", "/tmp"}};
    ic_set_history("history", 50);
    ic_history_clear();
    ic_history_add("echo oldest");
    ic_history_add_with_metadata("printf 'two\nlines' argument", metadata, 4);
    ic_history_add("ls -l /tmp");
    ic_history_add("echo newest");
}

static void prepare_defaults(void) {
    ic_env_t* env = ic_get_env();
    ic_set_history(NULL, 0);
    ic_reset_key_bindings();
    ic_clear_abbreviations();
    ic_clear_command_palette_entries();
    ic_set_default_completer(completer, NULL);
    ic_set_default_highlighter(highlighter, NULL);
    ic_set_status_message_callback(NULL, NULL);
    ic_set_check_for_continuation_or_return_callback(NULL, NULL);
    ic_set_unhandled_key_handler(show_menu, NULL);
    (void)ic_bind_key(IC_KEY_F3, IC_KEY_ACTION_RUNOFF);
    (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_DISABLED);
    (void)ic_set_status_hint_mode(IC_STATUS_HINT_NORMAL);
    (void)ic_enable_vi_mode(false);
    (void)ic_enable_multiline(true);
    (void)ic_enable_line_numbers(false);
    (void)ic_enable_visible_whitespace(false);
    (void)ic_enable_word_wrap(false);
    (void)ic_enable_completion_auto_menu(false);
    (void)ic_enable_spell_correct(false);
    (void)ic_enable_spell_correct_on_enter(false);
    (void)ic_enable_history_tag_expansion(false);
    (void)ic_enable_history_directory(false);
    (void)ic_set_history_directory(NULL);
    (void)ic_set_idle_timeout(2000);
    ic_set_prompt_marker("> ", ">> ");
    env->history_search_sort = IC_HISTORY_SEARCH_SORT_RECENT;
    right_prompt = NULL;
    initial_input = NULL;
}

static bool needs_more_input(const char* input, void* arg) {
    (void)arg;
    const size_t length = strlen(input);
    return length == 0 || input[length - 1] != '\\';
}

static void prepare_lines(void) {
    ic_set_status_message_callback(status_message, NULL);
    ic_set_check_for_continuation_or_return_callback(needs_more_input, NULL);
    (void)ic_set_status_hint_mode(IC_STATUS_HINT_PERSISTENT);
    (void)ic_enable_line_numbers(true);
    (void)ic_enable_visible_whitespace(true);
    (void)ic_enable_word_wrap(true);
    right_prompt = "[i]right[/i]";
    initial_input = "one  two (three) {four} five six seven eight nine ten eleven twelve thirteen";
}

static void prepare_auto_menu(void) {
    (void)ic_enable_completion_auto_menu(true);
    (void)ic_enable_completion_preview(true);
    (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_SIMPLE);
}

static void prepare_words(void) {
    (void)ic_enable_spell_correct(true);
    (void)ic_enable_spell_correct_on_enter(true);
    (void)ic_add_abbreviation("ll", "ls -l");
}

static void prepare_vi(void) {
    prepare_history();
    (void)ic_enable_vi_mode(true);
}

static void prepare_palette(void) {
    static const ic_command_palette_entry_t entries[] = {
        {"snippet", "Insert snippet", "adds text", "text"},
        {NULL, "Second entry", "two\nlines", NULL},
    };
    (void)ic_set_command_palette_entries(entries, 2);
    ic_set_command_palette_entry_handler(run_palette_entry, NULL);
}

static void prepare_files(void) {
    ic_set_default_completer(complete_files, NULL);
}

static void prepare_long_menu(void) {
    ic_set_default_completer(complete_numbers, NULL);
    (void)ic_enable_scrollbars(true);
    (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_SIMPLE);
}

static void prepare_loop_requests(void) {
    ic_set_unhandled_key_handler(run_loop_request, NULL);
    static const ic_keycode_t keys[] = {IC_KEY_F3, IC_KEY_F4, IC_KEY_F5, IC_KEY_F6};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
        (void)ic_bind_key(keys[i], IC_KEY_ACTION_RUNOFF);
    }
}

static bool count_entry(const ic_history_record_view_t* record, void* arg) {
    (void)record;
    ++*(int*)arg;
    return true;
}

// Use each function that changes the history, and show the number of entries that are left.
static bool change_history(ic_keycode_t key, void* arg) {
    (void)key;
    (void)arg;
    // The history keeps its text in blocks of 64 KiB, so a long text needs an allocation of its
    // own.
    static char long_text[66000];
    memset(long_text, 'x', sizeof(long_text) - 1);
    const ic_history_metadata_t metadata[] = {
        {"directory", "/tmp"}, {"note", "a b=c\\\n%"}, {"long", long_text}, {"empty", NULL}};
    ic_history_add_with_metadata(long_text, metadata, 4);
    ic_history_add_with_metadata("cat <<END\n\ttext \\ \nEND", metadata, 4);
    ic_history_add_with_metadata("ls -l /tmp", metadata, 4);
    ic_history_add("one more command");
    (void)ic_history_remove_at(NULL, 1, 1);
    ic_set_history_file_limit(4);
    ic_history_add("over the limit");
    ic_history_apply_file_limit();
    int count = 0;
    (void)ic_history_visit_entries(count_entry, &count, true);
    char text[16];
    (void)snprintf(text, sizeof(text), "%d left", count);
    return ic_set_buffer(text);
}

static void prepare_history_changes(void) {
    ic_set_history_file_limit(1000);
    prepare_history();
    (void)ic_enable_history_directory(true);
    (void)ic_set_history_directory("/tmp");
    ic_set_unhandled_key_handler(change_history, NULL);
}

static void prepare_history_tags(void) {
    prepare_history();
    (void)ic_enable_history_tag_expansion(true);
    (void)ic_set_history_directory("/tmp");
    (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_SMART);
}

typedef struct session_s {
    const char* name;
    void (*prepare)(void);
    const char* expected;
    const char* keys;
    // Send each byte as one key event, so ESC does not start an escape sequence.
    bool key_events;
} session_t;

#define UP "\x1b[A"
#define DOWN "\x1b[B"
#define RIGHT "\x1b[C"
#define LEFT "\x1b[D"
#define PAGE_UP "\x1b[5~"
#define PAGE_DOWN "\x1b[6~"
#define SHIFT_UP "\x1b[1;2A"
#define SHIFT_DOWN "\x1b[1;2B"
#define F1 "\x1bOP"
#define F2 "\x1bOQ"
#define F3 "\x1bOR"
#define F4 "\x1bOS"
#define F5 "\x1b[15~"
#define F6 "\x1b[17~"
#define CLICK(column, row) "\x1b[<0;" #column ";" #row "M\x1b[<0;" #column ";" #row "m"
#define WHEEL_DOWN "\x1b[<65;5;5M"
#define WHEEL_UP "\x1b[<64;5;5M"

static const session_t sessions[] = {
    {"editing", NULL, "donetwo",
     "ab \xC3\xA9 cd\x01\x05\x1b"
     "b\x17\x19\x1f\x19\x0bxy\x14\x1f\x15"
     "one two\x1b"
     "b\x1b"
     "d\x1b\x7f"
     "done\r"},
    {"help and clear", NULL, "abcd",
     "ab\x18" F1 "c" F1 "\x0c"
     "d\r"},
    {"last argument", prepare_history, "x /tmp", "x \x1b.\x1b.\r"},
    {"completion menu", NULL, "x alpha",
     "x al\t" DOWN DOWN UP PAGE_DOWN PAGE_UP "ph\x7f" DOWN "\r\r"},
    {"completion menu keys", NULL, "x alpha", "x al\t" RIGHT LEFT "\r"},
    {"completion menu cancel", NULL, "alz", "al\t\x1bz\r", true},
    {"completion menu resize", NULL, "alphabet", "al\t\x0a" DOWN "\r\r" F1 "\r"},
    {"automatic menu", prepare_auto_menu, "aw",
     "al" DOWN DOWN WHEEL_DOWN WHEEL_UP CLICK(5, 3) "\x7fw\t\r\r"},
    {"history keys", prepare_history, "ls -l /tmp", "\x10\x10\x10\x0e\r"},
    {"history prefix", prepare_history, "echo newest", "echo" UP UP DOWN "\r"},
    {"history search", prepare_history, "printf 'two\nlines' argument",
     "\x12"
     "ec" DOWN UP PAGE_DOWN PAGE_UP SHIFT_DOWN SHIFT_UP "\x7f\x1b"
     "c\x1bs\x1bs" F1 "\r\r"},
    {"history search tags", prepare_history_tags, "echo",
     "\x12"
     "exit:1 \x1b"
     "d\x1bn\x1bp" WHEEL_DOWN CLICK(4, 3) "\x15"
                                          "echo\r\r"},
    {"history changes", prepare_history_changes, "4 left", F3 "\r"},
    {"history search cancel", prepare_history, "ls",
     "ls\x12\x1bp\x1b"
     "d\x03"
     "\r"},
    {"command palette", prepare_palette, "snippet",
     "ab\x1bp"
     "snip" DOWN UP "\x7f"
     "\r\r"},
    {"command palette action", prepare_palette, "a",
     "ab\x1bp"
     "undo\r\r"},
    {"custom menu", NULL, "second item",
     "ab" F3 "se" DOWN UP "\x7f\x1b"
     "c\r\r"},
    {"custom menu cancel", NULL, "ab", "ab" F3 "zz\x03\r"},
    {"lines", prepare_lines,
     "one  two (three) {four} five six seven eight nine ten eleven twelve thirteen\ntwo {\n    "
     "three }\n}",
     "\\\rtwo {\x0a  three }" UP UP "\x01" DOWN "\x1bm"
     "\x05\x1b<\x1b>" F2 CLICK(8, 2) "\r"},
    {"words", prepare_words, "alphabte ls -l ", "alphabte \x7f ll \r"},
    {"spelling", prepare_words, "alphabet", "alphabte\t\t\r\r"},
    {"file completion", prepare_files, "cat applet", "cat app\t\tt\r\r"},
    {"long menu", prepare_long_menu, "101",
     "1\t" PAGE_DOWN WHEEL_DOWN CLICK(60, 12) CLICK(4, 6) PAGE_UP "2" DOWN "\r\r"},
    {"loop requests", prepare_loop_requests, "nextde", "ab" F3 "c" F6 F4 "d" F5 "e\r"},
    {"vi", prepare_vi, "xtwo\nXnew",
     "one two\x1b"
     "0dwix\x1b"
     "yypA!\x1b"
     "u0~cwnew\r",
     true},
    {"vi motions", prepare_vi, "a b()c",
     "a b(c)\x1b"
     "0f(%3xPkjGgg/b\rnxvey$pr1\r",
     true},
};

static char* run_session(const session_t* session, long failure) {
    prepare_defaults();
    if (session->prepare != NULL) {
        session->prepare();
    }
    ic_env_t* env = ic_get_env();
    (void)tty_discard_pushback(env->tty);
    tty_clear_typeahead_replay(env->tty);
    // The keys at the end stop a session that lost its accept key.
    static const char stop_keys[] = "\r\r\x03\x03\x03";
    if (session->key_events) {
        ic_keycode_t keys[32];
        size_t count = 0;
        for (const char* key = session->keys; *key != '\0'; ++key) {
            keys[count++] = (ic_keycode_t)*key;
        }
        (void)ic_push_key_sequence(keys, count);
    } else {
        (void)ic_push_raw_input((const uint8_t*)session->keys, strlen(session->keys));
    }
    (void)ic_push_raw_input((const uint8_t*)stop_keys, strlen(stop_keys));
    allocation_count = 0;
    failing_allocation = failure;
    env->mem->malloc = checked_malloc;
    env->mem->realloc = checked_realloc;
    char* line = ic_readline_with_status("[b]test[/b]\nline", right_prompt, initial_input).input;
    env->mem->malloc = real_malloc;
    env->mem->realloc = real_realloc;
    return line;
}

// Run the session without a failure, and compare the line that it gives.
static bool check_line(const session_t* session, long failure) {
    char* line = run_session(session, 0);
    const bool correct = line != NULL && strcmp(line, session->expected) == 0;
    if (!correct) {
        (void)fprintf(stderr, "[FAIL] %s after the failure of allocation %ld: <%s>\n",
                      session->name, failure, line == NULL ? "(null)" : line);
    }
    ic_free(line);
    return correct;
}

int main(void) {
    // The reader thread uses this descriptor until the process ends.
    static int primary = -1;
    pthread_t reader;
    if (!open_terminal(&primary) || pthread_create(&reader, NULL, discard_output, &primary) != 0) {
        (void)fputs("[FAIL] cannot open a terminal\n", stderr);
        return 1;
    }
    ic_env_t* env = ic_get_env();
    if (env == NULL) {
        return 1;
    }
    real_malloc = env->mem->malloc;
    real_realloc = env->mem->realloc;

    static const char* const files[] = {"apple", "applet", "history", "history.lock"};
    if (mkdtemp(directory) == NULL || chdir(directory) != 0) {
        return 1;
    }
    for (size_t i = 0; i < 2; ++i) {
        (void)close(open(files[i], O_WRONLY | O_CREAT, 0600));
    }

    int runs = 0;
    int failures = 0;
    for (size_t i = 0; i < sizeof(sessions) / sizeof(sessions[0]); ++i) {
        const session_t* session = &sessions[i];
        failures += !check_line(session, 0);
        const long total = allocation_count;
        for (long n = 1; n <= total; ++n) {
            all_later_fail = false;
            ic_free(run_session(session, n));
            all_later_fail = true;
            ic_free(run_session(session, n));
            failures += !check_line(session, n);
        }
        runs += (int)total + 1;
    }
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        (void)unlink(files[i]);
    }
    if (chdir("..") == 0) {
        (void)rmdir(directory);
    }
    // The standard output is the test terminal.
    (void)fprintf(stderr, "CJSH_TEST_COUNTS passed=%d failed=%d skipped=0\n", runs - failures,
                  failures);
    return failures == 0 ? 0 : 1;
}

/*
  isocline_pty_driver.c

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

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "common.h"
#include "keybindings.h"
#include "keycodes.h"

#include <errno.h>
#include <pthread.h>
#include <sys/select.h>  // IWYU pragma: keep
#include <sys/time.h>    // IWYU pragma: keep
#include <termios.h>
#include <unistd.h>

#include "completions.h"
#include "env.h"
#include "history.h"
#include "isocline.h"
#include "isocline_typeahead.h"
#include "tty.h"

// The driver sets editor state through the environment because cjsh-core does
// not need public setters for these options.
static bool add_matching_words(ic_completion_env_t* cenv, const char* prefix, const char** words) {
    for (const char** word = words; *word != NULL; word++) {
        if (ic_istarts_with(*word, prefix) && !ic_add_completion_ex(cenv, *word, NULL, NULL)) {
            return false;
        }
    }
    return true;
}

static void set_mouse_capture_default(bool enable) {
    ic_env_t* env = ic_get_env();
    env->mouse_reporting_enabled_by_default = enable;
    if (enable && (env->mouse_reporting_mode == IC_MOUSE_CLICKING_DISABLED ||
                   env->mouse_reporting_mode == IC_MOUSE_CLICKING_MENU_ONLY)) {
        env->mouse_reporting_mode = IC_MOUSE_CLICKING_SIMPLE;
    }
}

static void set_history_search_sort(ic_history_search_sort_t sort, const char* metadata_key) {
    ic_env_t* env = ic_get_env();
    mem_free(env->mem, env->history_search_sort_key);
    env->history_search_sort_key =
        (metadata_key != NULL ? mem_strdup(env->mem, metadata_key) : NULL);
    env->history_search_sort = sort;
}

static void set_tty_esc_delay(long initial_delay_ms, long followup_delay_ms) {
    ic_env_t* env = ic_get_env();
    if (env->tty != NULL) {
        tty_set_esc_delay(env->tty, initial_delay_ms, followup_delay_ms);
    }
}

static char* read_line(const char* prompt_text, const char* inline_right_text,
                       const char* initial_input) {
    return ic_readline_with_status(prompt_text, inline_right_text, initial_input).input;
}

static const char* disposition_name(ic_readline_disposition_t disposition) {
    switch (disposition) {
        case IC_READLINE_DISPOSITION_SUBMIT:
            return "submit";
        case IC_READLINE_DISPOSITION_INTERRUPT:
            return "interrupt";
        case IC_READLINE_DISPOSITION_EOF:
            return "eof";
        case IC_READLINE_DISPOSITION_STOP:
            return "stop";
        case IC_READLINE_DISPOSITION_IDLE:
            return "idle";
        case IC_READLINE_DISPOSITION_ERROR:
        default:
            return "error";
    }
}

// Copy history entry `n` (0 is the newest) into `buffer`, or return NULL.
static const char* history_entry_text(history_t* history, ssize_t n, char* buffer, size_t size) {
    history_snapshot_t snapshot = {0};
    const history_entry_t* entry = NULL;
    if (history_snapshot_load(history, &snapshot, false)) {
        entry = history_snapshot_get(&snapshot, n);
    }
    const char* result = NULL;
    if (entry != NULL && entry->command != NULL) {
        (void)snprintf(buffer, size, "%s", entry->command);
        result = buffer;
    }
    history_snapshot_free(history, &snapshot);
    return result;
}

static ssize_t history_entry_count(history_t* history) {
    history_snapshot_t snapshot = {0};
    const ssize_t count =
        history_snapshot_load(history, &snapshot, false) ? history_snapshot_count(&snapshot) : 0;
    history_snapshot_free(history, &snapshot);
    return count;
}

typedef enum completion_mode_e {
    COMPLETION_MODE_NONE = 0,
    COMPLETION_MODE_SINGLE,
    COMPLETION_MODE_DUAL,
    COMPLETION_MODE_WIDTH,
    COMPLETION_MODE_MANY,
    COMPLETION_MODE_MANY_MULTILINE,
    COMPLETION_MODE_MANY_MULTILINE_REPLACEMENT,
    COMPLETION_MODE_MANY_TALL_REPLACEMENT,
    COMPLETION_MODE_SPELL_SINGLE,
    COMPLETION_MODE_SPELL_MIXED,
    COMPLETION_MODE_SPELL_CROSS_TOKEN,
} completion_mode_t;

static completion_mode_t g_completion_mode = COMPLETION_MODE_NONE;
static bool g_notify_from_completion = false;
static bool g_flatten_completion_display = false;
static bool g_wrap_completion_input = false;
static bool g_current_loop_advance_called = false;
static bool g_current_loop_advance_succeeded = false;

static bool current_loop_advance_prompt_handler(ic_keycode_t key, void* arg) {
    (void)arg;
    if (key != IC_KEY_F3) {
        return false;
    }
    if (!g_current_loop_advance_called) {
        g_current_loop_advance_called = true;
        g_current_loop_advance_succeeded =
            ic_current_loop_advance_with_prompt("replacement", "saved", NULL);
    }
    return true;
}

static bool history_cache_external_writer(ic_keycode_t key, void* arg) {
    if (key != IC_KEY_F3) {
        return false;
    }
    ic_env_t* env = ic_get_env();
    history_t* writer = history_new(env->mem);
    if (writer == NULL) {
        return false;
    }
    history_load_from(writer, (const char*)arg, 200);
    bool ok = history_push(writer, "external update");
    history_free(writer);
    return ok;
}

typedef struct paste_status_s {
    bool saw_complete;
    bool saw_partial;
} paste_status_t;

static const char* paste_status_callback(const char* input, void* arg) {
    paste_status_t* state = (paste_status_t*)arg;
    if (input[0] == '\0') {
        return NULL;
    }
    if (strcmp(input, "pasted-status") == 0) {
        state->saw_complete = true;
        return "PASTE-STATUS-READY";
    }
    state->saw_partial = true;
    return NULL;
}

static void queue_test_notifications(void) {
    if (!ic_queue_notification("NOTICE-ONE [b]\n") || !ic_queue_notification("NOTICE-TWO")) {
        exit(9);
    }
}

static bool notification_runoff_handler(ic_keycode_t key, void* arg) {
    (void)arg;
    if (key != IC_KEY_F6) {
        return false;
    }
    queue_test_notifications();
    return true;
}

static bool notification_submit_handler(const char* input, void* arg) {
    (void)input;
    (void)arg;
    queue_test_notifications();
    return true;
}

// Keep the first Enter in the editor, then submit after its automatic
// continuation has created a second line.
static bool auto_indent_continuation_handler(const char* input, void* arg) {
    (void)arg;
    return input != NULL && strchr(input, '\n') != NULL;
}

static const char* menu_dismiss_choices[] = {"choiceone", "choicetwo", NULL};

static void menu_dismiss_word_provider(ic_completion_env_t* cenv, const char* prefix) {
    (void)add_matching_words(cenv, prefix, menu_dismiss_choices);
}

static void menu_dismiss_completer(ic_completion_env_t* cenv, const char* prefix) {
    ic_complete_word(cenv, prefix, menu_dismiss_word_provider, NULL);
}

static bool menu_dismiss_action(const char* choice) {
    const char* buffer = ic_get_buffer();
    if (buffer == NULL || strcmp(buffer, "keep") != 0 || !ic_suspend_readline_terminal()) {
        return false;
    }
    // Match shell palette commands that run with the editor's terminal suspended.
    // The PTY test inspects the screen before this action writes anything.
    (void)printf("[IC_MENU_ACTION_BEGIN]\n");
    (void)fflush(stdout);
    return ic_resume_readline_terminal() && ic_set_buffer(choice);
}

static bool menu_dismiss_palette_handler(const ic_command_palette_entry_t* entry, void* arg) {
    (void)arg;
    return menu_dismiss_action(entry->id);
}

static bool menu_dismiss_custom_handler(ic_keycode_t key, void* arg) {
    (void)arg;
    if (key != IC_KEY_F3) {
        return false;
    }
    const ic_menu_item_t items[] = {
        {"choiceone", "MENU-DETAIL-ONE", ""},
        {"choicetwo", "MENU-DETAIL-TWO", ""},
    };
    size_t selected = 0;
    if (!ic_show_menu("custom actions: ", items, 2, &selected)) {
        return true;
    }
    return menu_dismiss_action(menu_dismiss_choices[selected]);
}

static bool menu_dismiss_submit_handler(const char* input, void* arg) {
    (void)input;
    (void)arg;
    // Observe dismissal before readline's final cleanup can hide leftover rows.
    (void)printf("[IC_MENU_SUBMIT]");
    (void)fflush(stdout);
    return true;
}

static bool pty_custom_menu_runoff_handler(ic_keycode_t key, void* arg) {
    (void)arg;
    if (key != IC_KEY_F3) {
        return false;
    }

    static const ic_menu_item_t items[] = {
        {"Show status", "inspect the working tree", "git changes"},
        {"Restart service",
         "restart the background worker after it finishes outstanding requests; "
         "CUSTOM-MENU-EXPANDED-DESCRIPTION",
         "reload daemon"},
        {"Open logs", "view recent service output", "tail diagnostics"},
    };
    static const char* const values[] = {"status", "restart", "logs"};
    size_t selected = 0;
    if (ic_show_menu("custom actions: ", items, sizeof(items) / sizeof(items[0]), &selected)) {
        (void)ic_set_buffer(values[selected]);
    }
    return true;
}

static bool pty_custom_menu_footer_height_handler(ic_keycode_t key, void* arg) {
    (void)arg;
    if (key != IC_KEY_F3) {
        return false;
    }
    char long_description[138];
    char preview_description[106];
    memset(long_description, 'L', sizeof(long_description) - 1);
    long_description[sizeof(long_description) - 1] = '\0';
    memset(preview_description, 'P', sizeof(preview_description) - 1);
    preview_description[sizeof(preview_description) - 1] = '\0';
    (void)ic_enable_menu_controls(true);
    (void)ic_set_custom_menu_max_line_count(9);
    ic_menu_item_t items[12] = {0};
    char labels[12][16];
    for (size_t i = 0; i < 12; ++i) {
        (void)snprintf(labels[i], sizeof(labels[i]), "entry%02zu", i + 1);
        items[i].label = labels[i];
        items[i].description = (i == 0   ? long_description
                                : i == 1 ? preview_description
                                         : "short item description");
    }
    size_t selected = 0;
    if (ic_show_menu("custom actions: ", items, 12, &selected)) {
        (void)ic_set_buffer(labels[selected]);
    }
    return true;
}

static bool pty_menu_viewport_handler(ic_keycode_t key, void* arg) {
    if (key != IC_KEY_F3) {
        return false;
    }

    char labels[120][16];
    ic_menu_item_t items[120] = {0};
    for (size_t i = 0; i < 120; ++i) {
        (void)snprintf(labels[i], sizeof(labels[i]), "entry%03zu", i);
        items[i].label = labels[i];
    }
    if (arg != NULL) {
        items[0].description = "preview first line\npreview second line\npreview third line";
    }
    size_t selected = 0;
    if (ic_show_menu("custom actions: ", items, 120, &selected)) {
        (void)ic_set_buffer(labels[selected]);
    }
    return true;
}

static bool pty_scrollbar_toggle_handler(ic_keycode_t key, void* arg) {
    (void)arg;
    if (key != IC_KEY_F3) {
        return false;
    }
    (void)ic_enable_scrollbars(!ic_scrollbars_are_enabled());
    size_t pos = 0;
    return ic_get_cursor_pos(&pos) && ic_set_cursor_pos(pos);
}

static void pty_menu_viewport_completer(ic_completion_env_t* cenv, const char* prefix) {
    for (int i = 0; i < 120; ++i) {
        char entry[16];
        (void)snprintf(entry, sizeof(entry), "entry%03d", i);
        const char* words[] = {entry, NULL};
        if (!add_matching_words(cenv, prefix, words)) {
            break;
        }
    }
}

static bool ends_with(const char* text, const char* end) {
    const size_t text_len = strlen(text);
    const size_t end_len = strlen(end);
    return text_len >= end_len && strcmp(text + text_len - end_len, end) == 0;
}

static void many_words_completer(ic_completion_env_t* cenv, const char* prefix) {
    (void)prefix;
    char word[16];
    for (int i = 0; i <= IC_MAX_COMPLETIONS_TO_SHOW; ++i) {
        (void)snprintf(word, sizeof(word), "w%05d", i);
        if (!ic_add_completion_ex(cenv, word, NULL, NULL)) {
            break;
        }
    }
}

static void pty_completion_word_provider(ic_completion_env_t* cenv, const char* prefix) {
    if (g_notify_from_completion) {
        g_notify_from_completion = false;
        queue_test_notifications();
    }
    if (g_completion_mode == COMPLETION_MODE_SINGLE) {
        static const char* single_words[] = {"hello", NULL};
        (void)add_matching_words(cenv, prefix, single_words);
        return;
    }
    if (g_completion_mode == COMPLETION_MODE_WIDTH) {
        const char* short_items[] = {"xa", "xb", NULL};
        const char* long_items[] = {"xy-long-candidate-with-a-visible-ending", "xyb", NULL};
        (void)add_matching_words(cenv, prefix, strcmp(prefix, "x") == 0 ? short_items : long_items);
        return;
    }
    if (g_completion_mode == COMPLETION_MODE_DUAL) {
        static const char* dual_words[] = {"planet", "planar", NULL};
        (void)add_matching_words(cenv, prefix, dual_words);
        return;
    }
    if (g_completion_mode == COMPLETION_MODE_MANY) {
        static const char* many_words[] = {
            "s01", "s02", "s03", "s04", "s05", "s06", "s07",
            "s08", "s09", "s10", "s11", "s12", NULL,
        };
        (void)add_matching_words(cenv, prefix, many_words);
        return;
    }
    if (g_completion_mode == COMPLETION_MODE_MANY_MULTILINE ||
        g_completion_mode == COMPLETION_MODE_MANY_MULTILINE_REPLACEMENT ||
        g_completion_mode == COMPLETION_MODE_MANY_TALL_REPLACEMENT) {
        static const char* many_words[] = {
            "m01", "m02", "m03", "m04", "m05", "m06", "m07", "m08", "m09", "m10", "m11", "m12",
        };
        const char* multiline = "m02 first line\nm02 second line";
        if (g_completion_mode == COMPLETION_MODE_MANY_TALL_REPLACEMENT) {
            multiline =
                "m02 first line\npreview line 02\npreview line 03\npreview line 04\n"
                "preview line 05\npreview line 06\npreview line 07\npreview line 08\n"
                "preview line 09\npreview line 10\npreview line 11\npreview line 12\n"
                "preview line 13\npreview line 14\npreview line 15\npreview line 16\n"
                "preview line 17\npreview line 18\npreview line 19\npreview line 20";
        }
        if (g_wrap_completion_input) {
            multiline =
                "m02 first line\n"
                "a long preview line that wraps across the terminal before the next newline; "
                "a long preview line that wraps across the terminal before the next newline; "
                "a long preview line that wraps across the terminal before the next newline; "
                "a long preview line that wraps across the terminal before the next newline; "
                "a long preview line that wraps across the terminal before the next newline; "
                "a long preview line that wraps across the terminal before the next newline";
        }
        char flattened[512];
        if (g_flatten_completion_display) {
            (void)snprintf(flattened, sizeof(flattened), "%s", multiline);
            for (char* p = flattened; *p != '\0'; p++) {
                if (*p == '\n') {
                    *p = ' ';
                }
            }
        }
        const long delete_before = (prefix != NULL ? (long)strlen(prefix) : 0L);
        for (size_t i = 0; i < (sizeof(many_words) / sizeof(many_words[0])); i++) {
            const char* replacement = many_words[i];
            const char* display =
                (i == 1 ? (g_flatten_completion_display ? flattened : multiline) : replacement);
            const char* source = (i == 4 ? "abbr first line\nabbr second line" : "history");
            if (i == 1 && (g_completion_mode == COMPLETION_MODE_MANY_MULTILINE_REPLACEMENT ||
                           g_completion_mode == COMPLETION_MODE_MANY_TALL_REPLACEMENT)) {
                replacement = multiline;
            }
            (void)ic_add_completion_prim_with_source(cenv, replacement, display, NULL, source,
                                                     delete_before, 0);
        }
        return;
    }
    if (g_completion_mode == COMPLETION_MODE_SPELL_SINGLE) {
        if (prefix != NULL && strcmp(prefix, "hlelo") == 0) {
            (void)ic_add_completion_prim_with_source(cenv, "hello", NULL, NULL, "spell",
                                                     (long)strlen(prefix), 0);
        }
        return;
    }
    if (g_completion_mode == COMPLETION_MODE_SPELL_MIXED) {
        if (prefix != NULL && strcmp(prefix, "hlelo") == 0) {
            const long delete_before = (long)strlen(prefix);
            (void)ic_add_completion_prim_with_source(cenv, "hello", NULL, NULL, "spell",
                                                     delete_before, 0);
            (void)ic_add_completion_prim_with_source(cenv, "hlelo-tool", NULL, NULL, "command",
                                                     delete_before, 0);
        }
        return;
    }
}

static void pty_completion_dispatcher(ic_completion_env_t* cenv, const char* prefix) {
    if (g_completion_mode == COMPLETION_MODE_SPELL_CROSS_TOKEN) {
        if (prefix != NULL && strcmp(prefix, "hlelo add") == 0) {
            (void)ic_add_completion_prim_with_source(cenv, "hello", NULL, NULL, "spell",
                                                     (long)strlen(prefix), 0);
        }
        return;
    }
    ic_complete_word(cenv, prefix, pty_completion_word_provider, NULL);
}

static void chained_hint_completer(ic_completion_env_t* cenv, const char* prefix) {
    const char* replacement = NULL;
    if (strcmp(prefix, "co") == 0) {
        replacement = "commit ";
    } else if (strcmp(prefix, "commit ") == 0) {
        replacement = "commit --all";
    }
    if (replacement != NULL) {
        (void)ic_add_completion_prim(cenv, replacement, NULL, NULL, (long)strlen(prefix), 0);
    }
}

static void contextual_menu_completer(ic_completion_env_t* cenv, const char* prefix) {
    if (ends_with(prefix, "say w")) {
        (void)ic_add_completion_prim(cenv, "whale", "whale [label]", NULL, 1, 0);
        (void)ic_add_completion_prim(cenv, "world", NULL, NULL, 1, 0);
        (void)ic_add_completion_prim(cenv, "widen", "widen [styled]", NULL, 1, 0);
    }
}

static void contextual_menu_highlighter(ic_highlight_env_t* henv, const char* input, void* arg) {
    (void)arg;
    if (ends_with(input, "say world suffix")) {
        ic_highlight(henv, (long)strlen(input) - 12, 5, "ansi-red");
    } else if (strcmp(input, "whale [label]") == 0) {
        ic_highlight(henv, 0, 13, "ansi-green");
    } else if (strcmp(input, "widen [styled]") == 0) {
        ic_highlight(henv, 0, 4, "italic");
        ic_highlight(henv, 4, 10, "underline");
    }
}

static bool g_deferred_candidates_ready = false;
static bool g_deferred_candidates_add = true;

static bool deferred_candidates_poll(void* arg, bool cancel) {
    (void)arg;
    if (!cancel) {
        g_deferred_candidates_ready = true;
    }
    return !cancel;
}

// Like a command whose documentation loads after Tab: one file matches now, a subcommand later.
static void deferred_candidates_completer(ic_completion_env_t* cenv, const char* prefix) {
    if (strcmp(prefix, "re") != 0) {
        return;
    }
    if (g_deferred_candidates_ready && g_deferred_candidates_add) {
        (void)ic_add_completion_prim(cenv, "rebase", NULL, NULL, 2, 0);
    }
    (void)ic_add_completion_prim(cenv, "README.md", NULL, NULL, 2, 0);
    if (!g_deferred_candidates_ready) {
        (void)ic_set_completion_poll(cenv, deferred_candidates_poll, NULL, true);
    }
}

static void readline_override_completer(ic_completion_env_t* cenv, const char* prefix) {
    (void)cenv;
    ic_completer_fun_t* completer = NULL;
    void* completer_arg = NULL;
    completions_get_completer(ic_get_env()->completions, &completer, &completer_arg);
    const char* candidate = completer_arg;
    if (candidate != NULL && strncmp(candidate, prefix, strlen(prefix)) == 0) {
        (void)ic_add_completion_prim(cenv, candidate, NULL, NULL, (long)strlen(prefix), 0);
    }
}

static void readline_override_highlighter(ic_highlight_env_t* henv, const char* input, void* arg) {
    ic_highlight(henv, 0, (long)strlen(input), arg);
}

static void emit_result(const char* line) {
    const char* text = (line == NULL ? "" : line);
    (void)printf("\n[IC_RESULT_BEGIN]");
    if (text[0] != '\0') {
        (void)fwrite(text, sizeof(char), strlen(text), stdout);
    }
    (void)printf("[IC_RESULT_END]\n");
    (void)fflush(stdout);
}

static void emit_readline_step_done(void) {
    (void)printf("\n[IC_READLINE_STEP_DONE]\n");
    (void)fflush(stdout);
}

static void emit_typeahead_capture_ready(void) {
    (void)printf("\n[IC_TYPEAHEAD_CAPTURE_READY]\n");
    (void)fflush(stdout);
}

static bool apply_transient_prompt_on_submit(const char* input_buffer, void* arg) {
    (void)input_buffer;
    const char* final_prompt = (arg == NULL ? "final-prefix\nfinal> " : (const char*)arg);
    (void)ic_current_loop_reset(NULL, final_prompt, "final-right");
    return true;
}

static int g_prompt_refresh_ticks = 0;

static void pty_prompt_refresh(void* arg) {
    (void)arg;
    g_prompt_refresh_ticks++;
    (void)ic_current_loop_reset(NULL, "tick> ", NULL);
}

static int run_readline_status_case(const char* scenario) {
    if (scenario == NULL) {
        return 2;
    }

    (void)ic_enable_multiline(false);
    (void)ic_enable_hint(false);
    (void)ic_enable_menu_controls(false);
    (void)ic_enable_completion_preview(false);
    (void)ic_enable_auto_tab(false);
    (void)ic_enable_spell_correct_on_enter(false);
    (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_SIMPLE);
    set_mouse_capture_default(false);
    (void)ic_enable_mouse_reporting_status_line(true);
    if (!ic_set_key_binding_profile("emacs")) {
        return 5;
    }

    const bool idle_completion_menu = (strcmp(scenario, "idle_completion_menu") == 0);
    const bool idle_history_menu = (strcmp(scenario, "idle_history_menu") == 0);
    const bool idle_command_palette = (strcmp(scenario, "idle_command_palette") == 0);
    const bool idle_custom_menu = (strcmp(scenario, "idle_custom_menu") == 0);
    const bool visible_whitespace = (strcmp(scenario, "visible_whitespace") == 0);
    const bool visible_whitespace_unicode = (strcmp(scenario, "visible_whitespace_unicode") == 0);
    // Prompt refresh ticks must not count as input, so the idle timeout still fires.
    const bool idle_refresh = (strcmp(scenario, "idle_refresh") == 0);
    // The test sends focus reports. An unfocused editor must not tick.
    const bool focus_refresh = (strcmp(scenario, "idle_focus_refresh") == 0);
    const bool idle_case =
        (strcmp(scenario, "idle") == 0 || idle_completion_menu || idle_history_menu ||
         idle_command_palette || idle_custom_menu || idle_refresh || focus_refresh);
    if (strcmp(scenario, "stop_event") == 0) {
        if (!ic_push_key_event(IC_KEY_EVENT_STOP)) {
            emit_result("ERR:queue-stop-event");
            return 0;
        }
    } else if (idle_case) {
        (void)ic_set_idle_timeout(idle_completion_menu || idle_history_menu ||
                                          idle_command_palette || idle_custom_menu
                                      ? 250
                                      : 75);
        if (idle_refresh) {
            ic_term_write("earlier output\n");
            ic_term_write("previous output\n");
            // Slow CI runners spend tens of milliseconds on each repaint. Leave room for ticks.
            (void)ic_set_idle_timeout(1000);
            ic_set_prompt_refresh(20, pty_prompt_refresh, NULL);
        }
        if (focus_refresh) {
            // The focus report arrives long before the first tick is due.
            (void)ic_set_idle_timeout(1000);
            ic_set_prompt_refresh(300, pty_prompt_refresh, NULL);
        }
        if (idle_completion_menu) {
            g_completion_mode = COMPLETION_MODE_MANY;
            ic_set_default_completer(pty_completion_dispatcher, NULL);
        } else if (idle_history_menu) {
            const char* history_path = "/tmp/cjsh_isocline_pty_idle_history.tmp";
            (void)remove(history_path);
            ic_set_history(history_path, 20);
            ic_history_clear();
            ic_history_add("keep history");
        } else if (idle_custom_menu) {
            if (!ic_bind_key(IC_KEY_F3, IC_KEY_ACTION_RUNOFF)) {
                return 6;
            }
            ic_set_unhandled_key_handler(pty_custom_menu_runoff_handler, NULL);
        }
    } else if (visible_whitespace || visible_whitespace_unicode) {
        (void)ic_enable_visible_whitespace(true);
        ic_env_t* env = ic_get_env();
        mem_free(env->mem, env->whitespace_marker);
        env->whitespace_marker = mem_strdup(env->mem, visible_whitespace_unicode ? "→" : "·");
    } else if (strcmp(scenario, "text") != 0 && strcmp(scenario, "ctrl_c") != 0 &&
               strcmp(scenario, "ctrl_d") != 0) {
        return 2;
    }

    const char* idle_input = (idle_completion_menu ? "s" : "abc\n");
    size_t idle_cursor = 1;
    if (idle_history_menu || idle_command_palette || idle_custom_menu) {
        idle_input = "keep";
        idle_cursor = 4;
    }
    const char* visible_input = "a b\t界";
    if (visible_whitespace_unicode) {
        visible_input = "a 界 b";
    }
    ic_readline_result_t result =
        (idle_case || visible_whitespace || visible_whitespace_unicode
             ? ic_readline_with_status_at_cursor(
                   "pty", NULL,
                   (visible_whitespace || visible_whitespace_unicode) ? visible_input : idle_input,
                   (visible_whitespace || visible_whitespace_unicode) ? strlen(visible_input)
                                                                      : idle_cursor)
             : ic_readline_with_status("pty", NULL, NULL));

    ic_set_prompt_refresh(0, NULL, NULL);

    const char* line = (result.input == NULL ? "" : result.input);
    char payload[512];
    if (idle_case) {
        (void)snprintf(payload, sizeof(payload), "%s|%s|cursor=%zu|tty=%d|lost=%d%s",
                       disposition_name(result.disposition), line, result.cursor_pos,
                       (result.tty_active ? 1 : 0), (result.tty_lost ? 1 : 0),
                       (!idle_refresh && !focus_refresh ? ""
                        : g_prompt_refresh_ticks >= 1   ? "|ticks=ok"
                                                        : "|ticks=none"));
    } else {
        (void)snprintf(payload, sizeof(payload), "%s|%s|tty=%d|lost=%d",
                       disposition_name(result.disposition), line, (result.tty_active ? 1 : 0),
                       (result.tty_lost ? 1 : 0));
    }
    emit_result(payload);

    if (result.input != NULL) {
        ic_free(result.input);
    }

    return 0;
}

static int run_history_probe_case(const char* scenario) {
    char history_path[128];
    (void)snprintf(history_path, sizeof(history_path), "/tmp/cjsh_isocline_pty_history_%ld.tmp",
                   (long)getpid());
    (void)remove(history_path);
    ic_set_history(history_path, 200);
    ic_env_t* env = ic_get_env();
    if (env == NULL || env->history == NULL) {
        emit_result("ERR:no-env");
        return 0;
    }

    ic_history_clear();
    ic_history_add("echo one");
    ic_history_add("echo two");
    char entry[64];

    if (strcmp(scenario, "history_probe_latest") == 0) {
        emit_result(history_entry_text(env->history, 0, entry, sizeof(entry)));
        return 0;
    }
    if (strcmp(scenario, "history_probe_previous") == 0) {
        emit_result(history_entry_text(env->history, 1, entry, sizeof(entry)));
        return 0;
    }
    if (strcmp(scenario, "history_probe_remove_last") == 0) {
        history_remove_last(env->history);
        emit_result(history_entry_text(env->history, 0, entry, sizeof(entry)));
        return 0;
    }
    if (strcmp(scenario, "history_probe_count") == 0) {
        char buf[32];
        (void)snprintf(buf, sizeof(buf), "%zd", history_entry_count(env->history));
        emit_result(buf);
        return 0;
    }

    emit_result("ERR:unknown-probe");
    return 0;
}

static int run_paste_wakeup_case(void) {
    ic_env_t* env = ic_get_env();
    if (env == NULL || env->tty == NULL || !tty_start_raw(env->tty)) {
        return 9;
    }

    code_t code;
    const uint8_t start[] = "\x1b[200~";
    (void)tty_replay_typeahead(env->tty, start, sizeof(start) - 1);
    if (!tty_read_timeout(env->tty, -1, &code) || code != IC_KEY_PASTE_START) {
        return 9;
    }

    // Consuming a pushed key leaves its wake byte queued. The end marker starts
    // in replay and finishes on the PTY, exercising the escape decoder's reads.
    tty_code_pushback(env->tty, 'x');
    if (!tty_read_timeout(env->tty, -1, &code) || code != 'x') {
        return 9;
    }
    const uint8_t escape = '\x1b';
    (void)tty_replay_typeahead(env->tty, &escape, 1);
    emit_typeahead_capture_ready();

    int ready;
    do {
        fd_set input;
        FD_ZERO(&input);
        FD_SET(STDIN_FILENO, &input);
        struct timeval timeout = {.tv_sec = 4, .tv_usec = 0};
        ready = select(STDIN_FILENO + 1, &input, NULL, NULL, &timeout);
    } while (ready < 0 && errno == EINTR);

    const bool ended =
        ready > 0 && tty_read_timeout(env->tty, -1, &code) && code == IC_KEY_PASTE_END;
    tty_end_raw(env->tty);
    emit_result(ended ? "paste-ended" : "broken-end-marker");
    return 0;
}

// Stay below the 32-code pushback limit so that no event is dropped legitimately.
enum {
    CROSS_THREAD_EVENT_COUNT = 20
};

static void* push_cross_thread_events(void* arg) {
    (void)arg;
    for (int i = 0; i < CROSS_THREAD_EVENT_COUNT; ++i) {
        (void)ic_push_key_event(IC_KEY_EVENT_PROMPT_REFRESH);
    }
    (void)ic_push_key_event(IC_KEY_EVENT_STOP);
    return NULL;
}

// The async git prompt pushes events from a worker while the editor pops them.
static int run_cross_thread_events_case(void) {
    ic_env_t* env = ic_get_env();
    if (env == NULL || env->tty == NULL || !tty_start_raw(env->tty)) {
        return 9;
    }

    pthread_t worker;
    if (pthread_create(&worker, NULL, push_cross_thread_events, NULL) != 0) {
        tty_end_raw(env->tty);
        return 9;
    }
    int received = 0;
    bool unexpected = false;
    code_t code;
    while (tty_read_timeout(env->tty, -1, &code) && code != IC_KEY_EVENT_STOP) {
        if (code == IC_KEY_EVENT_PROMPT_REFRESH) {
            received++;
        } else {
            unexpected = true;
        }
    }
    (void)pthread_join(worker, NULL);
    // The queue is LIFO, so events pushed before the stop can remain under it.
    while (tty_read_timeout(env->tty, 0, &code) && code == IC_KEY_EVENT_PROMPT_REFRESH) {
        received++;
    }
    tty_end_raw(env->tty);

    char result[64];
    (void)snprintf(result, sizeof(result), "%s received=%d", unexpected ? "unexpected" : "events",
                   received);
    emit_result(result);
    return 0;
}

static int run_case(const char* scenario) {
    if (scenario == NULL) {
        return 2;
    }

    if (strcmp(scenario, "readline_pipe") == 0) {
        for (int i = 0; i < 4; i++) {
            const ic_readline_result_t result = ic_readline_with_status(NULL, NULL, NULL);
            (void)printf("%s:%zu:%s\n", disposition_name(result.disposition), result.cursor_pos,
                         result.input == NULL ? "(null)" : result.input);
            ic_free(result.input);
        }
        return 0;
    }

    if (strcmp(scenario, "readline_overrides") == 0) {
        char global_word[] = "host";
        char local_word[] = "hello";
        char global_style[] = "ansi-green";
        char local_style[] = "ansi-red";
        ic_set_prompt_marker("> ", NULL);
        ic_set_default_completer(readline_override_completer, global_word);
        ic_set_default_highlighter(readline_override_highlighter, global_style);
        (void)ic_enable_color(true);
        (void)ic_enable_hint(false);
        char* first = ic_readline_ex("pty", readline_override_completer, local_word,
                                     readline_override_highlighter, local_style);
        if (first == NULL) {
            return 3;
        }
        emit_readline_step_done();
        char* second = read_line("pty", NULL, NULL);
        const bool correct =
            second != NULL && strcmp(first, local_word) == 0 && strcmp(second, global_word) == 0;
        emit_result(correct ? "overrides-restored" : "unexpected-completion");
        ic_free(first);
        ic_free(second);
        return 0;
    }

    if (strcmp(scenario, "manual_prompts") == 0) {
        ic_set_prompt_marker("> ", "... ");
        (void)ic_enable_terminal_region_marking(true);
        ic_print_prompt("pty", false);
        ic_term_write("\n");
        ic_print_prompt("pty", true);
        ic_term_write("\n");
        emit_result("printed");
        return 0;
    }

    if (strcmp(scenario, "paste_status_callback") == 0) {
        paste_status_t state = {false, false};
        ic_set_status_message_callback(paste_status_callback, &state);
        char* line = read_line("pty> ", NULL, NULL);
        ic_set_status_message_callback(NULL, NULL);
        const bool complete = line != NULL && strcmp(line, "pasted-status") == 0 &&
                              state.saw_complete && !state.saw_partial;
        emit_result(complete ? "batched-status" : "partial-status");
        ic_free(line);
        return 0;
    }

    if (strcmp(scenario, "typeahead_capture_empty") == 0) {
        ic_env_t* env = ic_get_env();
        if (env == NULL || env->tty == NULL) {
            return 9;
        }
        (void)ic_enable_typeahead(true);
        const bool captured = ic_typeahead_capture_available_input();
        emit_result(!captured && !tty_lost_terminal(env->tty) ? "terminal-active"
                                                              : "terminal-lost");
        return 0;
    }
    if (strcmp(scenario, "typeahead_capture_paste_wakeup") == 0) {
        return run_paste_wakeup_case();
    }
    if (strcmp(scenario, "cross_thread_events") == 0) {
        return run_cross_thread_events_case();
    }

    if (strncmp(scenario, "status_", 7) == 0) {
        return run_readline_status_case(scenario + 7);
    }

    const bool use_vim_profile = (strncmp(scenario, "vim_", 4) == 0);
    if (use_vim_profile) {
        scenario += 4;
    }

    if (strncmp(scenario, "history_probe_", 14) == 0) {
        return run_history_probe_case(scenario);
    }

    const bool region_marking =
        (strcmp(scenario, "region_marking") == 0 ||
         strcmp(scenario, "region_marking_multiline") == 0 ||
         strcmp(scenario, "region_marking_transient_prompt_components") == 0 ||
         strcmp(scenario, "menu_viewport_completion_limit_passive_smart_regions") == 0 ||
         strcmp(scenario, "prompt_guard_region_marking_external_visible") == 0);
    bool multiline_mode =
        (strncmp(scenario, "typeahead_", 10) == 0 ||
         strncmp(scenario, "input_scrollbar_", 16) == 0 ||
         strcmp(scenario, "multiline_ctrl_j_insert_newline") == 0 ||
         strcmp(scenario, "paste_linefeed_binding") == 0 ||
         strcmp(scenario, "multiline_backslash_continuation") == 0 ||
         strcmp(scenario, "multiline_backslash_continuation_retained") == 0 ||
         strcmp(scenario, "multiline_auto_continuation_indent") == 0 ||
         strcmp(scenario, "multiline_auto_continuation_indent_disabled") == 0 ||
         strcmp(scenario, "multiline_backslash_submit_with_following_content") == 0 ||
         strcmp(scenario, "multiline_initial_ctrl_j") == 0 ||
         strcmp(scenario, "multiline_ctrl_a_stays_on_line") == 0 ||
         strcmp(scenario, "multiline_ctrl_e_stays_on_line") == 0 ||
         strcmp(scenario, "multiline_max_lines_viewport") == 0 ||
         strcmp(scenario, "multiline_max_lines_submit_clipped") == 0 ||
         strcmp(scenario, "multiline_max_lines_prompt_reset") == 0 ||
         strcmp(scenario, "multiline_terminal_row_cap") == 0 ||
         strcmp(scenario, "completion_many_menu_long_multiline") == 0 ||
         strcmp(scenario, "history_search_long_multiline_viewport") == 0 ||
         strcmp(scenario, "region_marking_multiline") == 0 ||
         strcmp(scenario, "completion_many_menu_multiline_replacement") == 0);
    const bool capped_completion_case = (strcmp(scenario, "completion_many_menu_tall_capped") == 0);
    const bool tall_completion_case =
        (capped_completion_case || strcmp(scenario, "completion_many_menu_tall_replacement") == 0 ||
         strcmp(scenario, "completion_many_menu_tall_flattened") == 0 ||
         strcmp(scenario, "completion_many_menu_tall_wrapped_input") == 0 ||
         strcmp(scenario, "completion_many_menu_tall_marker_off") == 0 ||
         strcmp(scenario, "completion_many_menu_tall_prompt_prefix") == 0);
    if (tall_completion_case) {
        multiline_mode = true;
    }
    (void)ic_enable_multiline(multiline_mode);
    (void)ic_enable_multiline_continuation_retention(
        strcmp(scenario, "multiline_backslash_continuation_retained") == 0);
    (void)ic_enable_hint(false);
    (void)ic_enable_menu_controls(strstr(scenario, "completion") != NULL ||
                                  strstr(scenario, "_controls") != NULL);
    (void)ic_enable_completion_preview(false);
    (void)ic_enable_auto_tab(false);
    (void)ic_enable_completion_click_accept(true);
    (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_SIMPLE);
    set_mouse_capture_default(false);
    (void)ic_enable_mouse_reporting_status_line(true);
    if (!ic_set_key_binding_profile(use_vim_profile ? "vim" : "emacs")) {
        return 5;
    }
    char history_path[128];
    (void)snprintf(history_path, sizeof(history_path), "/tmp/cjsh_isocline_pty_history_%ld.tmp",
                   (long)getpid());
    (void)remove(history_path);
    ic_set_history(history_path, 200);
    g_completion_mode = COMPLETION_MODE_NONE;
    ic_set_default_completer(NULL, NULL);

    const char* initial_input = NULL;
    const char* inline_right_text = NULL;
    const char* pre_prompt_output = NULL;
    const char* prompt_text = "pty";
    const char* prompt_marker = NULL;
    const char* continuation_prompt_marker = NULL;
    bool history_interactive_triplet = false;
    bool history_sort_cycle_nonpersistent = false;
    bool external_pre_prompt_output = false;
    bool typeahead_two_readlines = false;
    const bool capture_typeahead_from_pty = (strncmp(scenario, "typeahead_capture_", 18) == 0);
    if (strcmp(scenario, "current_loop_advance_prompt") == 0) {
        initial_input = "original";
        g_current_loop_advance_called = false;
        g_current_loop_advance_succeeded = false;
        if (!ic_bind_key(IC_KEY_F3, IC_KEY_ACTION_RUNOFF)) {
            return 6;
        }
        ic_set_unhandled_key_handler(current_loop_advance_prompt_handler, NULL);
    } else if (strcmp(scenario, "help_custom_binding") == 0) {
        if (!ic_bind_key(IC_KEY_TAB, IC_KEY_ACTION_NONE) ||
            !ic_bind_key(IC_KEY_F3, IC_KEY_ACTION_COMPLETE)) {
            return 6;
        }
        set_mouse_capture_default(true);
        prompt_text = "HELP-HEADER\npty";
        initial_input = "keep";
    } else if (strncmp(scenario, "key_action_", 11) == 0) {
        const bool empty_line_action = strncmp(scenario, "key_action_empty_line_", 22) == 0;
        const char* action_name = scenario + (empty_line_action ? 22 : 11);
        const ic_key_action_t action = ic_key_action_from_name(action_name);
        if (action == IC_KEY_ACTION__MAX || !ic_bind_key(IC_KEY_F3, action)) {
            return 6;
        }
        (void)ic_enable_multiline(true);
        initial_input = (empty_line_action                            ? "abc\n\ndef"
                         : action == IC_KEY_ACTION_CURSOR_MATCH_BRACE ? "abc\ndef (ghi)"
                                                                      : "abc\ndef ghi");
        ic_history_add("echo earlier");
        ic_history_add("echo previous");
    } else if (strcmp(scenario, "paste_tab_binding") == 0) {
        if (!ic_bind_key(IC_KEY_TAB, IC_KEY_ACTION_NONE)) {
            return 6;
        }
    } else if (strcmp(scenario, "paste_linefeed_binding") == 0) {
        if (!ic_bind_key(IC_KEY_LINEFEED, IC_KEY_ACTION_NONE)) {
            return 6;
        }
    } else if (strncmp(scenario, "menu_dismiss_", 13) == 0) {
        if (strstr(scenario, "_multiline_prompt") != NULL) {
            prompt_text = "MENU-BASE-TOP\nMENU-BASE-MIDDLE\npty";
            inline_right_text = "MENU-BASE-RIGHT";
        }
        (void)ic_enable_menu_controls(true);
        (void)ic_set_status_hint_mode(IC_STATUS_HINT_OFF);
        (void)ic_enable_mouse_reporting_status_line(false);
        set_mouse_capture_default(true);
        ic_set_check_for_continuation_or_return_callback(menu_dismiss_submit_handler, NULL);
        if (strstr(scenario, "_completion") != NULL) {
            ic_set_default_completer(menu_dismiss_completer, NULL);
        } else if (strstr(scenario, "_history") != NULL) {
            ic_history_clear();
            ic_history_add("choicetwo");
            ic_history_add("choiceone");
        } else if (strstr(scenario, "_palette") != NULL) {
            initial_input = "keep";
            const ic_command_palette_entry_t entries[] = {
                {"choiceone", "choiceone", "MENU-DETAIL-ONE", "zzdismiss"},
                {"choicetwo", "choicetwo", "MENU-DETAIL-TWO", "zzdismiss"},
            };
            if (!ic_set_command_palette_entries(entries, 2)) {
                return 6;
            }
            ic_set_command_palette_entry_handler(menu_dismiss_palette_handler, NULL);
        } else if (strstr(scenario, "_custom_footer_height") != NULL) {
            initial_input = "keep";
            if (!ic_bind_key(IC_KEY_F3, IC_KEY_ACTION_RUNOFF)) {
                return 6;
            }
            ic_set_unhandled_key_handler(pty_custom_menu_footer_height_handler, NULL);
        } else if (strstr(scenario, "_custom") != NULL) {
            initial_input = "keep";
            if (!ic_bind_key(IC_KEY_F3, IC_KEY_ACTION_RUNOFF)) {
                return 6;
            }
            ic_set_unhandled_key_handler(menu_dismiss_custom_handler, NULL);
        }
    } else if (strncmp(scenario, "notification_", 13) == 0) {
        initial_input = "ab";
        prompt_text = "NOTICE-TOP\npty";
        inline_right_text = "NOTICE-RIGHT";
        (void)ic_set_status_hint_mode(IC_STATUS_HINT_PERSISTENT);
        ic_set_unhandled_key_handler(notification_runoff_handler, NULL);
        (void)ic_bind_key(IC_KEY_F6, IC_KEY_ACTION_RUNOFF);
        if (strcmp(scenario, "notification_completion") == 0) {
            initial_input = "pla";
            g_notify_from_completion = true;
            g_completion_mode = COMPLETION_MODE_DUAL;
            ic_set_default_completer(pty_completion_dispatcher, NULL);
        } else if (strcmp(scenario, "notification_submit") == 0) {
            ic_set_check_for_continuation_or_return_callback(notification_submit_handler, NULL);
        } else if (strcmp(scenario, "notification_multiline") == 0) {
            (void)ic_enable_multiline(true);
            (void)ic_enable_line_numbers(false);
            initial_input = "first\nsecond\nthird\nfourth\nfifth\nsixth\nseventh";
            (void)ic_set_multiline_max_line_count(3);
        }
    } else if (strncmp(scenario, "line_wrap_marker_", 17) == 0) {
        initial_input = "abcdefghijklmnopqrstuvwxyz0123456789";
        if (strstr(scenario, "_words") != NULL) {
            (void)ic_enable_word_wrap(true);
        }
        (void)ic_enable_multiline(true);
        (void)ic_enable_line_numbers(false);
        if (strstr(scenario, "_empty") != NULL || strstr(scenario, "_restored") != NULL) {
            (void)ic_set_line_wrap_marker("");
        }
        if (strstr(scenario, "_restored") != NULL) {
            (void)ic_set_line_wrap_marker(NULL);
        } else if (strstr(scenario, "_ascii") != NULL) {
            (void)ic_set_line_wrap_marker("!");
        } else if (strstr(scenario, "_unicode") != NULL) {
            (void)ic_set_line_wrap_marker("↪");
        } else if (strstr(scenario, "_wide") != NULL) {
            (void)ic_set_line_wrap_marker("界");
        } else if (strstr(scenario, "_bracket") != NULL) {
            (void)ic_set_line_wrap_marker("[");
        }
        if (strstr(scenario, "_boundary") != NULL) {
            initial_input = "";
            inline_right_text = "right";
        }
    } else if (strcmp(scenario, "cursor_move_insert") == 0) {
        initial_input = "ab";
    } else if (strcmp(scenario, "home_insert") == 0) {
        initial_input = "bc";
    } else if (strcmp(scenario, "end_insert") == 0) {
        initial_input = "ab";
    } else if (strcmp(scenario, "backspace_at_start_noop") == 0) {
        initial_input = "ab";
    } else if (strcmp(scenario, "delete_at_end_noop") == 0) {
        initial_input = "ab";
    } else if (strcmp(scenario, "kill_to_end_at_end_noop") == 0) {
        initial_input = "ab";
    } else if (strcmp(scenario, "kill_to_start_at_start_noop") == 0) {
        initial_input = "ab";
    } else if (strcmp(scenario, "left_boundary_insert") == 0) {
        initial_input = "ab";
    } else if (strcmp(scenario, "right_boundary_insert") == 0) {
        initial_input = "ab";
    } else if (strcmp(scenario, "append_to_initial_input") == 0) {
        initial_input = "ab";
    } else if (strcmp(scenario, "ctrl_l_redraw_keeps_buffer") == 0) {
        initial_input = "ab";
    } else if (strcmp(scenario, "ctrl_a_ctrl_e_append") == 0) {
        initial_input = "ab";
    } else if (strcmp(scenario, "ctrl_d_at_end_noop") == 0) {
        initial_input = "ab";
    } else if (strcmp(scenario, "undo_single_change") == 0) {
        initial_input = "ab";
    } else if (strcmp(scenario, "undo_redo_roundtrip") == 0) {
        initial_input = "ab";
    } else if (strcmp(scenario, "undo_after_kill_to_end") == 0) {
        initial_input = "abcdef";
    } else if (strcmp(scenario, "redo_cleared_by_new_edit") == 0) {
        initial_input = "ab";
    } else if (strcmp(scenario, "multiline_initial_ctrl_j") == 0) {
        initial_input = "ab";
    } else if (strcmp(scenario, "multiline_backslash_submit_with_following_content") == 0) {
        initial_input = "echo \\\nhi";
    } else if (strcmp(scenario, "multiline_auto_continuation_indent") == 0) {
        ic_set_check_for_continuation_or_return_callback(auto_indent_continuation_handler, NULL);
    } else if (strcmp(scenario, "multiline_auto_continuation_indent_disabled") == 0) {
        ic_set_check_for_continuation_or_return_callback(auto_indent_continuation_handler, NULL);
        (void)ic_enable_multiline_indent(false);
    } else if (strcmp(scenario, "multiline_ctrl_a_stays_on_line") == 0) {
        initial_input = "ab\ncd\nef";
    } else if (strcmp(scenario, "multiline_ctrl_e_stays_on_line") == 0) {
        initial_input = "ab\ncd\nef";
    } else if (strncmp(scenario, "input_scrollbar_", 16) == 0) {
        if (strstr(scenario, "_screen_bottom") != NULL) {
            for (int i = 0; i < 23; ++i) {
                (void)printf("CONSOLE-LINE-%02d\n", i);
            }
            (void)fflush(stdout);
        }
        initial_input =
            "input-line-00\ninput-line-01\ninput-line-02\ninput-line-03\ninput-line-04\n"
            "input-line-05\ninput-line-06\ninput-line-07\ninput-line-08\ninput-line-09\n"
            "input-line-10\ninput-line-11\ninput-line-12\ninput-line-13\ninput-line-14\n"
            "input-line-15\ninput-line-16\ninput-line-17\ninput-line-18\ninput-line-19";
        (void)ic_set_multiline_max_line_count(strstr(scenario, "_terminal") != NULL ? 256 : 8);
        (void)ic_set_multiline_bottom_line_count(strstr(scenario, "_margin") != NULL ? 3 : 0);
        if (strstr(scenario, "_uneven") != NULL) {
            initial_input =
                "input-line-00 LONG-FIRST-LINE-TAIL\ninput-line-01\n"
                "input-line-02 LONG-THIRD-LINE-TAIL\ninput-line-03\ninput-line-04\n"
                "input-line-05\ninput-line-06\ninput-line-07\ninput-line-08\ninput-line-09\n"
                "input-line-10\ninput-line-11\ninput-line-12\ninput-line-13\ninput-line-14\n"
                "input-line-15\ninput-line-16\ninput-line-17\ninput-line-18\ninput-line-19";
        }
        (void)ic_enable_mouse_reporting_status_line(false);
        if (strstr(scenario, "_off") != NULL && strstr(scenario, "_marker_off") == NULL &&
            strstr(scenario, "_all_off") == NULL) {
            (void)ic_enable_scrollbars(false);
        }
        if (strstr(scenario, "_menu_only") != NULL) {
            (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_MENU_ONLY);
        } else if (strstr(scenario, "_all_off") != NULL) {
            (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_DISABLED);
        } else if (strstr(scenario, "_mouse") != NULL) {
            set_mouse_capture_default(true);
        } else if (strstr(scenario, "_smart") != NULL) {
            (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_SMART);
            set_mouse_capture_default(true);
        }
        if (strstr(scenario, "_prefix") != NULL) {
            prompt_text = "PREFIX-TOP\nPREFIX-MIDDLE\npty";
        }
        if (strstr(scenario, "_wide_marker") != NULL) {
            (void)ic_set_line_wrap_marker("界");
        } else if (strstr(scenario, "_marker_off") != NULL) {
            (void)ic_set_line_wrap_marker("");
        }
        if (strstr(scenario, "_right") != NULL) {
            inline_right_text = "[12:34:56]";
            (void)ic_enable_inline_right_prompt_cursor_follow(true);
        }
        if (!ic_bind_key(IC_KEY_F3, IC_KEY_ACTION_RUNOFF)) {
            return 5;
        }
        ic_set_unhandled_key_handler(pty_scrollbar_toggle_handler, NULL);
    } else if (strcmp(scenario, "multiline_max_lines_viewport") == 0 ||
               strcmp(scenario, "multiline_max_lines_submit_clipped") == 0 ||
               strcmp(scenario, "multiline_max_lines_prompt_reset") == 0) {
        initial_input =
            "viewport-line-01\nviewport-line-02\nviewport-line-03\nviewport-line-04\n"
            "viewport-line-05";
        (void)ic_set_multiline_max_line_count(3);
        (void)ic_enable_line_numbers_with_continuation_prompt(true);
        if (strcmp(scenario, "multiline_max_lines_submit_clipped") == 0) {
            (void)ic_enable_multiline_expand_on_submit(false);
        }
    } else if (strcmp(scenario, "multiline_terminal_row_cap") == 0) {
        prompt_text = "PREFIX-TOP\nPREFIX-MIDDLE\npty";
        initial_input =
            "terminal-line-01\nterminal-line-02\nterminal-line-03\nterminal-line-04\n"
            "terminal-line-05";
        (void)ic_set_multiline_max_line_count(15);
    } else if (strcmp(scenario, "completion_menu_width") == 0) {
        g_completion_mode = COMPLETION_MODE_WIDTH;
        ic_set_default_completer(pty_completion_dispatcher, NULL);
    } else if (strcmp(scenario, "completion_midline_single") == 0) {
        initial_input = "say he";
        g_completion_mode = COMPLETION_MODE_SINGLE;
        ic_set_default_completer(pty_completion_dispatcher, NULL);
    } else if (strcmp(scenario, "enter_spell_single_disabled") == 0 ||
               strcmp(scenario, "enter_spell_single_enabled") == 0 ||
               strcmp(scenario, "spell_status_delayed") == 0) {
        g_completion_mode = COMPLETION_MODE_SPELL_SINGLE;
        ic_set_default_completer(pty_completion_dispatcher, NULL);
        if (strcmp(scenario, "enter_spell_single_enabled") == 0) {
            (void)ic_enable_spell_correct_on_enter(true);
        }
        if (strcmp(scenario, "spell_status_delayed") == 0) {
            (void)ic_enable_hint(true);
            (void)ic_set_hint_delay(250);
        }
    } else if (strcmp(scenario, "spell_status_cross_token") == 0) {
        g_completion_mode = COMPLETION_MODE_SPELL_CROSS_TOKEN;
        ic_set_default_completer(pty_completion_dispatcher, NULL);
        (void)ic_enable_hint(true);
    } else if (strcmp(scenario, "completion_spell_mixed_tab") == 0) {
        g_completion_mode = COMPLETION_MODE_SPELL_MIXED;
        ic_set_default_completer(pty_completion_dispatcher, NULL);
    } else if (strcmp(scenario, "many_completions") == 0) {
        ic_set_default_completer(many_words_completer, NULL);
    } else if (strncmp(scenario, "contextual_completion_menu", 26) == 0) {
        // The menu does not store the colors of a text that has more than 4096 bytes.
        static char long_input[4200];
        (void)snprintf(long_input, sizeof(long_input), "%4096s%s", "", "say w suffix");
        initial_input = (scenario[26] == '\0' ? "say w suffix" : long_input);
        (void)ic_enable_color(true);
        (void)ic_enable_highlight(true);
        (void)ic_set_menu_highlight_mode(IC_MENU_HIGHLIGHT_ALL);
        ic_set_default_highlighter(contextual_menu_highlighter, NULL);
        ic_set_default_completer(contextual_menu_completer, NULL);
    } else if (strcmp(scenario, "completion_deferred_candidates") == 0 ||
               strcmp(scenario, "completion_deferred_no_candidates") == 0) {
        g_deferred_candidates_add = (strcmp(scenario, "completion_deferred_candidates") == 0);
        ic_set_default_completer(deferred_candidates_completer, NULL);
    } else if (strcmp(scenario, "chained_inline_hint") == 0) {
        (void)ic_enable_hint(true);
        (void)ic_set_hint_delay(0);
        (void)ic_enable_auto_tab(true);
        ic_set_default_completer(chained_hint_completer, NULL);
    } else if (strcmp(scenario, "hint_clears_on_empty_line") == 0) {
        g_completion_mode = COMPLETION_MODE_SINGLE;
        (void)ic_enable_hint(true);
        (void)ic_set_hint_delay(0);
        ic_set_default_completer(pty_completion_dispatcher, NULL);
    } else if (strncmp(scenario, "menu_viewport_", 14) == 0) {
        if (strstr(scenario, "_remap_help") != NULL &&
            !ic_bind_key(IC_KEY_F4, IC_KEY_ACTION_SHOW_HELP)) {
            return 6;
        }
        if (strstr(scenario, "_off") != NULL && strstr(scenario, "_marker_off") == NULL) {
            (void)ic_enable_scrollbars(false);
        }
        if (strstr(scenario, "_wide_marker") != NULL) {
            (void)ic_set_line_wrap_marker("界");
        } else if (strstr(scenario, "_marker_off") != NULL) {
            (void)ic_set_line_wrap_marker("");
        }
        if (strstr(scenario, "_mouse") != NULL) {
            (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_MENU_ONLY);
        } else if (strstr(scenario, "_smart") != NULL) {
            (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_SMART);
            set_mouse_capture_default(true);
        }
        if (strstr(scenario, "_passive") != NULL) {
            (void)ic_enable_completion_auto_menu(true);
        }
        size_t limit = 50;  // explicit viewport fixture, independent of production defaults
        if (strstr(scenario, "_default") != NULL) {
            if (strstr(scenario, "_completion") != NULL) {
                limit = ic_get_completion_menu_max_line_count();
            } else if (strstr(scenario, "_history") != NULL) {
                limit = ic_get_history_menu_max_line_count();
            } else if (strstr(scenario, "_palette") != NULL) {
                limit = ic_get_command_palette_max_line_count();
            } else {
                limit = ic_get_custom_menu_max_line_count();
            }
        } else if (strstr(scenario, "_limit") != NULL) {
            limit = 8;
        } else if (strstr(scenario, "_large") != NULL) {
            limit = 75;
        } else if (strstr(scenario, "_single") != NULL) {
            limit = 1;
        }
        // Deliberately give the other menus different limits to catch cross-menu coupling.
        (void)ic_set_completion_menu_max_line_count(2);
        (void)ic_set_history_menu_max_line_count(3);
        (void)ic_set_command_palette_max_line_count(4);
        (void)ic_set_custom_menu_max_line_count(5);
        if (strstr(scenario, "_completion") != NULL) {
            (void)ic_set_completion_menu_max_line_count(limit);
        } else if (strstr(scenario, "_history") != NULL) {
            (void)ic_set_history_menu_max_line_count(limit);
        } else if (strstr(scenario, "_palette") != NULL) {
            (void)ic_set_command_palette_max_line_count(limit);
        } else {
            (void)ic_set_custom_menu_max_line_count(limit);
        }
        if (strstr(scenario, "_completion") != NULL) {
            ic_set_default_completer(pty_menu_viewport_completer, NULL);
        } else if (strstr(scenario, "_history") != NULL) {
            // Write the file once. ic_history_add waits for fsync, so 120 calls can exceed the
            // case timeout on a slow disk.
            FILE* history = fopen(history_path, "w");
            if (history == NULL) {
                return 6;
            }
            for (int i = 119; i >= 0; --i) {
                (void)fprintf(history, "# timestamp=%lld frequency=1\nentry%03d\n",
                              (long long)time(NULL), i);
            }
            if (fclose(history) != 0) {
                return 6;
            }
            ic_set_history(history_path, 200);
        } else if (strstr(scenario, "_palette") != NULL) {
            char labels[120][16];
            ic_command_palette_entry_t entries[120] = {0};
            const bool long_tag = (strstr(scenario, "_long_tag") != NULL);
            if (long_tag) {
                (void)ic_enable_menu_controls(true);
            }
            for (size_t i = 0; i < 120; ++i) {
                (void)snprintf(labels[i], sizeof(labels[i]), "entry%03zu", i);
                entries[i].id = labels[i];
                entries[i].name = labels[i];
                entries[i].keywords = "zzviewport";
                if (i == 0 && long_tag) {
                    entries[i].description =
                        "(custom) Display actions for the current directory and all of its "
                        "subdirectories";
                }
            }
            if (!ic_set_command_palette_entries(entries, 120)) {
                return 6;
            }
        } else if (strncmp(scenario, "menu_viewport_custom", 20) == 0) {
            if (!ic_bind_key(IC_KEY_F3, IC_KEY_ACTION_RUNOFF)) {
                return 6;
            }
            const bool preview = (strstr(scenario, "_preview") != NULL);
            ic_set_unhandled_key_handler(pty_menu_viewport_handler,
                                         preview ? &g_completion_mode : NULL);
            if (strcmp(scenario, "menu_viewport_custom_no_margin") == 0) {
                (void)ic_set_multiline_bottom_line_count(0);
            }
        }
    } else if (strncmp(scenario, "completion_auto_menu", 20) == 0) {
        (void)ic_enable_completion_auto_menu(strstr(scenario, "_off") == NULL);
        (void)ic_enable_completion_preview(strstr(scenario, "_nopreview") == NULL);
        (void)ic_enable_completion_click_accept(strstr(scenario, "_selectonly") == NULL);
        (void)ic_enable_hint(strstr(scenario, "_hints") != NULL);
        if (strstr(scenario, "_delay") != NULL) {
            (void)ic_set_hint_delay(250);
        }
        (void)ic_enable_auto_tab(strstr(scenario, "_autotab") != NULL);
        (void)ic_set_status_hint_mode(IC_STATUS_HINT_OFF);
        (void)ic_enable_mouse_reporting_status_line(false);
        (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_MENU_ONLY);
        if (strstr(scenario, "_mouse") != NULL) {
            (void)ic_set_mouse_clicking_mode(strstr(scenario, "_smart") != NULL
                                                 ? IC_MOUSE_CLICKING_SMART
                                                 : IC_MOUSE_CLICKING_SIMPLE);
            set_mouse_capture_default(true);
        }
        if (strstr(scenario, "_multiline") != NULL) {
            (void)ic_enable_multiline(true);
            initial_input = (strstr(scenario, "_arrows") != NULL ? "s0\ns0" : "echo\nx");
        }
        if (strstr(scenario, "_history") != NULL) {
            ic_history_add("s03");
        }
        if (strstr(scenario, "_prefix") != NULL) {
            prompt_text = "AUTO-MENU-PREFIX\npty";
        }
        if (strstr(scenario, "_limit") != NULL) {
            (void)ic_set_completion_menu_max_line_count(3);
        }
        if (strstr(scenario, "_single") != NULL) {
            g_completion_mode = COMPLETION_MODE_SINGLE;
        } else if (strstr(scenario, "_dual") != NULL) {
            g_completion_mode = COMPLETION_MODE_DUAL;
        } else if (strstr(scenario, "_spell") != NULL) {
            g_completion_mode = COMPLETION_MODE_SPELL_SINGLE;
        } else {
            g_completion_mode = COMPLETION_MODE_MANY;
        }
        ic_set_default_completer(pty_completion_dispatcher, NULL);
    } else if (strcmp(scenario, "completion_many_menu") == 0 ||
               strcmp(scenario, "completion_many_menu_preview") == 0 ||
               strcmp(scenario, "completion_many_menu_off") == 0 ||
               strcmp(scenario, "completion_many_menu_all_off") == 0 ||
               strcmp(scenario, "completion_many_menu_custom_mouse_toggle") == 0 ||
               strcmp(scenario, "completion_many_menu_mouse_default_on") == 0 ||
               strcmp(scenario, "completion_many_menu_smart") == 0 ||
               strcmp(scenario, "completion_many_menu_multiline") == 0 ||
               strcmp(scenario, "completion_many_menu_long_multiline") == 0 ||
               strcmp(scenario, "completion_many_menu_multiline_replacement") == 0 ||
               tall_completion_case) {
        if (strcmp(scenario, "completion_many_menu_multiline") == 0) {
            g_completion_mode = COMPLETION_MODE_MANY_MULTILINE;
        } else if (strcmp(scenario, "completion_many_menu_multiline_replacement") == 0) {
            g_completion_mode = COMPLETION_MODE_MANY_MULTILINE_REPLACEMENT;
            (void)ic_enable_completion_preview(true);
        } else if (tall_completion_case) {
            g_completion_mode = COMPLETION_MODE_MANY_TALL_REPLACEMENT;
            (void)ic_set_completion_preview_lines(capped_completion_case ? 2 : SIZE_MAX);
            g_flatten_completion_display =
                (strcmp(scenario, "completion_many_menu_tall_flattened") == 0);
            g_wrap_completion_input =
                (strcmp(scenario, "completion_many_menu_tall_wrapped_input") == 0 ||
                 strcmp(scenario, "completion_many_menu_tall_marker_off") == 0);
            if (strcmp(scenario, "completion_many_menu_tall_marker_off") == 0) {
                (void)ic_set_line_wrap_marker("");
            }
            if (strcmp(scenario, "completion_many_menu_tall_prompt_prefix") == 0) {
                prompt_text = "COMPLETION-PREFIX-TOP\nCOMPLETION-PREFIX-MIDDLE\npty";
                (void)ic_enable_line_numbers_with_continuation_prompt(true);
            }
        } else {
            g_completion_mode = COMPLETION_MODE_MANY;
        }
        if (strcmp(scenario, "completion_many_menu_preview") == 0) {
            (void)ic_enable_completion_preview(true);
        }
        if (strcmp(scenario, "completion_many_menu_long_multiline") == 0) {
            initial_input =
                "hidden-menu-line-01\nhidden-menu-line-02\nvisible-menu-line-03\n"
                "visible-menu-line-04\ns";
            (void)ic_set_multiline_max_line_count(3);
            (void)ic_enable_line_numbers_with_continuation_prompt(true);
        }
        ic_set_default_completer(pty_completion_dispatcher, NULL);
        if (strcmp(scenario, "completion_many_menu_off") == 0) {
            (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_MENU_ONLY);
        } else if (strcmp(scenario, "completion_many_menu_all_off") == 0) {
            (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_DISABLED);
        } else if (strcmp(scenario, "completion_many_menu_custom_mouse_toggle") == 0) {
            if (!ic_bind_key(IC_KEY_F3, IC_KEY_ACTION_TOGGLE_MOUSE_REPORTING)) {
                return 6;
            }
            if (!ic_bind_key(IC_KEY_F2, IC_KEY_ACTION_NONE)) {
                return 6;
            }
        } else if (strcmp(scenario, "completion_many_menu_mouse_default_on") == 0) {
            set_mouse_capture_default(true);
        } else if (strcmp(scenario, "completion_many_menu_smart") == 0) {
            (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_SMART);
            set_mouse_capture_default(true);
        }
    } else if (strcmp(scenario, "history_search_scroll") == 0 ||
               strcmp(scenario, "history_search_menu_off") == 0 ||
               strcmp(scenario, "history_search_all_off") == 0 ||
               strcmp(scenario, "history_search_footer") == 0 ||
               strcmp(scenario, "history_search_footer_height") == 0) {
        if (strcmp(scenario, "history_search_footer_height") == 0) {
            (void)ic_set_history_preview_lines(SIZE_MAX);
            initial_input = "historyheight";
            (void)ic_set_history_menu_max_line_count(9);
        } else {
            initial_input = "history";
        }
        if (strcmp(scenario, "history_search_menu_off") == 0) {
            (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_MENU_ONLY);
        } else if (strcmp(scenario, "history_search_all_off") == 0) {
            (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_DISABLED);
        } else {
            set_mouse_capture_default(true);
        }
        ic_history_clear();
        if (strcmp(scenario, "history_search_footer_height") == 0) {
            char entry[192];
            for (int i = 1; i <= 12; ++i) {
                (void)snprintf(entry, sizeof(entry), "historyheight entry %02d ", i);
                const size_t length = strlen(entry);
                const size_t target_length = (i == 12 ? 148 : 115);
                const char fill = (i == 12 ? 'L' : i == 11 ? 'P' : 'Q');
                memset(entry + length, fill, target_length - length);
                entry[target_length] = '\0';
                ic_history_add(entry);
            }
            (void)ic_enable_menu_controls(true);
        } else if (strcmp(scenario, "history_search_footer") == 0) {
            (void)ic_enable_menu_controls(true);
            for (int i = 1; i <= 30; ++i) {
                char entry[32];
                (void)snprintf(entry, sizeof(entry), "history entry %02d", i);
                ic_history_add(entry);
            }
        } else {
            ic_history_add("history alpha");
            ic_history_add("history beta");
        }
    } else if (strcmp(scenario, "history_search_typed_buffer") == 0) {
        ic_history_clear();
        ic_history_add("history alpha");
        ic_history_add("history beta");
        ic_history_add("history");
    } else if (strcmp(scenario, "history_search_wide_tag") == 0) {
        initial_input = "wide";
        (void)ic_enable_history_tag_expansion(false);
        set_history_search_sort(IC_HISTORY_SEARCH_SORT_METADATA_ASC, "project");
        ic_history_clear();
        const ic_history_metadata_t metadata[] = {{"project", "界界界界界界界界界界界界界界界界"}};
        ic_history_add_with_metadata("wide command", metadata, 1);
    } else if (strcmp(scenario, "history_search_multiline") == 0 ||
               strcmp(scenario, "history_search_multiline_preview_on") == 0) {
        initial_input = "mlhist";
        (void)ic_enable_menu_controls(true);
        if (strcmp(scenario, "history_search_multiline_preview_on") == 0) {
            (void)ic_set_history_preview_lines(SIZE_MAX);
            (void)ic_enable_history_tag_expansion(false);
        }
        ic_history_clear();
        ic_history_add("printf done");
        const ic_history_metadata_t metadata[] = {{"timestamp", "example-time"}, {"code", "2"}};
        ic_history_add_with_metadata("mlhist first line\nmlhist second line", metadata,
                                     sizeof(metadata) / sizeof(metadata[0]));
    } else if (strcmp(scenario, "history_search_tall_multiline") == 0 ||
               strcmp(scenario, "history_search_tall_capped") == 0) {
        initial_input = "tallhist";
        (void)ic_enable_menu_controls(true);
        const bool capped = (strcmp(scenario, "history_search_tall_capped") == 0);
        (void)ic_set_history_preview_lines(capped ? 2 : SIZE_MAX);
        ic_history_clear();
        ic_history_add(
            "tallhist line 01\ntallhist line 02\ntallhist line 03\ntallhist line 04\n"
            "tallhist line 05\ntallhist line 06\ntallhist line 07\ntallhist line 08\n"
            "tallhist line 09\ntallhist line 10\ntallhist line 11\ntallhist line 12");
    } else if (strcmp(scenario, "history_search_long_multiline_viewport") == 0) {
        initial_input =
            "history-line-01\nhistory-line-02\nhistory-line-03\nhistory-line-04\nhistory-line-05";
        (void)ic_set_multiline_max_line_count(3);
        (void)ic_enable_line_numbers_with_continuation_prompt(true);
        ic_history_clear();
        ic_history_add("history candidate one");
        ic_history_add("history candidate two");
    } else if (strcmp(scenario, "history_search_multiline_prompt") == 0) {
        prompt_text = "MENU-BASE-TOP\nMENU-BASE-MIDDLE\npty";
        inline_right_text = "MENU-BASE-RIGHT";
        initial_input = "history";
        ic_history_clear();
        ic_history_add("history alpha");
        ic_history_add("history beta");
    } else if (strcmp(scenario, "command_palette_multiline_prompt") == 0) {
        prompt_text = "MENU-BASE-TOP\nMENU-BASE-MIDDLE\npty";
        inline_right_text = "MENU-BASE-RIGHT";
        initial_input = "keep";
    } else if (strcmp(scenario, "custom_menu_runoff") == 0 ||
               strcmp(scenario, "custom_menu_mouse_focus") == 0) {
        initial_input = "keep";
        if (!ic_bind_key(IC_KEY_F3, IC_KEY_ACTION_RUNOFF)) {
            return 6;
        }
        ic_set_unhandled_key_handler(pty_custom_menu_runoff_handler, NULL);
        if (strcmp(scenario, "custom_menu_mouse_focus") == 0) {
            (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_MENU_ONLY);
        }
    } else if (strcmp(scenario, "transient_prompt_multiline_clear") == 0) {
        prompt_text = "ORIGINAL-TOP\nORIGINAL-MIDDLE\npty";
    } else if (strcmp(scenario, "history_search_sort_alt_s") == 0) {
        initial_input = "a";
        ic_history_clear();
        ic_history_add("banana");
        ic_history_add("apple");
        ic_history_add("carrot");
    } else if (strcmp(scenario, "history_search_case_toggle") == 0) {
        initial_input = "needle";
        (void)ic_enable_history_fuzzy_case_sensitive(false);
        ic_history_clear();
        ic_history_add("needle");
        ic_history_add("Needle");
    } else if (strcmp(scenario, "history_search_timestamp_without_exit_code") == 0) {
        initial_input = "timestamp-only";
        ic_history_clear();
        const ic_history_metadata_t timestamp_only[] = {{"timestamp", "timestamp-only-value"}};
        ic_history_add_with_metadata("timestamp-only entry", timestamp_only,
                                     sizeof(timestamp_only) / sizeof(timestamp_only[0]));
    } else if (strcmp(scenario, "history_search_expanded_metadata") == 0) {
        initial_input = "metadata-rich";
        ic_history_clear();
        const ic_history_metadata_t metadata[] = {
            {"timestamp", "timestamp-label-value"},
            {"frequency", "7"},
            {"code", "2"},
            {"working_directory", "/tmp/metadata-example"},
            {"note", "first note line\nsecond note line"},
            {"long_detail",
             "a deliberately long metadata value that keeps going so the selected history "
             "preview must wrap it instead of discarding the remainder of the value when it "
             "passes the compact tag width and fixed-buffer boundaries; tail-visible"},
        };
        ic_history_add_with_metadata("metadata-rich entry", metadata,
                                     sizeof(metadata) / sizeof(metadata[0]));
    } else if (strcmp(scenario, "history_search_sort_default_metadata") == 0) {
        ic_history_clear();
        const ic_history_metadata_t rank_two[] = {{"rank", "2"}};
        const ic_history_metadata_t rank_one[] = {{"rank", "1"}};
        const ic_history_metadata_t rank_three[] = {{"rank", "3"}};
        ic_history_add_with_metadata("rank two", rank_two, sizeof(rank_two) / sizeof(rank_two[0]));
        ic_history_add_with_metadata("rank one", rank_one, sizeof(rank_one) / sizeof(rank_one[0]));
        ic_history_add_with_metadata("rank three", rank_three,
                                     sizeof(rank_three) / sizeof(rank_three[0]));
        set_history_search_sort(IC_HISTORY_SEARCH_SORT_METADATA_ASC, "rank");
    } else if (strcmp(scenario, "history_search_sort_cycle_metadata_tag") == 0) {
        initial_input = "rank";
        ic_history_clear();
        const ic_history_metadata_t rank_two[] = {{"rank", "2"}};
        const ic_history_metadata_t rank_one[] = {{"rank", "1"}};
        const ic_history_metadata_t rank_three[] = {{"rank", "3"}};
        ic_history_add_with_metadata("rank two", rank_two, sizeof(rank_two) / sizeof(rank_two[0]));
        ic_history_add_with_metadata("rank one", rank_one, sizeof(rank_one) / sizeof(rank_one[0]));
        ic_history_add_with_metadata("rank three", rank_three,
                                     sizeof(rank_three) / sizeof(rank_three[0]));
    } else if (strcmp(scenario, "history_search_sort_cycle_nonpersistent") == 0) {
        ic_history_clear();
        ic_history_add("banana");
        ic_history_add("apple");
        ic_history_add("carrot");
        set_history_search_sort(IC_HISTORY_SEARCH_SORT_COMMAND_ASC, NULL);
        history_sort_cycle_nonpersistent = true;
    } else if (strcmp(scenario, "insert_backspace_mouse_default_on_hidden_status") == 0) {
        set_mouse_capture_default(true);
        (void)ic_enable_mouse_reporting_status_line(false);
    } else if (strcmp(scenario, "mouse_status_nonempty_buffer") == 0) {
        initial_input = "x";
        set_mouse_capture_default(true);
    } else if (strcmp(scenario, "smart_mouse_prompt_selection") == 0 ||
               strcmp(scenario, "smart_mouse_input_click") == 0) {
        initial_input = "abc";
        (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_SMART);
        set_mouse_capture_default(true);
    } else if (strcmp(scenario, "simple_mouse_input_click") == 0) {
        initial_input = "abc";
        set_mouse_capture_default(true);
    } else if (strcmp(scenario, "smart_mouse_status_selection") == 0) {
        initial_input = "x";
        (void)ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_SMART);
        set_mouse_capture_default(true);
    } else if (strcmp(scenario, "ctrl_k_delete_to_end") == 0) {
        initial_input = "abcdef";
    } else if (strcmp(scenario, "ctrl_k_then_type") == 0) {
        initial_input = "abcdef";
    } else if (strcmp(scenario, "ctrl_u_delete_to_start") == 0) {
        initial_input = "abcdef";
    } else if (strcmp(scenario, "ctrl_u_then_type") == 0) {
        initial_input = "abcdef";
    } else if (strcmp(scenario, "delete_mid_twice") == 0) {
        initial_input = "abcd";
    } else if (strcmp(scenario, "ctrl_d_delete_mid") == 0) {
        initial_input = "abc";
    } else if (strcmp(scenario, "ctrl_w_single_word") == 0) {
        initial_input = "alpha";
    } else if (strcmp(scenario, "history_navigation_multiline") == 0) {
        (void)ic_enable_multiline(true);
        ic_history_clear();
        ic_history_add("old first\n\nold middle\nold last");
        ic_history_add("new first\nnew middle\nnew last");
    } else if (strcmp(scenario, "history_cache_external_update") == 0) {
        ic_history_clear();
        ic_history_add("first");
        ic_history_add("second");
        if (!ic_bind_key(IC_KEY_F3, IC_KEY_ACTION_RUNOFF)) {
            return 5;
        }
        ic_set_unhandled_key_handler(history_cache_external_writer, (void*)history_path);
    } else if (strcmp(scenario, "history_prev") == 0 ||
               strcmp(scenario, "history_prev_prev") == 0 ||
               strcmp(scenario, "history_next_empty") == 0 ||
               strcmp(scenario, "history_prev_edit") == 0) {
        ic_history_clear();
        history_interactive_triplet = true;
    } else if (strcmp(scenario, "vi_basic") == 0 || strcmp(scenario, "vi_initial") == 0 ||
               strcmp(scenario, "vi_braces") == 0 || strcmp(scenario, "vi_multiline") == 0 ||
               strcmp(scenario, "vi_history") == 0 || strcmp(scenario, "vi_completion") == 0 ||
               strcmp(scenario, "vi_singleline") == 0) {
        if (!ic_set_key_binding_profile("vi")) {
            return 5;
        }
        set_tty_esc_delay(20, 10);
        if (strcmp(scenario, "vi_initial") == 0) {
            initial_input = "alpha beta gamma";
        } else if (strcmp(scenario, "vi_braces") == 0) {
            initial_input = "echo (one [two])";
        } else if (strcmp(scenario, "vi_multiline") == 0) {
            (void)ic_enable_multiline(true);
            initial_input = "first line\nsecond line\nthird line";
        } else if (strcmp(scenario, "vi_singleline") == 0) {
            (void)ic_enable_multiline(false);
            initial_input = "   foo-bar baz.qux";
        } else if (strcmp(scenario, "vi_history") == 0) {
            ic_history_clear();
            ic_history_add("first cmd");
            ic_history_add("second cmd");
            ic_history_add("third target");
        } else if (strcmp(scenario, "vi_completion") == 0) {
            g_completion_mode = COMPLETION_MODE_SINGLE;
            ic_set_default_completer(pty_completion_dispatcher, NULL);
        }
    } else if (strcmp(scenario, "profile_vim_nonmodal") == 0) {
        if (!ic_set_key_binding_profile("vim")) {
            return 5;
        }
        set_tty_esc_delay(20, 10);
        initial_input = "abcd";
    } else if (strcmp(scenario, "yank_last_arg_meta_dot") == 0 ||
               strcmp(scenario, "yank_last_arg_meta_underscore") == 0) {
        initial_input = "mv ";
        ic_history_clear();
        ic_history_add("cp source.txt \"dest dir\"");
    } else if (strcmp(scenario, "yank_last_arg_repeat") == 0) {
        initial_input = "open ";
        ic_history_clear();
        ic_history_add("cp alpha.txt beta.txt");
        ic_history_add("mv gamma.txt \"delta dir\"");
    } else if (strcmp(scenario, "history_sort_and_yank_edges") == 0) {
        initial_input = "echo ";
        ic_history_clear();
        ic_history_add("Alpha");
        ic_history_add("alpha");
        ic_history_add("alpha2");
        ic_history_add("ALPHA");
        ic_history_add("cmd | sub & (x); echo \"a\\\"b\" > tail\\ arg");
        set_history_search_sort(IC_HISTORY_SEARCH_SORT_COMMAND_ASC, NULL);
    } else if (strcmp(scenario, "insert_backspace") == 0 || strcmp(scenario, "ctrl_c") == 0 ||
               strcmp(scenario, "ctrl_d_empty") == 0 || strcmp(scenario, "region_marking") == 0 ||
               strcmp(scenario, "region_marking_multiline") == 0 ||
               strcmp(scenario, "region_marking_transient_prompt_components") == 0 ||
               strcmp(scenario, "ctrl_w_delete_word") == 0 ||
               strcmp(scenario, "backspace_twice_typed") == 0 ||
               strcmp(scenario, "ctrl_w_then_type") == 0 ||
               strcmp(scenario, "multiline_ctrl_j_insert_newline") == 0 ||
               strcmp(scenario, "multiline_backslash_continuation") == 0 ||
               strcmp(scenario, "multiline_backslash_continuation_retained") == 0 ||
               strcmp(scenario, "completion_single_tab") == 0 ||
               strcmp(scenario, "completion_single_then_type") == 0 ||
               strcmp(scenario, "completion_no_match") == 0 ||
               strcmp(scenario, "paste_tab_undo") == 0 ||
               strcmp(scenario, "completion_dual_common_prefix") == 0 ||
               strcmp(scenario, "completion_dual_footer") == 0) {
        if (strcmp(scenario, "completion_single_tab") == 0 ||
            strcmp(scenario, "completion_single_then_type") == 0 ||
            strcmp(scenario, "completion_no_match") == 0) {
            g_completion_mode = COMPLETION_MODE_SINGLE;
            ic_set_default_completer(pty_completion_dispatcher, NULL);
        } else if (strcmp(scenario, "completion_dual_common_prefix") == 0 ||
                   strcmp(scenario, "completion_dual_footer") == 0) {
            g_completion_mode = COMPLETION_MODE_DUAL;
            ic_set_default_completer(pty_completion_dispatcher, NULL);
        }
        // No additional setup needed.
    } else if (strcmp(scenario, "prompt_guard_visible_text") == 0) {
        pre_prompt_output = "visible-before-prompt";
    } else if (strcmp(scenario, "prompt_guard_tab_only") == 0) {
        pre_prompt_output = "\t";
    } else if (strcmp(scenario, "prompt_guard_escape_only") == 0) {
        pre_prompt_output = "\x1B[31m\x1B[0m";
    } else if (strcmp(scenario, "prompt_guard_osc_only") == 0) {
        pre_prompt_output = "\x1B]0;isocline-title\x07";
    } else if (strcmp(scenario, "prompt_guard_newline_reset") == 0) {
        pre_prompt_output = "prefix line\n";
    } else if (strcmp(scenario, "prompt_guard_escape_then_visible") == 0) {
        pre_prompt_output = "\x1B[31mX\x1B[0m";
    } else if (strcmp(scenario, "prompt_guard_spaces_only") == 0) {
        pre_prompt_output = "   ";
    } else if (strcmp(scenario, "prompt_guard_controls_only") == 0) {
        pre_prompt_output = "\a\b\r\v\f";
    } else if (strcmp(scenario, "prompt_guard_carriage_return_only") == 0) {
        pre_prompt_output = "\r";
    } else if (strcmp(scenario, "prompt_guard_visible_then_carriage_return") == 0) {
        pre_prompt_output = "abc\r";
    } else if (strcmp(scenario, "prompt_guard_visible_then_carriage_return_clear") == 0) {
        pre_prompt_output = "abc\r\x1B[2K";
    } else if (strcmp(scenario, "prompt_guard_forced_visible_line_start") == 0) {
        ic_term_mark_line_visible(true);
        pre_prompt_output = "\r";
    } else if (strcmp(scenario, "prompt_guard_visible_then_newline") == 0) {
        pre_prompt_output = "abc\n";
    } else if (strcmp(scenario, "prompt_guard_newline_then_visible") == 0) {
        pre_prompt_output = "\nabc";
    } else if (strcmp(scenario, "prompt_guard_double_newline_reset") == 0) {
        pre_prompt_output = "abc\n\n";
    } else if (strcmp(scenario, "prompt_guard_escape_then_space") == 0) {
        pre_prompt_output = "\x1B[31m \x1B[0m";
    } else if (strcmp(scenario, "prompt_guard_escape_then_newline_then_visible") == 0) {
        pre_prompt_output = "\x1B[31m\nX\x1B[0m";
    } else if (strcmp(scenario, "prompt_guard_visible_then_newline_then_escape") == 0) {
        pre_prompt_output = "abc\n\x1B[31m\x1B[0m";
    } else if (strcmp(scenario, "prompt_guard_bracketed_toggle_only") == 0) {
        pre_prompt_output = "\x1B[?2004h\x1B[?2004l";
    } else if (strcmp(scenario, "prompt_guard_bracketed_toggle_then_tab") == 0) {
        pre_prompt_output = "\x1B[?2004h\t\x1B[?2004l";
    } else if (strcmp(scenario, "prompt_guard_utf8_visible") == 0) {
        pre_prompt_output = "\xE2\x82\xAC";
    } else if (strcmp(scenario, "prompt_guard_osc_then_space") == 0) {
        pre_prompt_output = "\x1B]0;x\x07 ";
    } else if (strcmp(scenario, "prompt_guard_region_marking_external_visible") == 0) {
        pre_prompt_output = "visible-before-prompt";
        external_pre_prompt_output = true;
    } else if (strncmp(scenario, "typeahead_", 10) == 0) {
        // Input is staged below, immediately before readline. Keeping these as
        // named scenarios makes each byte-level Return/Ctrl+J contract visible
        // in the PTY integration harness.
    } else {
        return 2;
    }

    if (pre_prompt_output != NULL && !external_pre_prompt_output) {
        ic_term_write(pre_prompt_output);
    }

    if (prompt_marker != NULL || continuation_prompt_marker != NULL) {
        ic_set_prompt_marker((prompt_marker != NULL ? prompt_marker : "> "),
                             continuation_prompt_marker);
    }
    (void)ic_enable_terminal_region_marking(region_marking);
    if (strcmp(scenario, "region_marking_transient_prompt_components") == 0) {
        ic_set_check_for_continuation_or_return_callback(apply_transient_prompt_on_submit, NULL);
    } else if (strcmp(scenario, "transient_prompt_multiline_clear") == 0) {
        ic_set_check_for_continuation_or_return_callback(apply_transient_prompt_on_submit,
                                                         "FINAL-TOP\nFINAL-MIDDLE\nfinal");
    } else if (strcmp(scenario, "multiline_max_lines_prompt_reset") == 0) {
        ic_set_check_for_continuation_or_return_callback(
            apply_transient_prompt_on_submit, "VIEWPORT-FINAL-TOP\nVIEWPORT-FINAL-MIDDLE\nfinal");
    }

    if (strncmp(scenario, "typeahead_", 10) == 0) {
        static const uint8_t return_submit[] = "queued command\r";
        static const uint8_t ctrl_j_then_live_return[] = "first\nsecond";
        static const uint8_t ctrl_j_then_queued_return[] = "first\nsecond\r";
        static const uint8_t leading_ctrl_j[] = "\nbody\r";
        static const uint8_t repeated_ctrl_j[] = "a\n\nb\r";
        static const uint8_t empty_return[] = "\r";
        static const uint8_t utf8_return[] = "caf\xC3\xA9 \xE2\x82\xAC\r";
        static const uint8_t edited_return[] = {'a', 'b', 'c', 0x7F, 'd', '\r'};
        static const uint8_t two_returns[] = "first\rsecond\r";
        static const uint8_t return_then_ctrl_j[] = "first\rsecond\nthird\r";
        static const uint8_t crlf_distinct[] = "first\r\nsecond\r";
        static const uint8_t long_return[] =
            "0123456789abcdefghijklmnopqrstuvwxyz-ABCDEFGHIJKLMNOPQRSTUVWXYZ-"
            "typeahead-beyond-the-legacy-pushback-limit\r";

        const uint8_t* staged = NULL;
        size_t staged_len = 0;
        if (capture_typeahead_from_pty) {
            if (strcmp(scenario, "typeahead_capture_return") != 0 &&
                strcmp(scenario, "typeahead_capture_ctrl_j_then_return") != 0) {
                return 2;
            }
            (void)ic_enable_typeahead(true);
            emit_typeahead_capture_ready();
            const struct timespec capture_delay = {.tv_sec = 0, .tv_nsec = 200000000L};
            (void)nanosleep(&capture_delay, NULL);
            if (!ic_typeahead_capture_available_input()) {
                return 9;
            }
        } else if (strcmp(scenario, "typeahead_return_submit") == 0) {
            staged = return_submit;
            staged_len = sizeof(return_submit) - 1;
        } else if (strcmp(scenario, "typeahead_ctrl_j_then_live_return") == 0) {
            staged = ctrl_j_then_live_return;
            staged_len = sizeof(ctrl_j_then_live_return) - 1;
        } else if (strcmp(scenario, "typeahead_ctrl_j_then_queued_return") == 0) {
            staged = ctrl_j_then_queued_return;
            staged_len = sizeof(ctrl_j_then_queued_return) - 1;
        } else if (strcmp(scenario, "typeahead_leading_ctrl_j") == 0) {
            staged = leading_ctrl_j;
            staged_len = sizeof(leading_ctrl_j) - 1;
        } else if (strcmp(scenario, "typeahead_repeated_ctrl_j") == 0) {
            staged = repeated_ctrl_j;
            staged_len = sizeof(repeated_ctrl_j) - 1;
        } else if (strcmp(scenario, "typeahead_empty_return") == 0) {
            staged = empty_return;
            staged_len = sizeof(empty_return) - 1;
        } else if (strcmp(scenario, "typeahead_utf8_return") == 0) {
            staged = utf8_return;
            staged_len = sizeof(utf8_return) - 1;
        } else if (strcmp(scenario, "typeahead_edited_return") == 0) {
            staged = edited_return;
            staged_len = sizeof(edited_return);
        } else if (strcmp(scenario, "typeahead_long_return") == 0) {
            staged = long_return;
            staged_len = sizeof(long_return) - 1;
        } else if (strcmp(scenario, "typeahead_two_returns") == 0) {
            staged = two_returns;
            staged_len = sizeof(two_returns) - 1;
            typeahead_two_readlines = true;
        } else if (strcmp(scenario, "typeahead_return_then_ctrl_j") == 0) {
            staged = return_then_ctrl_j;
            staged_len = sizeof(return_then_ctrl_j) - 1;
            typeahead_two_readlines = true;
        } else if (strcmp(scenario, "typeahead_crlf_distinct") == 0) {
            staged = crlf_distinct;
            staged_len = sizeof(crlf_distinct) - 1;
            typeahead_two_readlines = true;
        } else if (strcmp(scenario, "typeahead_interrupt_then_return") == 0) {
            (void)ic_enable_typeahead(true);
            typeahead_two_readlines = true;
        } else if (strcmp(scenario, "typeahead_chunked_return") == 0) {
            (void)ic_enable_typeahead(true);
            if (!ic_typeahead_ingest_raw_input((const uint8_t*)"chunked ", 8) ||
                !ic_typeahead_ingest_raw_input((const uint8_t*)"command", 7) ||
                !ic_typeahead_ingest_raw_input((const uint8_t*)"\r", 1)) {
                return 7;
            }
        } else {
            return 2;
        }

        if (staged != NULL) {
            (void)ic_enable_typeahead(true);
            if (!ic_typeahead_ingest_raw_input(staged, staged_len)) {
                return 7;
            }
        }
    }

    char* line = NULL;
    if (external_pre_prompt_output) {
        ic_set_prompt_eol_mark("\n%");
        char* first = read_line("seed", NULL, "seed\r");
        if (first == NULL) {
            return 4;
        }
        ic_free(first);

        ic_mark_command_start();
        (void)fwrite(pre_prompt_output, sizeof(char), strlen(pre_prompt_output), stdout);
        (void)fflush(stdout);
        ic_mark_command_finished(0);

        line = read_line(prompt_text, NULL, NULL);
    } else if (history_interactive_triplet) {
        char* first = read_line(prompt_text, NULL, NULL);
        if (first == NULL) {
            return 4;
        }
        ic_free(first);
        emit_readline_step_done();

        char* second = read_line(prompt_text, NULL, NULL);
        if (second == NULL) {
            return 4;
        }
        ic_free(second);
        emit_readline_step_done();

        line = read_line(prompt_text, NULL, NULL);
    } else if (history_sort_cycle_nonpersistent) {
        char* first = read_line(prompt_text, NULL, NULL);
        if (first == NULL) {
            return 4;
        }
        emit_readline_step_done();

        char* second = read_line(prompt_text, NULL, NULL);
        if (second == NULL) {
            ic_free(first);
            return 4;
        }

        char payload[512];
        (void)snprintf(payload, sizeof(payload), "%s|%s", first, second);
        ic_free(first);
        ic_free(second);
        emit_result(payload);
        return 0;
    } else if (typeahead_two_readlines) {
        char* first = read_line(prompt_text, NULL, NULL);
        if (first == NULL) {
            return 4;
        }
        char* second = read_line(prompt_text, NULL, NULL);
        if (second == NULL) {
            ic_free(first);
            return 4;
        }

        const size_t payload_len = strlen(first) + strlen(second) + 2;
        char* payload = (char*)malloc(payload_len);
        if (payload == NULL) {
            ic_free(first);
            ic_free(second);
            return 8;
        }
        (void)snprintf(payload, payload_len, "%s|%s", first, second);
        ic_free(first);
        ic_free(second);
        emit_result(payload);
        free(payload);
        return 0;
    } else {
        line = read_line(prompt_text, inline_right_text, initial_input);
    }
    if (line == NULL) {
        return 3;
    }

    if (strcmp(scenario, "current_loop_advance_prompt") == 0 &&
        (!g_current_loop_advance_called || !g_current_loop_advance_succeeded)) {
        ic_free(line);
        return 8;
    }

    if (region_marking) {
        ic_mark_command_start();
        ic_term_write("region-output");
        ic_mark_command_finished(7);
    }

    emit_result(line);
    ic_free(line);
    return 0;
}

int main(int argc, char** argv) {
    if (argc != 2) {
        (void)fprintf(stderr, "usage: %s <scenario>\n", argv[0]);
        return 2;
    }
    int rc = run_case(argv[1]);
    // macOS can drop unread PTY output when the driver exits first.
    // Wait until the test harness reads all output.
    (void)fflush(stdout);
    (void)tcdrain(STDOUT_FILENO);
    return rc;
}

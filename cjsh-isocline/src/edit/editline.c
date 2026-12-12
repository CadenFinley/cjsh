/*
  editline.c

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

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <assert.h>
#include <ctype.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <time.h>
#include "attr.h"
#include "bbcode.h"
#include "fuzzy_match.h"  // IWYU pragma: keep
#include "keybindings.h"
#include "keycodes.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>  // IWYU pragma: keep
#endif

#include "common.h"
#include "completions.h"
#include "editline_viewport.h"  // IWYU pragma: keep
#include "env.h"
#include "env_internal.h"
#include "highlight.h"  // IWYU pragma: keep
#include "history.h"
#include "isocline.h"
#include "prompt_line_replacement.h"
#include "stringbuf.h"
#include "term.h"
#include "tty.h"
#include "undo.h"

//-------------------------------------------------------------
// The editor state
//-------------------------------------------------------------

// editor state
typedef struct edit_scrollbar_s {
    ssize_t first_row;  // relative to the input or extra content
    ssize_t column;
    ssize_t rows;
    ssize_t thumb_row;
    ssize_t thumb_rows;
    ssize_t display_count;
    ssize_t max_scroll;
    ssize_t scroll_offset;
    bool in_input;
    bool scroll_pending;
    bool pressed;
    bool dragging;
    bool discard_release;
    bool motion_reporting_added;
    bool focus_reporting_added;
    ssize_t drag_top;  // absolute terminal row, retained outside the viewport
    ssize_t drag_grab;
    ssize_t drag_last_row;
} edit_scrollbar_t;

static void edit_scrollbar_layout(edit_scrollbar_t* bar, ssize_t rows, ssize_t display_count,
                                  ssize_t max_scroll, ssize_t scroll_offset) {
    bar->rows = rows;
    bar->display_count = display_count;
    bar->max_scroll = max_scroll;
    bar->scroll_offset = scroll_offset;
    bar->scroll_pending = false;
    bar->thumb_rows =
        (ssize_t)((double)rows * (double)display_count / (double)(max_scroll + display_count));
    if (bar->thumb_rows < 1) {
        bar->thumb_rows = 1;
    }
    bar->thumb_row =
        (ssize_t)((double)(rows - bar->thumb_rows) * (double)scroll_offset / (double)max_scroll +
                  0.5);
}

static void edit_scrollbar_write_cell(ic_env_t* env, const edit_scrollbar_t* bar, ssize_t row) {
    const bool thumb = (row >= bar->thumb_row && row < bar->thumb_row + bar->thumb_rows);
    const bool utf8 = tty_is_utf8(env->tty);
    bbcode_style_open(env->bbcode, thumb ? "ic-emphasis" : "ic-diminish");
    term_write(env->term, thumb ? (utf8 ? "\xE2\x96\x88" : "#") : (utf8 ? "\xE2\x94\x82" : "|"));
    bbcode_style_close(env->bbcode, NULL);
}

// Menus redraw the same rows on each key. Keep their highlight attributes for the session.
typedef struct edit_highlight_cache_entry_s {
    char* text;     // the highlighted text
    ssize_t len;    // its length in bytes
    ssize_t start;  // visible range passed to the highlighter
    ssize_t end;
    attr_t* attrs;  // one attribute per byte of text
} edit_highlight_cache_entry_t;

#define EDIT_HIGHLIGHT_CACHE_MAX (128)

typedef struct editor_s {
    stringbuf_t* input;                   // current user input
    stringbuf_t* extra;                   // extra displayed info (for completion menu etc)
    stringbuf_t* status;                  // transient status message below the prompt
    stringbuf_t* status_shortcuts;        // shortcuts for the prompt
    stringbuf_t* mouse_status;            // mouse status for the prompt and menus
    stringbuf_t* hint;                    // hint displayed as part of the input
    stringbuf_t* hint_help;               // help for a hint.
    stringbuf_t* history_prefix;          // cached prefix before history navigation
    history_snapshot_t history_snapshot;  // shared by repeated Up/Down navigation
    ssize_t pos;                          // current cursor position in the input
    ssize_t cur_rows;                     // total logical rows for input and extra content
    ssize_t input_rows;                   // logical prompt/input rows before status/help content
    ssize_t cur_row;                      // logical row that has the cursor (0 based, relative to
                                          // the prompt)
    ssize_t view_first_row;               // first logical input row in the current viewport
    ssize_t view_rows;                    // total rows physically rendered in the current viewport
    ssize_t view_input_rows;              // physically rendered prompt/input rows in the viewport
    ssize_t termw;
    ssize_t inputw;  // input layout width, reserving space for a visible scrollbar
    ssize_t termh;
    edit_scrollbar_t input_scrollbar;
    bool modified;               // has a modification happened? (used for history navigation
                                 // for example)
    bool disable_undo;           // temporarily disable auto undo (for history search)
    bool refresh_suppressed;     // batch screen updates during high-volume input
    bool refresh_pending;        // remember to refresh when suppression lifts
    ssize_t paste_known_prefix;  // during a paste, input bytes unchanged since the last undo state
    bool main_key_dispatch;      // the main loop handles a key and no nested menu has read one
    bool burst_key;              // the key only edits text, so its redraw can wait for typeahead
    bool refresh_deferred;       // typeahead postponed a hint and redraw until the input is idle
    bool completion_auto_menu_visible;         // passive list owned by the main editor
    bool completion_auto_menu_dismissed;       // Escape suppresses passive menus until explicit
                                               // completion
    bool completion_menu_maximized;            // reset when the active/passive menu closes
    bool completion_menu_active;               // an interactive completion menu owns input
    ssize_t completion_auto_menu_header_rows;  // passive layout used for click activation
    ssize_t completion_auto_menu_item_rows;
    ssize_t completion_auto_menu_rows;
    ssize_t view_menu_status_rows;
    bool clear_to_end_on_refresh;
    bool history_prefix_active;      // whether prefix-prioritized history is active
    bool request_submit;             // request submission of current line
    bool force_linear_line_numbers;  // final render should drop relative numbering styling
    bool status_message_refresh_pending;
    int64_t last_activity_ms;            // last non-resize input, including input handled by menus
    int64_t idle_deadline_ms;            // shared idle deadline for the editor and nested menus
    int64_t refresh_deadline_ms;         // next prompt refresh tick
    int64_t status_message_deadline_ms;  // next delayed status refresh
    ssize_t history_idx;                 // current index in the history
    bool last_arg_yank_active;           // whether yank-last-arg is cycling through history
    ssize_t last_arg_yank_history_idx;   // history index currently used for yank-last-arg
    ssize_t last_arg_yank_start;         // insertion start for yank-last-arg replacement
    ssize_t last_arg_yank_end;           // insertion end for yank-last-arg replacement
    editstate_t* undo;                   // undo buffer
    editstate_t* redo;                   // redo buffer
    const char* prompt_text;             // text of the prompt before the prompt marker
    char* prompt_prefix_text;     // cached multi-line prompt prefix (everything before last line)
    ssize_t prompt_prefix_lines;  // number of prefix lines emitted for prompt
    bool prompt_begins_with_newline;       // prompt started with a leading newline
    bool replace_prompt_line_with_number;  // should row 0 use line numbers instead of prompt text?
    bool
        force_prompt_text_visible;  // temporarily prevent prompt replacement (e.g., search prompts)
    const char* inline_right_text;  // inline right-aligned text on input line
    ssize_t inline_right_width;     // cached width of inline right text
    ssize_t line_number_column_width;  // cached total prefix width when line numbers are shown
    char* rendered_hint_snapshot;      // most recent hint text that was rendered on screen
    ssize_t last_screen_cursor_row;    // absolute cursor row, kept current across redraws
    ssize_t last_screen_cursor_col;    // absolute cursor column, kept current across redraws
    bool last_screen_cursor_known;     // whether absolute cursor position cache is valid
    bool input_scrollbar_cursor_query_attempted;    // prime the cache once before waiting for input
    ic_mouse_clicking_mode_t mouse_reporting_mode;  // per-session mouse capture strategy
    bool mouse_reporting_enabled;             // whether terminal mouse capture is currently on
    bool mouse_reporting_manual_enabled;      // user/default preference for this session
    bool mouse_reporting_auto_suspended;      // smart mode auto-disabled mouse capture
    bool mouse_terminal_selection_extra;      // rendered extra rows should select in the terminal
    bool mouse_terminal_selection_suspended;  // pause repainting until selection is acted on
    bool mouse_focus_reporting_enabled;       // focus-in/focus-out reporting (CSI I/O) enabled
    ssize_t mouse_capture_depth;              // nested mouse tracking enablement depth
    bool mouse_left_button_down;              // track click origins for terminals without motion
    bool input_scrollbar_suppressed;          // omit the scrollbar from submitted output
    ssize_t mouse_left_press_column;
    ssize_t mouse_left_press_row;
    alloc_t* mem;  // allocator
    // caches
    attrbuf_t* attrs;  // reuse attribute buffers
    attrbuf_t* attrs_extra;
    edit_highlight_cache_entry_t* highlight_cache;  // EDIT_HIGHLIGHT_CACHE_MAX entries
    ssize_t highlight_cache_count;
} editor_t;

static void edit_highlight_cache_clear(editor_t* eb) {
    for (ssize_t i = 0; i < eb->highlight_cache_count; i++) {
        mem_free(eb->mem, eb->highlight_cache[i].text);
        mem_free(eb->mem, eb->highlight_cache[i].attrs);
    }
    eb->highlight_cache_count = 0;
}

static ssize_t count_logical_lines(stringbuf_t* sbuf);

static bool has_continuation_prompt_marker(const ic_env_t* env) {
    return (env != NULL && env->cprompt_marker != NULL && env->cprompt_marker[0] != '\0');
}

static bool line_numbers_enabled(const ic_env_t* env) {
    if (env == NULL || !env->show_line_numbers) {
        return false;
    }
    if (has_continuation_prompt_marker(env) && !env->allow_line_numbers_with_continuation_prompt) {
        return false;
    }
    return true;
}

static bool prompt_line_should_use_line_numbers(const ic_env_t* env, const editor_t* eb) {
    if (env == NULL || eb == NULL) {
        return false;
    }

    if (eb->force_prompt_text_visible) {
        return false;
    }

    ic_prompt_line_replacement_state_t predicate = {
        .replace_prompt_line_with_line_number = env->replace_prompt_line_with_line_number,
        .prompt_has_prefix_lines = (eb->prompt_prefix_lines > 0),
        .prompt_begins_with_newline = eb->prompt_begins_with_newline,
        .line_numbers_enabled = line_numbers_enabled(env),
        .input_has_content = (eb->input != NULL && sbuf_len(eb->input) > 0),
    };

    return ic_prompt_line_replacement_should_activate(&predicate);
}

static bool edit_completion_click_accept_enabled(const ic_env_t* env) {
    return (env != NULL && env->completion_click_accept_enabled);
}

static void edit_generate_completions(ic_env_t* env, editor_t* eb, bool autotab);
static void edit_refresh_completion_auto_menu(ic_env_t* env, editor_t* eb, bool delay_hint);
static void edit_history_search_with_current_line(ic_env_t* env, editor_t* eb);
static void edit_command_palette(ic_env_t* env, editor_t* eb);
static void edit_history_prev(ic_env_t* env, editor_t* eb);
static void edit_history_next(ic_env_t* env, editor_t* eb);
static void edit_yank_last_arg(ic_env_t* env, editor_t* eb);
static void edit_clear_history_preview(editor_t* eb);
static void edit_clear(ic_env_t* env, editor_t* eb);
static void edit_clear_with_prompt_prefix(ic_env_t* env, editor_t* eb, ssize_t prompt_prefix_lines);
static void edit_clear_screen(ic_env_t* env, editor_t* eb);
static void edit_undo_restore(ic_env_t* env, editor_t* eb);
static void edit_redo_restore(ic_env_t* env, editor_t* eb);
static void edit_show_help(ic_env_t* env, editor_t* eb);
static void edit_cursor_left(ic_env_t* env, editor_t* eb);
static void edit_cursor_right(ic_env_t* env, editor_t* eb);
static void edit_cursor_row_up(ic_env_t* env, editor_t* eb);
static void edit_history_prev_with_spell(ic_env_t* env, editor_t* eb);
static void edit_cursor_row_down(ic_env_t* env, editor_t* eb);
static void edit_cursor_line_start(ic_env_t* env, editor_t* eb);
static void edit_cursor_line_end(ic_env_t* env, editor_t* eb);
static void edit_cursor_ctrl_a(ic_env_t* env, editor_t* eb);
static void edit_cursor_ctrl_e(ic_env_t* env, editor_t* eb);
static void edit_cursor_prev_word(ic_env_t* env, editor_t* eb);
static void edit_cursor_next_word(ic_env_t* env, editor_t* eb);
static void edit_cursor_to_start(ic_env_t* env, editor_t* eb);
static void edit_cursor_to_end(ic_env_t* env, editor_t* eb);
static void edit_cursor_match_brace(ic_env_t* env, editor_t* eb);
static void edit_backspace(ic_env_t* env, editor_t* eb);
static void edit_delete_char(ic_env_t* env, editor_t* eb);
static void edit_delete_to_end_of_word(ic_env_t* env, editor_t* eb);
static void edit_delete_to_start_of_ws_word(ic_env_t* env, editor_t* eb);
static void edit_delete_to_start_of_word(ic_env_t* env, editor_t* eb);
static void edit_delete_to_start_of_line(ic_env_t* env, editor_t* eb);
static void edit_delete_to_end_of_line(ic_env_t* env, editor_t* eb);
static void edit_swap_char(ic_env_t* env, editor_t* eb);
static void edit_insert_char(ic_env_t* env, editor_t* eb, char c);
static void edit_insert_auto_indented_linefeed(ic_env_t* env, editor_t* eb);
static bool edit_try_expand_abbreviation(ic_env_t* env, editor_t* eb, bool boundary_char_present,
                                         bool modification_started);
static void edit_refresh(ic_env_t* env, editor_t* eb);
static void edit_refresh_hint(ic_env_t* env, editor_t* eb);
static void redraw_prompt_prefix_lines(ic_env_t* env, editor_t* eb);
static bool edit_handle_mouse_click(ic_env_t* env, editor_t* eb, const char* rendered_hint);
static bool edit_mouse_event_to_target_rowcol(ic_env_t* env, editor_t* eb,
                                              const tty_mouse_event_t* mouse_event,
                                              ssize_t* target_row, ssize_t* target_col,
                                              bool* clicked_above_viewport);
static bool edit_key_is_mouse_toggle_binding(const ic_env_t* env, code_t key);
static void edit_set_mouse_reporting_enabled(ic_env_t* env, editor_t* eb, bool enabled);
static void edit_toggle_mouse_reporting(ic_env_t* env, editor_t* eb);
static void edit_reset_mouse_reporting_session(ic_env_t* env, editor_t* eb, bool apply_default);
static void edit_scrollbar_release(ic_env_t* env, editor_t* eb, edit_scrollbar_t* bar);
static bool edit_try_spell_correct_on_enter(ic_env_t* env, editor_t* eb);

static void edit_reset_last_arg_state(editor_t* eb) {
    if (eb == NULL) {
        return;
    }
    eb->last_arg_yank_active = false;
    eb->last_arg_yank_history_idx = 0;
    eb->last_arg_yank_start = 0;
    eb->last_arg_yank_end = 0;
}

static bool key_action_execute(ic_env_t* env, editor_t* eb, ic_key_action_t action, code_t key) {
    switch (action) {
        case IC_KEY_ACTION_NONE:
            return true;
        case IC_KEY_ACTION_COMPLETE:
            edit_generate_completions(env, eb, false);
            return true;
        case IC_KEY_ACTION_HISTORY_SEARCH:
            edit_history_search_with_current_line(env, eb);
            return true;
        case IC_KEY_ACTION_COMMAND_PALETTE:
            edit_command_palette(env, eb);
            return true;
        case IC_KEY_ACTION_HISTORY_PREV:
            if (key == WITH_SHIFT(KEY_UP)) {
                edit_history_prev_with_spell(env, eb);
            } else {
                edit_history_prev(env, eb);
            }
            return true;
        case IC_KEY_ACTION_HISTORY_NEXT:
            edit_history_next(env, eb);
            return true;
        case IC_KEY_ACTION_CLEAR_SCREEN:
            edit_clear_screen(env, eb);
            return true;
        case IC_KEY_ACTION_UNDO:
            edit_undo_restore(env, eb);
            return true;
        case IC_KEY_ACTION_REDO:
            edit_redo_restore(env, eb);
            return true;
        case IC_KEY_ACTION_SHOW_HELP:
            edit_show_help(env, eb);
            return true;
        case IC_KEY_ACTION_CURSOR_LEFT:
            edit_cursor_left(env, eb);
            return true;
        case IC_KEY_ACTION_CURSOR_RIGHT_OR_COMPLETE:
            if (!env->completion_auto_menu && eb->pos == sbuf_len(eb->input)) {
                edit_generate_completions(env, eb, false);
            } else {
                edit_cursor_right(env, eb);
            }
            return true;
        case IC_KEY_ACTION_CURSOR_UP:
            edit_cursor_row_up(env, eb);
            return true;
        case IC_KEY_ACTION_CURSOR_DOWN:
            edit_cursor_row_down(env, eb);
            return true;
        case IC_KEY_ACTION_CURSOR_LINE_START:
            if (key == KEY_CTRL_A) {
                edit_cursor_ctrl_a(env, eb);
            } else {
                edit_cursor_line_start(env, eb);
            }
            return true;
        case IC_KEY_ACTION_CURSOR_LINE_END:
            if (key == KEY_CTRL_E) {
                edit_cursor_ctrl_e(env, eb);
            } else {
                edit_cursor_line_end(env, eb);
            }
            return true;
        case IC_KEY_ACTION_CURSOR_WORD_PREV:
            edit_cursor_prev_word(env, eb);
            return true;
        case IC_KEY_ACTION_CURSOR_WORD_NEXT_OR_COMPLETE:
            if (!env->completion_auto_menu && eb->pos == sbuf_len(eb->input)) {
                edit_generate_completions(env, eb, false);
            } else {
                edit_cursor_next_word(env, eb);
            }
            return true;
        case IC_KEY_ACTION_CURSOR_INPUT_START:
            edit_cursor_to_start(env, eb);
            return true;
        case IC_KEY_ACTION_CURSOR_INPUT_END:
            edit_cursor_to_end(env, eb);
            return true;
        case IC_KEY_ACTION_CURSOR_MATCH_BRACE:
            edit_cursor_match_brace(env, eb);
            return true;
        case IC_KEY_ACTION_DELETE_BACKWARD:
            edit_backspace(env, eb);
            return true;
        case IC_KEY_ACTION_DELETE_FORWARD:
            edit_delete_char(env, eb);
            return true;
        case IC_KEY_ACTION_DELETE_WORD_END:
            edit_delete_to_end_of_word(env, eb);
            return true;
        case IC_KEY_ACTION_DELETE_WORD_START_WS:
            edit_delete_to_start_of_ws_word(env, eb);
            return true;
        case IC_KEY_ACTION_DELETE_WORD_START:
            edit_delete_to_start_of_word(env, eb);
            return true;
        case IC_KEY_ACTION_DELETE_LINE_START:
            edit_delete_to_start_of_line(env, eb);
            return true;
        case IC_KEY_ACTION_DELETE_LINE_END:
            edit_delete_to_end_of_line(env, eb);
            return true;
        case IC_KEY_ACTION_TRANSPOSE_CHARS:
            edit_swap_char(env, eb);
            return true;
        case IC_KEY_ACTION_YANK_LAST_ARG:
            edit_yank_last_arg(env, eb);
            return true;
        case IC_KEY_ACTION_INSERT_NEWLINE:
            if (!env->singleline_only) {
                edit_insert_char(env, eb, '\n');
            }
            return true;
        case IC_KEY_ACTION_TOGGLE_MOUSE_REPORTING:
            edit_toggle_mouse_reporting(env, eb);
            return true;
        default:
            break;
    }
    return false;
}

static bool key_binding_lookup_action(const ic_env_t* env, code_t key,
                                      ic_key_action_t* action_out) {
    if (env == NULL || env->key_binding_count <= 0 || env->key_bindings == NULL) {
        return false;
    }
    for (ssize_t i = 0; i < env->key_binding_count; ++i) {
        const ic_key_binding_entry_t* entry = &env->key_bindings[i];
        if (entry->key == key) {
            if (action_out != NULL) {
                *action_out = entry->action;
            }
            return true;
        }
    }
    return false;
}

static bool edit_key_resets_last_arg_state(const ic_env_t* env, code_t key) {
    if (key == KEY_NONE || key >= KEY_EVENT_BASE) {
        return false;
    }
    ic_key_action_t action = IC_KEY_ACTION__MAX;
    if (key_binding_lookup_action(env, key, &action)) {
        return (action != IC_KEY_ACTION_YANK_LAST_ARG);
    }
    if (key == WITH_ALT('.') || key == WITH_ALT('_')) {
        return false;
    }
    return true;
}

static bool key_binding_execute(ic_env_t* env, editor_t* eb, code_t key) {
    if (env == NULL || env->key_binding_count <= 0) {
        return false;
    }
    ic_key_action_t action = IC_KEY_ACTION__MAX;
    if (key_binding_lookup_action(env, key, &action)) {
        if (action == IC_KEY_ACTION_NONE) {
            return true;
        }
        if (action == IC_KEY_ACTION_RUNOFF) {
            // Call the unhandled key handler directly
            if (env->unhandled_key_handler != NULL) {
                return env->unhandled_key_handler(key, env->unhandled_key_arg);
            }
            return false;
        }
        return key_action_execute(env, eb, action, key);
    }
    return false;
}

//-------------------------------------------------------------
// Main edit line
//-------------------------------------------------------------
static bool insert_initial_input(const char* initial_input, editor_t* eb, size_t cursor_pos,
                                 bool cursor_pos_set);  // defined below

static void edit_set_rendered_hint_snapshot(editor_t* eb, const char* hint_text) {
    if (eb == NULL || eb->mem == NULL) {
        return;
    }

    if (eb->rendered_hint_snapshot != NULL) {
        mem_free(eb->mem, eb->rendered_hint_snapshot);
        eb->rendered_hint_snapshot = NULL;
    }

    if (hint_text != NULL && hint_text[0] != '\0') {
        eb->rendered_hint_snapshot = mem_strdup(eb->mem, hint_text);
    }
}

static char* edit_line(ic_env_t* env, const char* prompt_text,
                       const char* inline_right_text);  // defined at bottom
static bool sbuf_ends_with_newline(stringbuf_t* sbuf);
static bool edit_update_status_message(ic_env_t* env, editor_t* eb);

static int64_t edit_monotonic_time_ms(void) {
#if defined(_WIN32)
    return (int64_t)GetTickCount64();
#else
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) == 0) {
        return ((int64_t)now.tv_sec * 1000) + ((int64_t)now.tv_nsec / 1000000);
    }
    return (int64_t)time(NULL) * 1000;
#endif
}

static long edit_milliseconds_until(int64_t deadline_ms) {
    int64_t remaining = deadline_ms - edit_monotonic_time_ms();
    if (remaining <= 0) {
        return 0;
    }
    if (remaining > LONG_MAX) {
        return LONG_MAX;
    }
    return (long)remaining;
}

static int64_t edit_deadline_after(int64_t start_ms, long delay_ms) {
    if (delay_ms <= 0) {
        return 0;
    }
    if (start_ms > INT64_MAX - (int64_t)delay_ms) {
        return INT64_MAX;
    }
    return start_ms + (int64_t)delay_ms;
}

static void edit_note_input_activity(ic_env_t* env, editor_t* eb) {
    if (env == NULL || eb == NULL) {
        return;
    }
    eb->last_activity_ms = edit_monotonic_time_ms();
    eb->idle_deadline_ms = edit_deadline_after(eb->last_activity_ms, env->idle_timeout);
}

// An unfocused editor skips refresh ticks. The overdue tick runs when focus returns.
static bool edit_prompt_refresh_enabled(const ic_env_t* env) {
    return env->prompt_refresh_interval > 0 && env->prompt_refresh_callback != NULL &&
           !tty_focus_lost(env->tty);
}

ic_public bool ic_schedule_status_message_refresh(void) {
    ic_env_t* env = ic_get_env();
    if (env == NULL || env->current_editor == NULL || env->status_message_debounce <= 0) {
        return false;
    }
    editor_t* eb = env->current_editor;
    eb->status_message_deadline_ms =
        edit_deadline_after(edit_monotonic_time_ms(), env->status_message_debounce);
    eb->status_message_refresh_pending = true;
    return true;
}

ic_public bool ic_status_message_refresh_is_due(void) {
    ic_env_t* env = ic_get_env();
    return env != NULL && env->status_message_debounce_active;
}

ic_public void ic_cancel_status_message_refresh(void) {
    ic_env_t* env = ic_get_env();
    if (env != NULL && env->current_editor != NULL) {
        env->current_editor->status_message_refresh_pending = false;
    }
}

// Run a due prompt refresh tick. Return false while the tick is not due or must wait.
static bool edit_run_prompt_refresh(ic_env_t* env, editor_t* eb) {
    if (edit_milliseconds_until(eb->refresh_deadline_ms) > 0) {
        return false;
    }
    // Read queued input first. The tick stays due, so the next wait does not block.
    if (tty_input_pending(env->tty)) {
        return false;
    }
    eb->refresh_deadline_ms =
        edit_deadline_after(edit_monotonic_time_ms(), env->prompt_refresh_interval);
    // A repaint would erase a native terminal selection, so skip this tick.
    if (eb->mouse_terminal_selection_suspended) {
        return false;
    }
    env->prompt_refresh_callback(env->prompt_refresh_arg);
    return true;
}

// Menus run nested input loops, so they must share the editor's idle deadline instead of
// blocking indefinitely. A false return tells the menu to cancel and return to the main loop,
// which then completes the readline with an idle disposition.
static void edit_process_readline_event(ic_env_t* env);

static bool edit_menu_read_key(ic_env_t* env, editor_t* eb, code_t* code) {
    if (env == NULL || eb == NULL || code == NULL || env->tty == NULL) {
        return false;
    }
    // A nested menu owns its redraws. The main loop rules for deferral and status stop here.
    eb->main_key_dispatch = false;
    while (true) {
        long idle_remaining =
            (env->idle_timeout > 0 ? edit_milliseconds_until(eb->idle_deadline_ms) : -1);
        if (idle_remaining == 0) {
            return false;
        }
        const bool wait_for_completions = eb->completion_menu_active &&
                                          !eb->mouse_terminal_selection_suspended &&
                                          completions_has_pending(env->completions);
        const long wait = wait_for_completions && (idle_remaining < 0 || idle_remaining > 20)
                              ? 20
                              : idle_remaining;
        if (tty_read_timeout(env->tty, wait, code)) {
            if (*code == KEY_EVENT_READLINE) {
                env->readline_event_pending = true;
                edit_process_readline_event(env);
                continue;
            }
            if (*code == KEY_EVENT_STOP || *code == KEY_EVENT_INTERRUPT) {
                // Unwind nested menus before the outer editor handles signals.
                tty_code_pushback(env->tty, *code);
                *code = KEY_ESC;
                return false;
            }
            if (*code != KEY_EVENT_RESIZE) {
                edit_note_input_activity(env, eb);
            }
            return true;
        }
        if (env->idle_timeout > 0 && edit_milliseconds_until(eb->idle_deadline_ms) == 0) {
            return false;
        }
        if (wait_for_completions && completions_poll(env->completions)) {
            *code = IC_KEY_EVENT_COMPLETION_READY;
            return true;
        }
    }
}

ic_private char* ic_editline(ic_env_t* env, const char* prompt_text,
                             const char* inline_right_text) {
    (void)tty_start_raw(env->tty);
    tty_enable_typeahead_capture_mode(env->tty, env->typeahead_enabled);
    term_start_raw(env->term);
    char* line = edit_line(env, prompt_text, inline_right_text);
    const bool idle_timeout = (env->last_readline_disposition == IC_READLINE_DISPOSITION_IDLE);
    term_end_raw(env->term, false);
    tty_end_raw(env->tty);
    if (!idle_timeout) {
        term_writeln(env->term, "");
    }
    // A final redraw callback may have queued another message. The editor has
    // now been released, so drain it without invoking any more render callbacks.
    if (env->notifications != NULL) {
        ic_term_abort_input_region(env);
        term_write(env->term, sbuf_string(env->notifications));
        sbuf_free(env->notifications);
        env->notifications = NULL;
    }
    term_flush(env->term);
    term_set_track_output(env->term, true);
    term_reset_line_state(env->term);
    return line;
}

//-------------------------------------------------------------
// Undo/Redo
//-------------------------------------------------------------

// capture the current edit state
static bool editor_capture(editor_t* eb, editstate_t** es) {
    if (!eb->disable_undo) {
        return editstate_capture(eb->mem, es, sbuf_string(eb->input), sbuf_len(eb->input), eb->pos);
    }
    return false;
}

static void editor_undo_capture(editor_t* eb) {
    if (!eb->refresh_suppressed) {
        editor_capture(eb, &eb->undo);
        return;
    }
    // A paste only inserts at the cursor between two undo states. The bytes before the
    // previous insert position are unchanged, so each state costs O(1) instead of O(n).
    if (!eb->disable_undo &&
        editstate_capture_known_prefix(eb->mem, &eb->undo, sbuf_string(eb->input),
                                       sbuf_len(eb->input), eb->pos, eb->paste_known_prefix)) {
        eb->paste_known_prefix = eb->pos;
    }
}

static void editor_undo_forget(editor_t* eb) {
    if (eb->disable_undo) {
        return;
    }
    editstate_forget(eb->mem, &eb->undo);
}

static void editor_restore(editor_t* eb, editstate_t** from, editstate_t** to) {
    if (eb->disable_undo) {
        return;
    }
    if (*from == NULL) {
        return;
    }
    const char* input;
    const bool captured = (to != NULL && editor_capture(eb, to));
    if (!editstate_restore(eb->mem, from, &input, &eb->pos)) {
        if (captured) {
            editstate_forget(eb->mem, to);
        }
        return;
    }
    sbuf_replace(eb->input, input);
    mem_free(eb->mem, input);
    eb->modified = false;
}

static void editor_undo_restore(editor_t* eb, bool with_redo) {
    editor_restore(eb, &eb->undo, (with_redo ? &eb->redo : NULL));
}

static void editor_redo_restore(editor_t* eb) {
    editor_restore(eb, &eb->redo, &eb->undo);
    eb->modified = false;
}

static void editor_start_modify_internal(editor_t* eb, bool preserve_last_arg_state) {
    editor_undo_capture(eb);
    editstate_done(eb->mem, &eb->redo);  // clear redo
    eb->modified = true;
    // Clear history preview when user starts modifying input
    edit_clear_history_preview(eb);
    if (!preserve_last_arg_state) {
        edit_reset_last_arg_state(eb);
    }
}

static void editor_start_modify(editor_t* eb) {
    editor_start_modify_internal(eb, false);
}

static void editor_start_modify_preserve_last_arg(editor_t* eb) {
    editor_start_modify_internal(eb, true);
}

static bool editor_pos_is_at_end(editor_t* eb) {
    return (eb->pos == sbuf_len(eb->input));
}

//-------------------------------------------------------------
// Row/Column width and positioning
//-------------------------------------------------------------

#include "editline_layout.c"

//-------------------------------------------------------------
// Spelling correction
//-------------------------------------------------------------

#include "editline_spell.c"

//-------------------------------------------------------------
// Prompt rendering
//-------------------------------------------------------------

#include "editline_prompt.c"

//-------------------------------------------------------------
// Refresh
//-------------------------------------------------------------

#include "editline_refresh.c"

//-------------------------------------------------------------
// Edit operations
//-------------------------------------------------------------

#include "editline_ops.c"

//-------------------------------------------------------------
// Help
//-------------------------------------------------------------

#include "editline_help.c"

//-------------------------------------------------------------
// Status hints and mouse reporting
//-------------------------------------------------------------

#include "editline_mouse.c"

//-------------------------------------------------------------
// Menu helpers
//-------------------------------------------------------------

#include "editline_menu.c"

//-------------------------------------------------------------
// History
//-------------------------------------------------------------

#include "editline_history.c"

//-------------------------------------------------------------
// Command palette
//-------------------------------------------------------------

#include "editline_command_palette.c"

//-------------------------------------------------------------
// Application-provided menus
//-------------------------------------------------------------

#include "editline_custom_menu.c"

//-------------------------------------------------------------
// Completion
//-------------------------------------------------------------

#include "editline_completion.c"

//-------------------------------------------------------------
// Edit line: main edit loop
//-------------------------------------------------------------

#include "editline_loop.c"

//-------------------------------------------------------------
// Public API for buffer control during readline
//-------------------------------------------------------------

#include "editline_api.c"

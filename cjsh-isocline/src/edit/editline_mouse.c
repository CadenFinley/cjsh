/*
  editline_mouse.c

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

/* Status hints and mouse reporting control.
   This file is included in editline.c. */

enum {
    EDIT_STATUS_HINT_BUFFER_LEN = 512,
    EDIT_STATUS_HINT_KEYS_LEN = 128
};

static char* edit_escape_status_fragment(alloc_t* mem, const char* text) {
    if (mem == NULL || text == NULL) {
        return NULL;
    }

    const ssize_t len = ic_strlen(text);
    if (len < 0) {
        return NULL;
    }

    ssize_t extra = 0;
    for (ssize_t i = 0; i < len; ++i) {
        const char ch = text[i];
        if (ch == '[' || ch == '\\') {
            extra++;
        }
    }

    char* escaped = mem_malloc_tp_n(mem, char, (size_t)len + (size_t)extra + 1);
    if (escaped == NULL) {
        return NULL;
    }

    char* dest = escaped;
    for (ssize_t i = 0; i < len; ++i) {
        unsigned char uch = (unsigned char)text[i];
        char ch = ((uch < 0x20 || uch == 0x7F) ? ' ' : (char)uch);
        if (ch == '[' || ch == '\\') {
            *dest++ = '\\';
        }
        *dest++ = ch;
    }
    *dest = '\0';
    return escaped;
}

static bool edit_format_spell_status_hint(ic_env_t* env, editor_t* eb, char* buffer,
                                          size_t buflen) {
    if (env == NULL || eb == NULL || buffer == NULL || buflen == 0 || eb->input == NULL ||
        env->completions == NULL) {
        return false;
    }

    buffer[0] = '\0';

    if (eb->pos <= 0 || completions_count(env->completions) <= 0) {
        return false;
    }

    const char* input = sbuf_string(eb->input);
    if (input == NULL) {
        return false;
    }

    const char* replacement = NULL;
    ssize_t replacement_start = 0;
    if (!edit_completion_is_current_word_spell(env, eb, 0, &replacement, &replacement_start)) {
        return false;
    }

    char* original = mem_strndup(env->mem, input + replacement_start, eb->pos - replacement_start);
    if (original == NULL) {
        return false;
    }

    if (strcmp(original, replacement) == 0) {
        mem_free(env->mem, original);
        return false;
    }

    char* escaped_original = edit_escape_status_fragment(env->mem, original);
    char* escaped_replacement = edit_escape_status_fragment(env->mem, replacement);
    mem_free(env->mem, original);

    if (escaped_original == NULL || escaped_replacement == NULL) {
        mem_free(env->mem, escaped_original);
        mem_free(env->mem, escaped_replacement);
        return false;
    }

    char completion_keys[EDIT_STATUS_HINT_KEYS_LEN];
    format_binding_keys(env, IC_KEY_ACTION_COMPLETE, NULL, completion_keys, sizeof(completion_keys),
                        true);

    int written = snprintf(buffer, buflen, "[ic-status]spell: %s -> %s  accept: %s[/]",
                           escaped_original, escaped_replacement, completion_keys);

    mem_free(env->mem, escaped_original);
    mem_free(env->mem, escaped_replacement);

    if (written < 0) {
        buffer[0] = '\0';
        return false;
    }

    return true;
}

static bool edit_format_default_status_hints(ic_env_t* env, char* buffer, size_t buflen) {
    if (env == NULL || buffer == NULL || buflen == 0) {
        return false;
    }

    char completion_keys[EDIT_STATUS_HINT_KEYS_LEN];
    char history_search_keys[EDIT_STATUS_HINT_KEYS_LEN];
    char command_palette_keys[EDIT_STATUS_HINT_KEYS_LEN];
    char help_keys[EDIT_STATUS_HINT_KEYS_LEN];

    format_binding_keys(env, IC_KEY_ACTION_COMPLETE, NULL, completion_keys, sizeof(completion_keys),
                        true);
    format_binding_keys(env, IC_KEY_ACTION_HISTORY_SEARCH, NULL, history_search_keys,
                        sizeof(history_search_keys), true);
    format_binding_keys(env, IC_KEY_ACTION_COMMAND_PALETTE, NULL, command_palette_keys,
                        sizeof(command_palette_keys), true);
    format_binding_keys(env, IC_KEY_ACTION_SHOW_HELP, NULL, help_keys, sizeof(help_keys), true);

    int written = snprintf(buffer, buflen, "[ic-status]complete: %s  search: %s  help: %s[/]",
                           completion_keys, history_search_keys, help_keys);
    if (written < 0) {
        buffer[0] = '\0';
        return false;
    }
    return true;
}

static void edit_format_mouse_enabled_status_hint(ic_env_t* env, bool include_disable_hint,
                                                  char* buffer, size_t buflen) {
    if (buffer == NULL || buflen == 0) {
        return;
    }

    if (include_disable_hint) {
        char mouse_toggle_keys[EDIT_STATUS_HINT_KEYS_LEN];
        format_binding_keys(env, IC_KEY_ACTION_TOGGLE_MOUSE_REPORTING, NULL, mouse_toggle_keys,
                            sizeof(mouse_toggle_keys), true);
        if (mouse_toggle_keys[0] != '\0' && strcmp(mouse_toggle_keys, "(unbound)") != 0 &&
            snprintf(buffer, buflen, "Mouse clicking is enabled (press %s to disable)",
                     mouse_toggle_keys) >= 0) {
            return;
        }
    }

    (void)ic_strncpy(buffer, (ssize_t)buflen, "Mouse clicking is enabled", (ssize_t)buflen - 1);
}

static ic_mouse_clicking_mode_t edit_normalize_mouse_mode(ic_mouse_clicking_mode_t mode) {
    switch (mode) {
        case IC_MOUSE_CLICKING_DISABLED:
        case IC_MOUSE_CLICKING_SIMPLE:
        case IC_MOUSE_CLICKING_SMART:
        case IC_MOUSE_CLICKING_MENU_ONLY:
            return mode;
        default:
            return IC_MOUSE_CLICKING_SMART;
    }
}

static bool edit_mouse_mode_supports_editing_capture(ic_mouse_clicking_mode_t mode) {
    const ic_mouse_clicking_mode_t normalized = edit_normalize_mouse_mode(mode);
    return (normalized == IC_MOUSE_CLICKING_SIMPLE || normalized == IC_MOUSE_CLICKING_SMART);
}

static bool edit_mouse_mode_is_menu_only(ic_mouse_clicking_mode_t mode) {
    return (edit_normalize_mouse_mode(mode) == IC_MOUSE_CLICKING_MENU_ONLY);
}

static bool edit_mouse_capture_should_be_enabled(const editor_t* eb) {
    if (eb == NULL) {
        return false;
    }

    if (!edit_mouse_mode_supports_editing_capture(eb->mouse_reporting_mode) ||
        !eb->mouse_reporting_manual_enabled) {
        return false;
    }

    if (eb->mouse_reporting_mode == IC_MOUSE_CLICKING_SMART && eb->mouse_reporting_auto_suspended) {
        return false;
    }

    return true;
}

static void edit_set_mouse_focus_reporting(ic_env_t* env, editor_t* eb, bool enabled) {
    if (eb == NULL) {
        return;
    }

    if (eb->mouse_focus_reporting_enabled == enabled) {
        return;
    }

    if (env == NULL || env->term == NULL || !term_is_interactive(env->term)) {
        eb->mouse_focus_reporting_enabled = false;
        return;
    }

    term_write(env->term, (enabled ? "\x1b[?1004h" : "\x1b[?1004l"));
    term_flush(env->term);
    eb->mouse_focus_reporting_enabled = enabled;
    // Focus can change while reports are off. Assume focus until the next report.
    if (enabled) {
        tty_set_focus_lost(env->tty, false);
    }
}

static bool edit_enable_mouse_tracking(ic_env_t* env, editor_t* eb) {
    if (env == NULL || eb == NULL || env->term == NULL || !term_is_interactive(env->term)) {
        return false;
    }

    if (eb->mouse_capture_depth == 0) {
        term_write(env->term, "\x1b[?1000h\x1b[?1006h");
        if (eb->mouse_reporting_mode == IC_MOUSE_CLICKING_SMART) {
            term_write(env->term, "\x1b[?1002h");
        }
        term_flush(env->term);
    }

    if (eb->mouse_capture_depth < SSIZE_MAX) {
        eb->mouse_capture_depth++;
    }
    return true;
}

static void edit_force_mouse_tracking_disabled(ic_env_t* env, editor_t* eb) {
    if (eb == NULL) {
        return;
    }

    edit_scrollbar_release(env, eb, &eb->input_scrollbar);
    eb->mouse_capture_depth = 0;
    eb->mouse_left_button_down = false;

    if (env == NULL || env->term == NULL || !term_is_interactive(env->term)) {
        return;
    }

    term_write(env->term, "\x1b[?1002l\x1b[?1000l\x1b[?1006l");
    term_flush(env->term);
}

static void edit_disable_mouse_tracking(ic_env_t* env, editor_t* eb, bool enabled) {
    if (!enabled || env == NULL || eb == NULL || env->term == NULL ||
        !term_is_interactive(env->term)) {
        return;
    }

    if (eb->mouse_capture_depth > 0) {
        eb->mouse_capture_depth--;
    }

    if (eb->mouse_capture_depth == 0) {
        eb->mouse_left_button_down = false;
        term_write(env->term, "\x1b[?1002l\x1b[?1000l\x1b[?1006l");
        term_flush(env->term);
    }
}

static void edit_set_mouse_reporting_enabled(ic_env_t* env, editor_t* eb, bool enabled) {
    if (eb == NULL) {
        return;
    }

    if (enabled) {
        if (eb->mouse_reporting_enabled) {
            return;
        }
        if (edit_enable_mouse_tracking(env, eb)) {
            eb->mouse_reporting_enabled = true;
            eb->input_scrollbar_cursor_query_attempted = false;
        }
        return;
    }

    eb->mouse_reporting_enabled = false;
    edit_force_mouse_tracking_disabled(env, eb);
}

static void edit_apply_mouse_reporting_policy(ic_env_t* env, editor_t* eb) {
    if (eb == NULL) {
        return;
    }

    edit_set_mouse_reporting_enabled(env, eb, edit_mouse_capture_should_be_enabled(eb));
}

static void edit_set_mouse_manual_enabled(ic_env_t* env, editor_t* eb, bool enabled) {
    if (eb == NULL) {
        return;
    }

    if (!edit_mouse_mode_supports_editing_capture(eb->mouse_reporting_mode)) {
        enabled = false;
    }

    eb->mouse_reporting_manual_enabled = enabled;
    if (!enabled) {
        eb->mouse_reporting_auto_suspended = false;
        eb->mouse_terminal_selection_suspended = false;
    }

    edit_apply_mouse_reporting_policy(env, eb);
}

static void edit_set_mouse_auto_suspended(ic_env_t* env, editor_t* eb, bool suspended,
                                          bool terminal_selection) {
    if (eb == NULL) {
        return;
    }

    if (eb->mouse_reporting_mode != IC_MOUSE_CLICKING_SMART ||
        !eb->mouse_reporting_manual_enabled) {
        suspended = false;
        terminal_selection = false;
    }

    // Capture can resume on button release while repainting stays paused, so the
    // native selection remains visible until the next click or keyboard input.
    const bool selection_suspended = terminal_selection;
    if (eb->mouse_reporting_auto_suspended == suspended &&
        eb->mouse_terminal_selection_suspended == selection_suspended) {
        return;
    }

    eb->mouse_reporting_auto_suspended = suspended;
    eb->mouse_terminal_selection_suspended = selection_suspended;
    edit_apply_mouse_reporting_policy(env, eb);
}

static bool edit_binding_specs_include_key(const char* specs, code_t key) {
    if (specs == NULL || specs[0] == '\0') {
        return false;
    }

    const char* p = specs;
    while (*p != '\0') {
        while (*p == ' ' || *p == '\t' || *p == '|') {
            p++;
        }
        if (*p == '\0') {
            break;
        }

        const char* start = p;
        while (*p != '\0' && *p != '|') {
            p++;
        }
        const char* end = p;

        while (start < end && (*start == ' ' || *start == '\t')) {
            start++;
        }
        while (start < end && (end[-1] == ' ' || end[-1] == '\t')) {
            end--;
        }
        if (start >= end) {
            continue;
        }

        size_t len = (size_t)(end - start);
        if (len >= 64) {
            continue;
        }

        char token[64];
        memcpy(token, start, len);
        token[len] = '\0';

        ic_keycode_t parsed_key = IC_KEY_NONE;
        if (ic_parse_key_spec(token, &parsed_key) && parsed_key == key) {
            return true;
        }
    }

    return false;
}

static bool edit_key_is_action_binding(const ic_env_t* env, code_t key, ic_key_action_t action) {
    if (env == NULL) {
        return false;
    }

    ic_key_action_t bound_action = IC_KEY_ACTION__MAX;
    if (key_binding_lookup_action(env, key, &bound_action)) {
        return (bound_action == action);
    }

    const char* specs = ic_key_binding_profile_default_specs(action);
    return edit_binding_specs_include_key(specs, key);
}

static bool edit_key_is_mouse_toggle_binding(const ic_env_t* env, code_t key) {
    return edit_key_is_action_binding(env, key, IC_KEY_ACTION_TOGGLE_MOUSE_REPORTING);
}

static bool edit_menu_controls_handle_key(ic_env_t* env, code_t key) {
    if (!edit_key_is_action_binding(env, key, IC_KEY_ACTION_SHOW_HELP)) {
        return false;
    }
    env->no_help = !env->no_help;
    return true;
}

static bool edit_mouse_auto_resume_triggered_by_key(code_t key) {
    code_t key_no_mods = KEY_NO_MODS(key);
    if (key_no_mods == KEY_NONE) {
        return false;
    }

    if (key_no_mods == KEY_EVENT_FOCUS_IN) {
        return true;
    }

    return (key_no_mods < KEY_EVENT_BASE);
}

// Returns true when a selection event was consumed and must not position the
// editing cursor or accept an item in a menu.
static bool edit_maybe_resume_smart_mouse_reporting(ic_env_t* env, editor_t* eb, code_t key) {
    if (env == NULL || eb == NULL) {
        return false;
    }

    const code_t key_no_mods = KEY_NO_MODS(key);
    if (key_no_mods != KEY_EVENT_MOUSE_OTHER && key_no_mods != KEY_NONE) {
        eb->mouse_left_button_down = false;
    }

    if (eb->mouse_reporting_mode != IC_MOUSE_CLICKING_SMART ||
        !eb->mouse_reporting_manual_enabled) {
        return false;
    }

    if (eb->mouse_terminal_selection_suspended && key_no_mods == KEY_EVENT_MOUSE_OTHER) {
        tty_mouse_event_t event;
        if (tty_get_last_mouse_event(env->tty, &event)) {
            if (eb->mouse_reporting_auto_suspended &&
                event.action == TTY_MOUSE_ACTION_LEFT_RELEASE) {
                // Not all terminals deliver a release after tracking is disabled.
                // When one does, restore capture without repainting the selection.
                edit_set_mouse_auto_suspended(env, eb, false, true);
                return true;
            }
            if (!eb->mouse_reporting_auto_suspended) {
                if (event.action == TTY_MOUSE_ACTION_LEFT_PRESS) {
                    edit_set_mouse_auto_suspended(env, eb, false, false);
                } else {
                    // Ignore trailing motion and duplicate releases from the drag.
                    return true;
                }
            }
        }
    }

    if (!eb->mouse_reporting_auto_suspended && !eb->mouse_terminal_selection_suspended) {
        return false;
    }

    if (edit_key_is_mouse_toggle_binding(env, key)) {
        return false;
    }

    if (edit_mouse_auto_resume_triggered_by_key(key) ||
        (!eb->mouse_reporting_auto_suspended &&
         (key_no_mods == KEY_EVENT_MOUSE_WHEEL_UP || key_no_mods == KEY_EVENT_MOUSE_WHEEL_DOWN))) {
        edit_set_mouse_auto_suspended(env, eb, false, false);
    }
    return false;
}

static bool edit_mouse_event_is_drag(editor_t* eb, const tty_mouse_event_t* event) {
    if (eb->mouse_reporting_mode != IC_MOUSE_CLICKING_SMART) {
        return false;
    }
    if (event->column <= 0 || event->row <= 0) {
        eb->mouse_left_button_down = false;
        return false;
    }
    if (event->action == TTY_MOUSE_ACTION_LEFT_PRESS) {
        eb->mouse_left_button_down = true;
        eb->mouse_left_press_column = event->column;
        eb->mouse_left_press_row = event->row;
        return false;
    }

    const bool moved =
        (!eb->mouse_left_button_down || event->column != eb->mouse_left_press_column ||
         event->row != eb->mouse_left_press_row);
    if (event->action == TTY_MOUSE_ACTION_LEFT_DRAG) {
        return moved;
    }

    // Some terminals/multiplexers only report presses and releases. A release in
    // another cell still identifies a drag, though selection needs a new gesture.
    const bool dragged =
        (event->action == TTY_MOUSE_ACTION_LEFT_RELEASE && eb->mouse_left_button_down && moved);
    eb->mouse_left_button_down = false;
    return dragged;
}

static bool edit_mouse_event_starts_terminal_selection(ic_env_t* env, editor_t* eb) {
    if (env == NULL || eb == NULL || env->tty == NULL) {
        return false;
    }

    tty_mouse_event_t mouse_event;
    if (!tty_get_last_mouse_event(env->tty, &mouse_event)) {
        return false;
    }

    if (edit_mouse_event_is_drag(eb, &mouse_event)) {
        // Release capture on the first moved cell. Whether the terminal continues
        // this same drag as a native selection depends on its mouse handling.
        return true;
    }

    if (mouse_event.action != TTY_MOUSE_ACTION_LEFT_PRESS &&
        mouse_event.action != TTY_MOUSE_ACTION_LEFT_RELEASE) {
        return false;
    }

    ssize_t target_row = 0;
    ssize_t target_col = 0;
    bool clicked_above_viewport = false;
    const bool has_target = edit_mouse_event_to_target_rowcol(env, eb, &mouse_event, &target_row,
                                                              &target_col, &clicked_above_viewport);
    if (clicked_above_viewport) {
        return true;
    }
    if (!has_target) {
        return false;
    }

    // Status and other non-menu helper rows are display-only. Let a drag that starts there select
    // terminal text instead of keeping click-to-position capture active.
    if (target_row >= eb->input_rows) {
        return eb->mouse_terminal_selection_extra;
    }

    // The left prompt and continuation/line-number gutters are not editable text either. A click
    // in the input columns remains a cursor-positioning click; a press in these prefix columns
    // hands control back to the terminal's selection behavior.
    ssize_t promptw = 0;
    ssize_t cpromptw = 0;
    edit_get_prompt_width(env, eb, false, &promptw, &cpromptw);
    const ssize_t row_prompt_width = (target_row == 0 ? promptw : cpromptw);
    return (target_col < row_prompt_width);
}

static bool edit_handle_input_scroll_wheel(ic_env_t* env, editor_t* eb, code_t key) {
    const code_t plain = KEY_NO_MODS(key);
    if (plain != KEY_EVENT_MOUSE_WHEEL_UP && plain != KEY_EVENT_MOUSE_WHEEL_DOWN) {
        return false;
    }
    edit_scrollbar_t* bar = &eb->input_scrollbar;
    if (!env->show_scrollbars || bar->rows <= 0 || bar->max_scroll <= 0 ||
        !eb->mouse_reporting_enabled || !edit_mouse_capture_should_be_enabled(eb)) {
        return false;
    }

    tty_mouse_event_t event;
    ssize_t row = 0;
    ssize_t column = 0;
    if (!tty_get_last_mouse_event(env->tty, &event) ||
        !edit_mouse_event_to_target_rowcol(env, eb, &event, &row, &column, NULL) ||
        row >= eb->input_rows) {
        return false;
    }

    rowcol_t rc = {0};
    const ssize_t input_rows = edit_get_rowcol(env, eb, &rc);
    const ssize_t step = (plain == KEY_EVENT_MOUSE_WHEEL_UP ? -1 : 1);
    if (step < 0 && rc.row == 0 && eb->mouse_reporting_mode == IC_MOUSE_CLICKING_SMART) {
        edit_set_mouse_auto_suspended(env, eb, true, false);
        return true;
    }

    ssize_t cursor_row = rc.row + step;
    if (cursor_row < 0) {
        cursor_row = 0;
    } else if (cursor_row >= input_rows) {
        cursor_row = input_rows - 1;
    }

    ssize_t offset = eb->view_first_row + step;
    if (offset < 0) {
        offset = 0;
    } else if (offset > bar->max_scroll) {
        offset = bar->max_scroll;
    }
    // A clamped scrollbar can still move the cursor through its visible rows.
    if (offset == eb->view_first_row && cursor_row == rc.row) {
        return true;
    }

    bar->scroll_offset = offset;
    bar->scroll_pending = true;
    if (cursor_row != rc.row) {
        edit_set_pos_at_rowcol(env, eb, cursor_row, rc.col);
    } else {
        edit_refresh(env, eb);
    }
    return true;
}

static bool edit_should_auto_suspend_mouse_reporting(ic_env_t* env, editor_t* eb, code_t key,
                                                     bool* terminal_selection) {
    if (terminal_selection != NULL) {
        *terminal_selection = false;
    }
    if (env == NULL || eb == NULL) {
        return false;
    }

    if (eb->mouse_reporting_mode != IC_MOUSE_CLICKING_SMART || !eb->mouse_reporting_enabled ||
        !eb->mouse_reporting_manual_enabled || eb->mouse_reporting_auto_suspended) {
        return false;
    }

    code_t key_no_mods = KEY_NO_MODS(key);
    if (key_no_mods == KEY_EVENT_MOUSE_WHEEL_UP || key_no_mods == KEY_EVENT_MOUSE_WHEEL_DOWN) {
        return true;
    }

    if (key_no_mods == KEY_EVENT_MOUSE_OTHER &&
        edit_mouse_event_starts_terminal_selection(env, eb)) {
        if (terminal_selection != NULL) {
            *terminal_selection = true;
        }
        return true;
    }

    return false;
}

static void edit_toggle_mouse_reporting(ic_env_t* env, editor_t* eb) {
    if (eb == NULL) {
        return;
    }

    if (!edit_mouse_mode_supports_editing_capture(eb->mouse_reporting_mode)) {
        return;
    }

    bool currently_enabled = edit_mouse_capture_should_be_enabled(eb);
    edit_set_mouse_manual_enabled(env, eb, !currently_enabled);
}

static void edit_reset_mouse_reporting_session(ic_env_t* env, editor_t* eb, bool apply_default) {
    if (eb == NULL) {
        return;
    }

    eb->mouse_left_button_down = false;

    if (env != NULL && env->tty != NULL) {
        tty_clear_last_mouse_event(env->tty);
    }

    if (!apply_default) {
        eb->mouse_reporting_mode = IC_MOUSE_CLICKING_DISABLED;
        eb->mouse_reporting_manual_enabled = false;
        eb->mouse_reporting_auto_suspended = false;
        eb->mouse_terminal_selection_suspended = false;
        edit_apply_mouse_reporting_policy(env, eb);
        edit_set_mouse_focus_reporting(env, eb, false);
        return;
    }

    ic_mouse_clicking_mode_t mode = IC_MOUSE_CLICKING_SMART;
    bool default_enabled = true;
    if (env != NULL) {
        mode = env->mouse_reporting_mode;
        default_enabled = env->mouse_reporting_enabled_by_default;
    }

    eb->mouse_reporting_mode = edit_normalize_mouse_mode(mode);
    eb->mouse_reporting_manual_enabled =
        (default_enabled && edit_mouse_mode_supports_editing_capture(eb->mouse_reporting_mode));
    eb->mouse_reporting_auto_suspended = false;
    eb->mouse_terminal_selection_suspended = false;
    edit_apply_mouse_reporting_policy(env, eb);
    // Prompt refresh pauses in an unfocused pane, so it needs focus reports too.
    edit_set_mouse_focus_reporting(env, eb,
                                   (eb->mouse_reporting_mode == IC_MOUSE_CLICKING_SMART ||
                                    (env != NULL && env->prompt_refresh_interval > 0)));
}

static bool edit_enable_menu_mouse_scroll(ic_env_t* env) {
    if (env == NULL || env->current_editor == NULL) {
        return false;
    }

    editor_t* eb = env->current_editor;
    if (edit_normalize_mouse_mode(eb->mouse_reporting_mode) == IC_MOUSE_CLICKING_DISABLED) {
        return false;
    }

    if (!edit_mouse_mode_is_menu_only(eb->mouse_reporting_mode) &&
        !edit_mouse_capture_should_be_enabled(eb)) {
        return false;
    }

    return edit_enable_mouse_tracking(env, eb);
}

static void edit_disable_menu_mouse_scroll(ic_env_t* env, bool enabled) {
    if (env == NULL) {
        return;
    }
    edit_disable_mouse_tracking(env, env->current_editor, enabled);
}

/*
  editline_layout.c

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

/* Prompt width, row and column positioning, and mouse clicks in the input.
   This file is included in editline.c. */

static ssize_t compute_continuation_indent_target(ic_env_t* env, editor_t* eb, ssize_t promptw) {
    ic_unused(eb);
    ssize_t cmarkerw = bbcode_column_width(env->bbcode, env->cprompt_marker);
    if (env->no_multiline_indent) {
        return cmarkerw;
    }
    return (promptw > cmarkerw ? promptw : cmarkerw);
}

static ssize_t estimate_line_number_column_width(const editor_t* eb) {
    ssize_t baseline = (eb->cur_rows > 0 ? eb->cur_rows : 1);
    ssize_t digits = 0;
    ssize_t value = baseline;
    while (value > 0) {
        digits++;
        value /= 10;
    }
    if (digits == 0) {
        digits = 1;
    }
    return digits + 2;  // account for "| " separator
}

static void edit_get_prompt_width(ic_env_t* env, editor_t* eb, bool in_extra, ssize_t* promptw,
                                  ssize_t* cpromptw) {
    if (in_extra) {
        *promptw = 0;
        *cpromptw = 0;
    } else {
        // todo: cache prompt widths
        ssize_t textw = bbcode_column_width(env->bbcode, eb->prompt_text);
        ssize_t markerw = bbcode_column_width(env->bbcode, env->prompt_marker);
        ssize_t base_promptw = markerw + textw;

        ssize_t indent_target = compute_continuation_indent_target(env, eb, base_promptw);
        ssize_t line_prefix_width = indent_target;
        if (line_numbers_enabled(env)) {
            ssize_t cached_width =
                (eb->line_number_column_width > 0 ? eb->line_number_column_width
                                                  : estimate_line_number_column_width(eb));
            if (cached_width > line_prefix_width) {
                line_prefix_width = cached_width;
            }
        }

        *promptw = (eb->replace_prompt_line_with_number ? line_prefix_width : base_promptw);
        *cpromptw = line_prefix_width;

        // Update cached inline right text width

        if (eb->inline_right_text != NULL) {
            eb->inline_right_width = bbcode_column_width(env->bbcode, eb->inline_right_text);
            // Try direct string length as backup
            ssize_t str_len = strlen(eb->inline_right_text);

            // TEMPORARY FIX: If bbcode_column_width returns 0, use estimated
            // visible width
            if (eb->inline_right_width == 0 && str_len > 0) {
                // For now, estimate that our time format [HH:MM:SS] is 10
                // characters
                eb->inline_right_width = 10;
            }
        } else {
            eb->inline_right_width = 0;
        }
    }
}

static ssize_t edit_get_rowcol(ic_env_t* env, editor_t* eb, rowcol_t* rc) {
    ssize_t promptw, cpromptw;
    edit_get_prompt_width(env, eb, false, &promptw, &cpromptw);
    return sbuf_get_rc_at_pos(eb->input, eb->inputw, promptw, cpromptw, env->line_wrap_marker_width,
                              eb->pos, rc);
}

static ssize_t edit_available_terminal_rows(ic_env_t* env, const editor_t* eb) {
    if (env == NULL || env->term == NULL) {
        return 1;
    }

    ssize_t available_rows = term_get_height(env->term);
    if (eb != NULL && eb->prompt_prefix_lines > 0) {
        available_rows -= eb->prompt_prefix_lines;
    }
    return (available_rows > 0 ? available_rows : 1);
}

static ssize_t edit_visible_input_row_count(ic_env_t* env, editor_t* eb, ssize_t input_rows) {
    if (env == NULL || input_rows < 1) {
        return 1;
    }

    const ssize_t available_rows = edit_available_terminal_rows(env, eb);

    return editline_viewport_for(input_rows, 0, input_rows - 1, available_rows,
                                 env->multiline_max_line_count, env->multiline_bottom_line_count, 0)
        .input_row_count;
}

static void edit_set_pos_at_rowcol(ic_env_t* env, editor_t* eb, ssize_t row, ssize_t col) {
    ssize_t promptw, cpromptw;
    edit_get_prompt_width(env, eb, false, &promptw, &cpromptw);
    ssize_t pos = sbuf_get_pos_at_rc(eb->input, eb->inputw, promptw, cpromptw,
                                     env->line_wrap_marker_width, row, col);
    if (pos < 0) {
        return;
    }
    eb->pos = pos;
    edit_refresh_hint(env, eb);
}

static ssize_t edit_view_cursor_row(const editor_t* eb) {
    if (eb == NULL || eb->view_rows <= 0) {
        return 0;
    }

    ssize_t cursor_row = eb->cur_row - eb->view_first_row;
    if (cursor_row < 0) {
        cursor_row = 0;
    } else if (cursor_row >= eb->view_input_rows) {
        cursor_row = (eb->view_input_rows > 0 ? eb->view_input_rows - 1 : 0);
    }
    return cursor_row;
}

static bool edit_view_row_to_logical_row(const editor_t* eb, ssize_t view_row,
                                         ssize_t* logical_row) {
    if (eb == NULL || logical_row == NULL || view_row < 0 || view_row >= eb->view_rows) {
        return false;
    }

    if (view_row < eb->view_input_rows) {
        *logical_row = eb->view_first_row + view_row;
    } else {
        if (view_row >= eb->view_rows - eb->view_menu_status_rows) {
            return false;
        }
        *logical_row = eb->input_rows + (view_row - eb->view_input_rows);
    }
    return (*logical_row >= 0 && *logical_row < eb->cur_rows);
}

static bool edit_query_screen_cursor_pos(ic_env_t* env, editor_t* eb) {
    ssize_t row = 0;
    ssize_t column = 0;
    if (!term_query_cursor_pos(env->term, &row, &column)) {
        return false;
    }
    eb->last_screen_cursor_row = row;
    eb->last_screen_cursor_col = column;
    eb->last_screen_cursor_known = true;
    return true;
}

static bool edit_mouse_event_to_target_rowcol(ic_env_t* env, editor_t* eb,
                                              const tty_mouse_event_t* mouse_event,
                                              ssize_t* target_row, ssize_t* target_col,
                                              bool* clicked_above_viewport) {
    if (env == NULL || eb == NULL || env->term == NULL || mouse_event == NULL ||
        target_row == NULL || target_col == NULL) {
        return false;
    }

    if (clicked_above_viewport != NULL) {
        *clicked_above_viewport = false;
    }

    if (mouse_event->column <= 0 || mouse_event->row <= 0) {
        return false;
    }

    (void)edit_query_screen_cursor_pos(env, eb);
    if (!eb->last_screen_cursor_known) {
        const ssize_t fallback_view_row = mouse_event->row - 1;
        ssize_t fallback_row = 0;
        if (!edit_view_row_to_logical_row(eb, fallback_view_row, &fallback_row)) {
            return false;
        }

        ssize_t fallback_col = mouse_event->column - 1;
        if (fallback_col < 0) {
            fallback_col = 0;
        }

        *target_row = fallback_row;
        *target_col = fallback_col;
        return true;
    }
    const ssize_t visible_cursor_row = edit_view_cursor_row(eb);

    ssize_t top_row = eb->last_screen_cursor_row - visible_cursor_row;
    ssize_t clicked_visible_row = mouse_event->row - top_row;
    if (clicked_visible_row < 0) {
        if (clicked_above_viewport != NULL) {
            *clicked_above_viewport = true;
        }
        return false;
    }

    ssize_t row = 0;
    if (!edit_view_row_to_logical_row(eb, clicked_visible_row, &row)) {
        return false;
    }

    ssize_t col = mouse_event->column - 1;
    if (col < 0) {
        col = 0;
    }

    *target_row = row;
    *target_col = col;
    return true;
}

static bool edit_handle_mouse_click(ic_env_t* env, editor_t* eb, const char* rendered_hint) {
    if (env == NULL || eb == NULL || env->tty == NULL || env->term == NULL) {
        return false;
    }

    tty_mouse_event_t mouse_event;
    if (!tty_get_last_mouse_event(env->tty, &mouse_event)) {
        return false;
    }

    if (mouse_event.action != TTY_MOUSE_ACTION_LEFT_RELEASE) {
        return false;
    }

    ssize_t target_row = 0;
    ssize_t target_col_absolute = 0;
    if (!edit_mouse_event_to_target_rowcol(env, eb, &mouse_event, &target_row, &target_col_absolute,
                                           NULL)) {
        return false;
    }

    ssize_t promptw = 0;
    ssize_t cpromptw = 0;
    edit_get_prompt_width(env, eb, false, &promptw, &cpromptw);

    const char* active_hint = rendered_hint;
    if ((active_hint == NULL || active_hint[0] == '\0') && eb->rendered_hint_snapshot != NULL &&
        eb->rendered_hint_snapshot[0] != '\0') {
        active_hint = eb->rendered_hint_snapshot;
    }
    if (!env->completion_auto_menu && (active_hint == NULL || active_hint[0] == '\0') &&
        env->completions != NULL && completions_count(env->completions) > 0) {
        active_hint = completions_get_hint(env->completions, 0, NULL);
    }

    stringbuf_t* display_input = eb->input;
    stringbuf_t* display_input_with_hint = NULL;
    ssize_t display_hint_len = 0;
    const ssize_t display_hint_insert_pos = eb->pos;

    if (active_hint != NULL && active_hint[0] != '\0') {
        display_input_with_hint = sbuf_new(eb->mem);
        if (display_input_with_hint != NULL) {
            sbuf_set_caret_controls(display_input_with_hint, true);  // measure as drawn
            sbuf_replace(display_input_with_hint, sbuf_string(eb->input));
            display_hint_len = ic_strlen(active_hint);
            if (display_hint_len > 0) {
                (void)sbuf_insert_at(display_input_with_hint, active_hint, display_hint_insert_pos);
                display_input = display_input_with_hint;
            } else {
                display_hint_len = 0;
            }
        }
    }

    rowcol_t end_rc = {0};
    ssize_t input_rows =
        sbuf_get_rc_at_pos(display_input, eb->inputw, promptw, cpromptw,
                           env->line_wrap_marker_width, sbuf_len(display_input), &end_rc);
    if (target_row >= input_rows) {
        sbuf_free(display_input_with_hint);
        return false;
    }

    ssize_t row_prompt_width = (target_row == 0 ? promptw : cpromptw);
    ssize_t target_col = target_col_absolute - row_prompt_width;
    if (target_col < 0) {
        target_col = 0;
    }

    ssize_t new_pos = sbuf_get_pos_at_rc(display_input, eb->inputw, promptw, cpromptw,
                                         env->line_wrap_marker_width, target_row, target_col);
    if (new_pos < 0) {
        sbuf_free(display_input_with_hint);
        return false;
    }

    bool clicked_hint_region = false;
    if (display_input_with_hint != NULL && display_hint_len > 0) {
        const ssize_t display_hint_end_pos = display_hint_insert_pos + display_hint_len;
        if (new_pos > display_hint_insert_pos) {
            if (new_pos <= display_hint_end_pos) {
                clicked_hint_region = true;
                new_pos = display_hint_insert_pos;
            } else {
                new_pos -= display_hint_len;
            }
        }
    }

    sbuf_free(display_input_with_hint);

    if (clicked_hint_region) {
        if (!edit_completion_click_accept_enabled(env)) {
            if (new_pos != eb->pos) {
                eb->pos = new_pos;
                edit_refresh_hint(env, eb);
            }
            return true;
        }

        bool spell_hint = false;
        if (env->completions != NULL && completions_count(env->completions) > 0) {
            const char* source = completions_get_source(env->completions, 0);
            spell_hint = (source != NULL && strcmp(source, "spell") == 0);
        }

        if (active_hint != NULL && active_hint[0] != '\0' && !spell_hint) {
            editor_start_modify(eb);
            ssize_t accepted_pos = sbuf_insert_at(eb->input, active_hint, eb->pos);
            if (accepted_pos >= 0) {
                eb->pos = accepted_pos;
            }
            edit_refresh_hint(env, eb);
        } else {
            edit_generate_completions(env, eb, true);
        }
        return true;
    }

    if (new_pos != eb->pos) {
        eb->pos = new_pos;
        edit_refresh_hint(env, eb);
    }

    return true;
}

static bool edit_pos_is_at_row_end(ic_env_t* env, editor_t* eb) {
    rowcol_t rc;
    (void)edit_get_rowcol(env, eb, &rc);
    return rc.last_on_row;
}

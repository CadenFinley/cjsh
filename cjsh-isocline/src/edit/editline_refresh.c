/*
  editline_refresh.c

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

/* Screen refresh, clear, resize, and hint updates.
   This file is included in editline.c. */

typedef struct refresh_info_s {
    ic_env_t* env;
    editor_t* eb;
    attrbuf_t* attrs;
    bool in_extra;
    ssize_t first_row;
    ssize_t last_row;
    ssize_t cursor_row;
    ssize_t logical_line;
    ssize_t cursor_logical_line;
    bool continuation_row;
    bool has_following_row;
} refresh_info_t;

static void edit_render_inline_right_prompt(refresh_info_t* info, ssize_t row,
                                            ssize_t current_pos) {
    if (info == NULL || info->eb == NULL || info->eb->inline_right_text == NULL) {
        return;
    }

    ssize_t right_text_width = info->eb->inline_right_width;
    if (right_text_width <= 0 && info->eb->inline_right_text[0] != '\0') {
        right_text_width = (ssize_t)strlen(info->eb->inline_right_text);
    }

    term_clear_to_end_of_line(info->env->term);

    if (right_text_width <= 0) {
        return;
    }

    ssize_t terminal_width = info->eb->inputw;
    if (terminal_width <= current_pos + right_text_width + 1) {
        return;
    }

    ssize_t spaces_needed = terminal_width - current_pos - right_text_width;
    if (spaces_needed < 1) {
        spaces_needed = 1;
    }

    ic_term_mark_inline_prompt(info->env, row > 0);
    term_write_repeat(info->env->term, " ", spaces_needed);

    const char* text_to_write = info->eb->inline_right_text;
    const char* time_start = NULL;
    for (const char* p = text_to_write; *p; ++p) {
        if (*p == '[' && p[1] >= '0' && p[1] <= '9' && p[2] >= '0' && p[2] <= '9' && p[3] == ':' &&
            p[4] >= '0' && p[4] <= '9' && p[5] >= '0' && p[5] <= '9' && p[6] == ':' &&
            p[7] >= '0' && p[7] <= '9' && p[8] >= '0' && p[8] <= '9' && p[9] == ']') {
            time_start = p;
            break;
        }
    }

    if (time_start != NULL) {
        term_write_n(info->env->term, time_start, 10);
    } else {
        bbcode_print(info->env->bbcode, text_to_write);
    }

    ic_term_mark_input_start(info->env);
    term_flush(info->env->term);
}

static bool edit_refresh_rows_iter(const char* s, ssize_t row, ssize_t row_start, ssize_t row_len,
                                   ssize_t startw, bool is_wrap, const void* arg, void* res) {
    ic_unused(res);
    refresh_info_t* info = (refresh_info_t*)arg;
    term_t* term = info->env->term;

    // debug_msg("edit: line refresh: row %zd, len: %zd\n", row, row_len);
    if (row > info->last_row) {
        return true;  // should not occur
    }

    const bool should_render = (row >= info->first_row);
    const bool row_is_continuation = (!info->in_extra ? info->continuation_row : false);
    const ssize_t logical_line = info->logical_line;
    const ssize_t cursor_line = info->cursor_logical_line;

    if (should_render) {
        // term_clear_line(term);
        edit_write_prompt(info->env, info->eb, row, info->in_extra, info->cursor_row, logical_line,
                          cursor_line, row_is_continuation);

        //' write output
        const bool use_attrs =
            !(info->env->no_highlight && info->env->no_bracematch) && info->attrs != NULL;
        const attr_t* row_attrs = NULL;
        if (use_attrs) {
            const attr_t* attrs = attrbuf_attrs(info->attrs, row_start + row_len);
            if (attrs != NULL) {
                row_attrs = attrs + row_start;
            }
        }
        edit_write_row_text(info->env, s + row_start, row_len, row_attrs, info->in_extra);

        ssize_t inline_right_row = 0;
        if (info->env->inline_right_prompt_follows_cursor && info->cursor_row >= 0) {
            inline_right_row = info->cursor_row;
        }
        const bool has_following_row = (row < info->last_row || info->has_following_row);
        const bool show_wrap_marker =
            (has_following_row && is_wrap && info->env->line_wrap_marker_width > 0 &&
             (tty_is_utf8(info->env->tty) || (uint8_t)info->env->line_wrap_marker[0] < 0x80));
        // A terminal with delayed wrapping keeps its cursor on the last cell of a full
        // row. Erasing from there would erase the last input character or wrap marker.
        const ssize_t content_width = startw + str_column_width_n(s + row_start, row_len);
        const bool row_fills_terminal =
            (content_width + (show_wrap_marker ? info->env->line_wrap_marker_width : 0) >=
             info->eb->termw);
        const bool should_attempt_inline_right =
            (!info->in_extra && info->eb->inline_right_text != NULL && row == inline_right_row &&
             !row_fills_terminal);

        if (should_attempt_inline_right) {
            edit_render_inline_right_prompt(info, row, content_width);
        }

        if (show_wrap_marker) {
            ic_term_mark_inline_prompt(info->env, true);
            bbcode_style_open(info->env->bbcode, "ic-diminish");
            term_write(term, info->env->line_wrap_marker);
            bbcode_style_close(info->env->bbcode, NULL);
            ic_term_mark_input_start(info->env);
        }
        const edit_scrollbar_t* bar = &info->eb->input_scrollbar;
        const bool show_scrollbar = (!info->in_extra && bar->rows > 0);
        if (show_scrollbar) {
            // Clear old text between this row's content and the track before jumping columns.
            term_clear_to_end_of_line(term);
            ic_term_mark_inline_prompt(info->env, true);
            term_start_of_line(term);
            term_right(term, bar->column);
            edit_scrollbar_write_cell(info->env, bar, row - info->first_row);
            ic_term_mark_input_start(info->env);
        }
        if (show_scrollbar || (!should_attempt_inline_right && !row_fills_terminal)) {
            term_clear_to_end_of_line(term);
        }
        if (has_following_row) {
            term_writeln(term, "");
        }
    }

    if (!info->in_extra) {
        if (is_wrap) {
            info->continuation_row = true;
        } else {
            info->continuation_row = false;
            info->logical_line++;
        }
    }

    return (row >= info->last_row);
}

static void edit_refresh_rows(ic_env_t* env, editor_t* eb, stringbuf_t* input, attrbuf_t* attrs,
                              ssize_t promptw, ssize_t cpromptw, bool in_extra, ssize_t first_row,
                              ssize_t last_row, bool has_following_row, ssize_t cursor_row,
                              ssize_t cursor_logical_line) {
    if (input == NULL) {
        return;
    }
    refresh_info_t info;
    info.env = env;
    info.eb = eb;
    info.attrs = attrs;
    info.in_extra = in_extra;
    info.first_row = first_row;
    info.last_row = last_row;
    info.cursor_row = cursor_row;
    info.logical_line = 0;
    info.cursor_logical_line = cursor_logical_line;
    info.continuation_row = false;
    info.has_following_row = has_following_row;
    (void)sbuf_for_each_row(input, in_extra ? eb->termw : eb->inputw, promptw, cpromptw,
                            env->line_wrap_marker_width, &edit_refresh_rows_iter, &info, NULL);
}

static bool sbuf_ends_with_newline(stringbuf_t* sbuf) {
    ssize_t len = sbuf_len(sbuf);
    if (len <= 0) {
        return false;
    }
    return (sbuf_char_at(sbuf, len - 1) == '\n');
}

static ssize_t count_logical_lines(stringbuf_t* sbuf) {
    if (sbuf == NULL) {
        return 1;
    }
    ssize_t len = sbuf_len(sbuf);
    if (len <= 0) {
        return 1;
    }
    const char* data = sbuf_string(sbuf);
    if (data == NULL) {
        return 1;
    }
    ssize_t lines = 1;
    for (ssize_t i = 0; i < len; ++i) {
        if (data[i] == '\n') {
            lines++;
        }
    }
    return lines;
}

static ssize_t logical_line_at_pos(stringbuf_t* sbuf, ssize_t pos) {
    if (sbuf == NULL) {
        return 0;
    }
    ssize_t len = sbuf_len(sbuf);
    if (len <= 0) {
        return 0;
    }
    if (pos < 0) {
        pos = 0;
    }
    if (pos > len) {
        pos = len;
    }
    const char* data = sbuf_string(sbuf);
    if (data == NULL) {
        return 0;
    }
    ssize_t line = 0;
    for (ssize_t i = 0; i < pos; ++i) {
        if (data[i] == '\n') {
            line++;
        }
    }
    return line;
}

static bool edit_current_line_is_empty(editor_t* eb) {
    if (eb == NULL || eb->input == NULL) {
        return true;
    }

    ssize_t start = sbuf_find_line_start(eb->input, eb->pos);
    ssize_t end = sbuf_find_line_end(eb->input, eb->pos);
    if (start < 0 || end < 0) {
        return (sbuf_len(eb->input) <= 0);
    }

    return (end <= start);
}

static ssize_t input_offset_without_hint(ssize_t offset, ssize_t pos, ssize_t hint_len) {
    if (offset <= pos) {
        return offset;
    }
    return offset - pos < hint_len ? pos : offset - hint_len;
}

static void edit_refresh_impl(ic_env_t* env, editor_t* eb, bool full_input) {
    // Repainting can erase a terminal's native selection during the capture handoff.
    if (eb->mouse_terminal_selection_suspended) {
        return;
    }
    eb->replace_prompt_line_with_number = prompt_line_should_use_line_numbers(env, eb);
    edit_set_rendered_hint_snapshot(eb, (sbuf_len(eb->hint) > 0 ? sbuf_string(eb->hint) : NULL));
    // calculate the new cursor row and total rows needed
    ssize_t promptw, cpromptw;
    edit_get_prompt_width(env, eb, false, &promptw, &cpromptw);

    const ssize_t hint_len =
        sbuf_len(eb->hint) > 0 ? sbuf_insert_at(eb->input, sbuf_string(eb->hint), eb->pos) - eb->pos
                               : 0;

    const bool menu_active = (sbuf_len(eb->extra) > 0);
    ssize_t menu_status_pos = -1;
    stringbuf_t* extra = edit_render_extra(env, eb, eb->attrs_extra, &menu_status_pos);
    rowcol_t rc_extra = {0};
    ssize_t rows_extra = 0;
    if (extra != NULL) {
        rows_extra = sbuf_get_rc_at_pos(extra, eb->termw, 0, 0, env->line_wrap_marker_width,
                                        menu_status_pos, &rc_extra);
    }
    const ssize_t status_rows = (menu_status_pos < 0 ? 0 : rows_extra - rc_extra.row);

    // calculate rows and row/col position (account for dynamic line number width)
    rowcol_t rc = {0};
    ssize_t rows_input = 0;
    ssize_t rows = 0;
    ssize_t indent_target = compute_continuation_indent_target(env, eb, promptw);
    int layout_adjustments = 0;
    ssize_t cursor_row_for_display = 0;
    ssize_t logical_line_count = count_logical_lines(eb->input);
    ssize_t cursor_logical_line = logical_line_at_pos(eb->input, eb->pos);
    if (cursor_logical_line >= logical_line_count) {
        cursor_logical_line = logical_line_count - 1;
    }
    ssize_t cursor_line_for_display = 0;
    const ssize_t visible_termh = edit_available_terminal_rows(env, eb);
    const ssize_t scrollbar_margin =
        (env->line_wrap_marker_width > 1 ? env->line_wrap_marker_width : 1);
    const ssize_t scrollbar_column = eb->termw - scrollbar_margin - 1;
    // Keep the last rendered viewport intact until the redraw has located its screen origin.
    const ssize_t requested_first_row =
        (eb->input_scrollbar.scroll_pending ? eb->input_scrollbar.scroll_offset
                                            : eb->view_first_row);
    // Explicit mouse scrolling owns the viewport; margins apply again on keyboard navigation.
    const size_t scroll_margin =
        (eb->input_scrollbar.scroll_pending ? 0 : env->multiline_bottom_line_count);
    eb->inputw = eb->termw;

    while (true) {
        rc = (rowcol_t){0};
        rows_input = sbuf_get_rc_at_pos(eb->input, eb->inputw, promptw, cpromptw,
                                        env->line_wrap_marker_width, eb->pos, &rc);

        rows = rows_input + rows_extra;
        cursor_row_for_display = (eb->force_linear_line_numbers ? -1 : rc.row);
        cursor_line_for_display = (eb->force_linear_line_numbers ? -1 : cursor_logical_line);

        if (line_numbers_enabled(env)) {
            ssize_t max_line_number_width = 0;
            if (logical_line_count > 0) {
                char line_number_str[16];
                format_line_number_prompt(line_number_str, sizeof(line_number_str), 0,
                                          cursor_line_for_display, env->relative_line_numbers);
                max_line_number_width = (ssize_t)strlen(line_number_str);

                format_line_number_prompt(line_number_str, sizeof(line_number_str),
                                          logical_line_count - 1, cursor_line_for_display,
                                          env->relative_line_numbers);
                ssize_t last_width = (ssize_t)strlen(line_number_str);
                if (last_width > max_line_number_width) {
                    max_line_number_width = last_width;
                }
            }

            ssize_t desired_cpromptw =
                (max_line_number_width > indent_target ? max_line_number_width : indent_target);

            if (desired_cpromptw != cpromptw) {
                cpromptw = desired_cpromptw;
                if (++layout_adjustments > 4) {
                    break;
                }
                continue;
            }

            eb->line_number_column_width = desired_cpromptw;
        } else {
            eb->line_number_column_width = 0;
        }

        const editline_viewport_t candidate = editline_viewport_for(
            rows_input, rows_extra, rc.row, visible_termh, env->multiline_max_line_count,
            scroll_margin, requested_first_row);
        if (env->show_scrollbars && !eb->input_scrollbar_suppressed &&
            rows_input > candidate.input_row_count && eb->inputw == eb->termw &&
            scrollbar_column >= 4 && scrollbar_column > promptw + env->line_wrap_marker_width &&
            scrollbar_column > cpromptw + env->line_wrap_marker_width) {
            // Reserve a column only for clipped input; menus retain their full-width layout.
            eb->inputw = scrollbar_column;
            continue;
        }

        break;
    }

    debug_msg(
        "edit: refresh: rows %zd, cursor: %zd,%zd (previous rows %zd, cursor "
        "row "
        "%zd)\n",
        rows, rc.row, rc.col, eb->cur_rows, eb->cur_row);

    // Submitted input can scroll into the terminal's scrollback.
    const editline_viewport_t viewport =
        (full_input ? (editline_viewport_t){.input_row_count = rows_input}
                    : editline_viewport_for(rows_input, rows_extra, rc.row, visible_termh,
                                            env->multiline_max_line_count, scroll_margin,
                                            requested_first_row));
    const ssize_t first_input_row = viewport.input_first_row;
    const ssize_t last_input_row = first_input_row + viewport.input_row_count - 1;
    if (eb->attrs != NULL) {
        ssize_t begin = 0;
        ssize_t end = -1;
        if (!env->no_highlight && env->highlighter != NULL) {
            if (first_input_row > 0) {
                begin = sbuf_get_pos_at_rc(eb->input, eb->inputw, promptw, cpromptw,
                                           env->line_wrap_marker_width, first_input_row, 0);
            }
            if (last_input_row + 1 < rows_input) {
                end = sbuf_get_pos_at_rc(eb->input, eb->inputw, promptw, cpromptw,
                                         env->line_wrap_marker_width, last_input_row + 1, 0);
            }
        }
        // Layout includes the hint. The shell reads only the editable text.
        if (hint_len > 0) {
            sbuf_delete_at(eb->input, eb->pos, hint_len);
            begin = input_offset_without_hint(begin, eb->pos, hint_len);
            end = input_offset_without_hint(end, eb->pos, hint_len);
        }
        highlight(env->mem, env->bbcode, sbuf_string(eb->input), eb->attrs,
                  (env->no_highlight ? NULL : env->highlighter), env->highlighter_arg, begin, end);
        if (!env->no_bracematch) {
            highlight_match_braces(
                sbuf_string(eb->input), eb->attrs, eb->pos, ic_env_get_match_braces(env),
                bbcode_style(env->bbcode, "ic-bracematch"), bbcode_style(env->bbcode, "ic-error"));
        }
        if (hint_len > 0) {
            (void)sbuf_insert_at(eb->input, sbuf_string(eb->hint), eb->pos);
            attrbuf_insert_at(eb->attrs, eb->pos, hint_len, bbcode_style(env->bbcode, "ic-hint"));
        }
    }
    const ssize_t view_rows = viewport.input_row_count + viewport.extra_row_count;
    const ssize_t visible_status_rows =
        (status_rows < viewport.extra_row_count ? status_rows : viewport.extra_row_count);
    const ssize_t visible_extra_rows = viewport.extra_row_count - visible_status_rows;
    const ssize_t visible_cursor_row = rc.row - first_input_row;
    assert(viewport.input_row_count >= 1);
    assert(visible_cursor_row >= 0 && visible_cursor_row < viewport.input_row_count);
    assert(view_rows >= 1 && (full_input || view_rows <= visible_termh));

    edit_scrollbar_t* bar = &eb->input_scrollbar;
    if (eb->inputw < eb->termw) {
        if (bar->column != scrollbar_column || bar->rows != viewport.input_row_count) {
            edit_scrollbar_release(env, eb, bar);
        }
        bar->in_input = true;
        bar->column = scrollbar_column;
        edit_scrollbar_layout(bar, viewport.input_row_count, viewport.input_row_count,
                              rows_input - viewport.input_row_count, first_input_row);
    } else {
        edit_scrollbar_release(env, eb, bar);
        bar->rows = 0;
        bar->scroll_pending = false;
        eb->input_scrollbar_cursor_query_attempted = false;
    }

    // reduce flicker
    buffer_mode_t bmode = term_set_buffer_mode(env->term, BUFFERED);

    // Back up from the cursor's physical row in the previous viewport. Logical row counts can be
    // much larger than the number of rows currently present on screen.
    const ssize_t previous_visible_cursor_row = edit_view_cursor_row(eb);
    ssize_t screen_first_row = eb->last_screen_cursor_row - previous_visible_cursor_row;
    term_start_of_line(env->term);
    term_up(env->term, previous_visible_cursor_row);
    if (eb->clear_to_end_on_refresh) {
        // Terminal reflow can leave old rows below the recorded viewport.
        term_attr_reset(env->term);
        term_clear_lines_to_end(env->term);
    }

    // Render the input viewport and then any helper/menu rows. These regions are intentionally
    // non-contiguous in the logical layout when input rows above or below the cursor are hidden.
    edit_refresh_rows(env, eb, eb->input, eb->attrs, promptw, cpromptw, false, first_input_row,
                      last_input_row, viewport.extra_row_count > 0, cursor_row_for_display,
                      cursor_line_for_display);
    if (visible_extra_rows > 0) {
        assert(extra != NULL);
        edit_refresh_rows(env, eb, extra, eb->attrs_extra, 0, 0, true, 0, visible_extra_rows - 1,
                          visible_status_rows > 0, cursor_row_for_display, -1);
    }
    if (visible_status_rows > 0) {
        // Preserve the status when a resize or a status update leaves too little room.
        assert(extra != NULL);
        edit_refresh_rows(env, eb, extra, eb->attrs_extra, 0, 0, true, rc_extra.row,
                          rc_extra.row + visible_status_rows - 1, false, cursor_row_for_display,
                          -1);
    }

    // overwrite trailing rows we do not use anymore
    ssize_t rrows = view_rows;
    if (!eb->clear_to_end_on_refresh && rrows < visible_termh && view_rows < eb->view_rows) {
        ssize_t clear = eb->view_rows - view_rows;
        while (rrows < visible_termh && clear > 0) {
            clear--;
            rrows++;
            term_writeln(env->term, "");
            term_clear_line(env->term);
        }
    }

    // move cursor back to edit position
    term_start_of_line(env->term);
    term_up(env->term, rrows - 1 - visible_cursor_row);

    // Calculate the actual prompt width for the current row
    ssize_t actual_prompt_width;
    if (rc.row == 0) {
        actual_prompt_width = promptw;
    } else if (line_numbers_enabled(env)) {
        bool cursor_row_is_continuation = false;
        ssize_t input_len = sbuf_len(eb->input);
        if (rc.row_start > 0 && rc.row_start <= input_len) {
            cursor_row_is_continuation = (sbuf_char_at(eb->input, rc.row_start - 1) != '\n');
        }

        actual_prompt_width = indent_target;
        if (!cursor_row_is_continuation) {
            char line_number_str[16];
            format_line_number_prompt(line_number_str, sizeof(line_number_str), cursor_logical_line,
                                      cursor_line_for_display, env->relative_line_numbers);
            ssize_t line_number_width = (ssize_t)strlen(line_number_str);
            if (line_number_width > actual_prompt_width) {
                actual_prompt_width = line_number_width;
            }
        }
        if (eb->line_number_column_width > actual_prompt_width) {
            actual_prompt_width = eb->line_number_column_width;
        }
    } else {
        actual_prompt_width = cpromptw;
    }

    term_right(env->term, rc.col + actual_prompt_width);

    // and refresh
    term_flush(env->term);

    // stop buffering
    (void)term_set_buffer_mode(env->term, bmode);

    // restore input by removing the hint
    sbuf_delete_at(eb->input, eb->pos, hint_len);
    sbuf_delete_at(eb->extra, 0, sbuf_len(eb->hint_help));
    attrbuf_clear(eb->attrs);
    attrbuf_clear(eb->attrs_extra);
    sbuf_free(extra);

    // update previous
    if (eb->last_screen_cursor_known) {
        const ssize_t screen_last_row = screen_first_row + rrows - 1;
        if (screen_last_row > eb->termh) {
            screen_first_row -= screen_last_row - eb->termh;
        }
        eb->last_screen_cursor_row = screen_first_row + visible_cursor_row;
        eb->last_screen_cursor_col = rc.col + actual_prompt_width + 1;
        eb->last_screen_cursor_known = (screen_first_row >= 1);
    }
    eb->cur_rows = rows;
    eb->input_rows = rows_input;
    eb->mouse_terminal_selection_extra = (!menu_active && rows_extra > 0);
    eb->cur_row = rc.row;
    eb->view_first_row = first_input_row;
    eb->view_input_rows = viewport.input_row_count;
    eb->view_rows = view_rows;
    eb->view_menu_status_rows = visible_status_rows;
    eb->clear_to_end_on_refresh = false;
    eb->force_linear_line_numbers = false;
}

static void edit_refresh(ic_env_t* env, editor_t* eb) {
    edit_refresh_impl(env, eb, false);
}

// clear current output
static void edit_clear(ic_env_t* env, editor_t* eb) {
    const ssize_t clear_rows = (eb->view_rows > 0 ? eb->view_rows : 1);
    const ssize_t visible_cursor_row = edit_view_cursor_row(eb);
    term_attr_reset(env->term);
    term_up(env->term, visible_cursor_row);

    // overwrite all rows
    for (ssize_t i = 0; i < clear_rows; i++) {
        term_clear_line(env->term);
        term_writeln(env->term, "");
    }

    // move cursor back
    term_up(env->term, clear_rows - visible_cursor_row);
}

// Prompt prefix lines are emitted above the editor and are not included in eb->cur_rows.
// Clear both regions and leave the cursor at their shared origin.
static void edit_clear_with_prompt_prefix(ic_env_t* env, editor_t* eb,
                                          ssize_t prompt_prefix_lines) {
    if (env == NULL || eb == NULL) {
        return;
    }

    eb->last_screen_cursor_known = false;
    eb->input_scrollbar_cursor_query_attempted = false;
    const ssize_t display_rows = (eb->view_rows > 0 ? eb->view_rows : 1);
    const ssize_t cursor_row = edit_view_cursor_row(eb);
    if (prompt_prefix_lines < 0) {
        prompt_prefix_lines = 0;
    }

    const ssize_t total_rows = prompt_prefix_lines + display_rows;
    term_attr_reset(env->term);
    term_start_of_line(env->term);
    term_up(env->term, prompt_prefix_lines + cursor_row);
    term_clear_line(env->term);
    for (ssize_t i = 1; i < total_rows; ++i) {
        term_down(env->term, 1);
        term_clear_line(env->term);
    }
    term_up(env->term, total_rows - 1);
}

static void edit_clear_for_redraw(ic_env_t* env, editor_t* eb, ssize_t prefix_lines) {
    edit_clear_with_prompt_prefix(env, eb, prefix_lines);
    eb->cur_row = 0;
    eb->cur_rows = 1;
    eb->input_rows = 1;
    eb->view_first_row = 0;
    eb->view_rows = 1;
    eb->view_input_rows = 1;
}

// Only called between editing operations, never from a completion/highlight callback.
// Keep the editor (including undo, input, hints and cursor) alive while moving its
// display below the notifications. Nested menus defer this until they return.
static void edit_flush_notifications(ic_env_t* env, editor_t* eb) {
    if (env->notifications != NULL && sbuf_len(env->notifications) > 0 &&
        !env->readline_terminal_suspended) {
        stringbuf_t* messages = env->notifications;
        env->notifications = NULL;
        term_begin_update(env->term);
        edit_clear_for_redraw(env, eb, eb->prompt_prefix_lines);
        ic_term_abort_input_region(env);
        term_write(env->term, sbuf_string(messages));
        sbuf_free(messages);

        term_reset_line_state(env->term);
        term_start_of_line(env->term);
        redraw_prompt_prefix_lines(env, eb);
        edit_refresh(env, eb);
        term_end_update(env->term);
    }
}

static void edit_process_readline_event(ic_env_t* env) {
    if (env->readline_event_pending) {
        env->readline_event_pending = false;
        if (env->readline_event_callback != NULL) {
            env->readline_event_callback(env->readline_event_arg);
        }
    }
}

// clear screen and refresh
static void edit_clear_screen(ic_env_t* env, editor_t* eb) {
    const ssize_t view_rows = eb->view_rows;
    eb->view_rows = term_get_height(env->term) - 1;
    edit_clear(env, eb);
    eb->view_rows = view_rows;
    if (eb->prompt_prefix_lines > 0) {
        redraw_prompt_prefix_lines(env, eb);
    }
    edit_refresh(env, eb);
}

// Update the layout after a terminal resize. The active completion menu redraws its own content.
static bool edit_resize(ic_env_t* env, editor_t* eb) {
    // update dimensions
    (void)term_update_dim(env->term);
    const ssize_t newtermw = term_get_width(env->term);
    const ssize_t newtermh = term_get_height(env->term);
    const bool width_changed = (eb->termw != newtermw);
    const bool height_changed = (eb->termh != newtermh);
    const bool redraw_requested = tty_take_redraw_request(env->tty);
    if (!width_changed && !height_changed && !redraw_requested) {
        return false;
    }

    edit_scrollbar_release(env, eb, &eb->input_scrollbar);
    eb->clear_to_end_on_refresh = true;
    eb->mouse_left_button_down = false;
    eb->last_screen_cursor_known = false;
    eb->input_scrollbar_cursor_query_attempted = false;
    eb->termh = newtermh;
    if (!width_changed) {
        if (redraw_requested && !height_changed) {
            // Other programs may have written during the stop, so the old cursor row
            // is unknown. Draw the prompt and input again on a new line instead of
            // moving up into their output, as a notification flush does.
            term_write(env->term, "\r\n");
            eb->cur_row = 0;
            eb->cur_rows = 1;
            eb->input_rows = 1;
            eb->view_first_row = 0;
            eb->view_rows = 1;
            eb->view_input_rows = 1;
            term_reset_line_state(env->term);
            term_start_of_line(env->term);
            redraw_prompt_prefix_lines(env, eb);
        }
        if (eb->completion_auto_menu_visible) {
            edit_refresh_completion_auto_menu(env, eb, false);
        } else if (!eb->completion_menu_active) {
            edit_refresh(env, eb);
        }
        return true;
    }

    // recalculate the row layout assuming the hardwrapping for the new terminal
    // width
    ssize_t promptw, cpromptw;
    edit_get_prompt_width(env, eb, false, &promptw, &cpromptw);
    (void)sbuf_insert_at(eb->input, sbuf_string(eb->hint),
                         eb->pos);  // insert used hint

    stringbuf_t* extra = edit_render_extra(env, eb, NULL, NULL);
    rowcol_t rc = {0};
    const ssize_t rows_input =
        sbuf_get_wrapped_rc_at_pos(eb->input, eb->inputw, newtermw, promptw, cpromptw,
                                   env->line_wrap_marker_width, eb->pos, &rc);
    rowcol_t rc_extra = {0};
    ssize_t rows_extra = 0;
    if (extra != NULL) {
        rows_extra = sbuf_get_wrapped_rc_at_pos(extra, eb->termw, newtermw, 0, 0,
                                                env->line_wrap_marker_width, 0 /*pos*/, &rc_extra);
    }
    ssize_t rows = rows_input + rows_extra;
    debug_msg(
        "edit: resize: new rows: %zd, cursor row: %zd (previous: rows: %zd, "
        "cursor row %zd)\n",
        rows, rc.row, eb->cur_rows, eb->cur_row);

    // update the newly calculated row and rows (but keep enough history to clear old lines)
    if (rc.row > eb->cur_row) {
        eb->cur_row = rc.row;
    }
    if (rows > eb->cur_rows) {
        eb->cur_rows = rows;
    } else if (rows < eb->cur_rows) {
        eb->cur_rows++;
    }
    eb->termw = newtermw;
    eb->inputw = newtermw;
    // Layout included the displayed hint; refresh and completion generation need
    // the actual input so the hint is neither duplicated nor treated as typed text.
    sbuf_delete_at(eb->input, eb->pos, sbuf_len(eb->hint));
    if (eb->completion_auto_menu_visible) {
        edit_refresh_completion_auto_menu(env, eb, false);
    } else if (!eb->completion_menu_active) {
        edit_refresh(env, eb);
    }

    sbuf_free(extra);
    return true;
}

static void editor_append_hint_help(editor_t* eb, const char* help) {
    sbuf_clear(eb->hint_help);
    if (help != NULL) {
        sbuf_replace(eb->hint_help, "[ic-info]");
        (void)sbuf_append(eb->hint_help, help);
        (void)sbuf_append(eb->hint_help, "[/ic-info]\n");
    }
}

// refresh with possible hint
// The final redraw of a main-loop edit. The status update comes first, after the hint
// completions exist, so one redraw shows both instead of a second redraw for the status.
static void edit_refresh_with_status(ic_env_t* env, editor_t* eb) {
    if (eb->main_key_dispatch) {
        (void)edit_update_status_message(env, eb);
    }
    edit_refresh(env, eb);
}

static void edit_refresh_hint(ic_env_t* env, editor_t* eb) {
    if (eb->refresh_suppressed) {
        eb->refresh_pending = true;
        return;
    }

    eb->refresh_pending = false;

    if (eb->main_key_dispatch) {
        if (eb->burst_key && tty_input_pending(env->tty)) {
            // More keys wait. Skip the hint, status, and redraw for this state: the main loop
            // does them once the input is idle or before a key that needs them.
            sbuf_clear(eb->hint);
            sbuf_clear(eb->hint_help);
            completions_clear(env->completions);
            eb->refresh_deferred = true;
            return;
        }
        eb->refresh_deferred = false;
    }

    // Hints are recomputed on every edit; clear any previous inline state first
    // so stale suggestions are never redrawn when the new buffer has no hint.
    sbuf_clear(eb->hint);
    sbuf_clear(eb->hint_help);
    completions_clear(env->completions);

    // The active menu regenerates candidates and redraws after each edit.
    if (eb->completion_menu_active) {
        return;
    }
    if (eb->completion_auto_menu_visible) {
        sbuf_clear(eb->extra);
        eb->completion_auto_menu_visible = false;
    }
    if (env->completion_auto_menu) {
        // Shared search/palette menus temporarily disable undo while editing their query.
        if (!eb->disable_undo) {
            edit_refresh_completion_auto_menu(env, eb, true);
        } else {
            edit_refresh(env, eb);
        }
        return;
    }

    if (env->no_hint || edit_current_line_is_empty(eb)) {
        edit_refresh_with_status(env, eb);
        return;
    }

    if (env->hint_delay > 0) {
        // refresh without hint first
        edit_refresh(env, eb);
    }

    // and see if we can construct a hint (displayed after a delay)
    ssize_t count =
        completions_generate_hint(env, env->completions, sbuf_string(eb->input), eb->pos, 2);
    bool has_spell_completion =
        (count >= 1 && edit_completion_is_current_word_spell(env, eb, 0, NULL, NULL));
    if (count >= 1) {
        const char* help = NULL;
        const char* hint = completions_get_hint(env->completions, 0, &help);
        if (hint != NULL && *hint != '\0') {
            sbuf_replace(eb->hint, hint);
            editor_append_hint_help(eb, help);
            // do auto-tabbing?
            if (env->complete_autotab) {
                stringbuf_t* sb = sbuf_new(env->mem);  // temporary buffer for completion
                if (sb != NULL) {
                    sbuf_replace(sb, sbuf_string(eb->input));
                    ssize_t pos = eb->pos;
                    const char* extra_hint = hint;
                    do {
                        ssize_t newpos = sbuf_insert_at(sb, extra_hint, pos);
                        if (newpos <= pos) {
                            break;
                        }
                        pos = newpos;
                        count = completions_generate_hint(env, env->completions, sbuf_string(sb),
                                                          pos, 2);
                        if (count == 1) {
                            const char* extra_help = NULL;
                            extra_hint = completions_get_hint(env->completions, 0, &extra_help);
                            if (extra_hint != NULL) {
                                editor_append_hint_help(eb, extra_help);
                                (void)sbuf_append(eb->hint, extra_hint);
                            }
                        }
                    } while (count == 1);
                    sbuf_free(sb);
                }
            }
        }
    }

    if (env->hint_delay <= 0 || has_spell_completion) {
        // refresh with hint directly
        edit_refresh_with_status(env, eb);
    }
}

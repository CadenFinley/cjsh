/*
  editline_api.c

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

/* Public API for buffer control during readline.
   This file is included in editline.c. */

ic_public bool ic_set_buffer(const char* buffer) {
    ic_env_t* env = ic_get_env();
    if (env == NULL || env->current_editor == NULL) {
        return false;
    }

    editor_t* eb = env->current_editor;

    // Clear or set the buffer
    if (buffer == NULL) {
        sbuf_clear(eb->input);
        eb->pos = 0;
    } else {
        sbuf_replace(eb->input, buffer);
        eb->pos = sbuf_len(eb->input);  // Move cursor to end
    }

    // Mark as modified
    eb->modified = true;

    // Refresh the display
    if (!env->readline_terminal_suspended) {
        edit_refresh(env, eb);
    }

    return true;
}

ic_public const char* ic_get_buffer(void) {
    ic_env_t* env = ic_get_env();
    if (env == NULL || env->current_editor == NULL) {
        return NULL;
    }

    editor_t* eb = env->current_editor;
    return sbuf_string(eb->input);
}

ic_public bool ic_execute_key_action(ic_key_action_t action) {
    ic_env_t* env = ic_get_env();
    if (env == NULL || env->current_editor == NULL || action == IC_KEY_ACTION_RUNOFF ||
        action < IC_KEY_ACTION_NONE || action >= IC_KEY_ACTION__MAX) {
        return false;
    }

    return key_action_execute(env, env->current_editor, action, KEY_NONE);
}

ic_public bool ic_get_cursor_pos(size_t* out_pos) {
    ic_env_t* env = ic_get_env();
    if (env == NULL || env->current_editor == NULL || out_pos == NULL) {
        return false;
    }

    editor_t* eb = env->current_editor;
    *out_pos = (size_t)(eb->pos >= 0 ? eb->pos : 0);
    return true;
}

ic_public bool ic_set_cursor_pos(size_t pos) {
    ic_env_t* env = ic_get_env();
    if (env == NULL || env->current_editor == NULL) {
        return false;
    }

    editor_t* eb = env->current_editor;
    ssize_t len = sbuf_len(eb->input);

    // Clamp position to valid range. Compare unsigned: a huge pos is negative as ssize_t.
    if (len < 0 || pos > (size_t)len) {
        pos = (size_t)len;
    }

    eb->pos = (ssize_t)pos;
    if (!env->readline_terminal_suspended) {
        edit_refresh(env, eb);
    }
    return true;
}

ic_public bool ic_suspend_readline_terminal(void) {
    ic_env_t* env = ic_get_env();
    if (env == NULL || env->current_editor == NULL || env->tty == NULL || env->term == NULL ||
        env->readline_terminal_suspended) {
        return false;
    }

    editor_t* eb = env->current_editor;
    env->suspended_mouse_reporting_enabled = eb->mouse_reporting_enabled;
    env->suspended_focus_reporting_enabled = eb->mouse_focus_reporting_enabled;

    edit_set_mouse_focus_reporting(env, eb, false);
    edit_set_mouse_reporting_enabled(env, eb, false);
    if (env->bracketed_paste_enabled && term_is_interactive(env->term)) {
        term_write(env->term, "\x1b[?2004l");
        env->bracketed_paste_enabled = false;
    }
    term_attr_reset(env->term);
    term_flush(env->term);

    if (env->typeahead_enabled) {
        tty_enable_typeahead_capture_mode(env->tty, false);
    }
    term_end_raw(env->term, false);
    tty_end_raw(env->tty);
    env->readline_terminal_suspended = true;
    return true;
}

ic_public bool ic_resume_readline_terminal(void) {
    ic_env_t* env = ic_get_env();
    if (env == NULL || env->current_editor == NULL || env->tty == NULL || env->term == NULL ||
        !env->readline_terminal_suspended) {
        return false;
    }

    editor_t* eb = env->current_editor;
    tty_adopt_external_modes(env->tty);
    if (!tty_start_raw(env->tty)) {
        return false;
    }
    term_start_raw(env->term);
    if (env->typeahead_enabled) {
        tty_enable_typeahead_capture_mode(env->tty, true);
    }
    if (term_is_interactive(env->term)) {
        term_write(env->term, "\x1b[?2004h");
        env->bracketed_paste_enabled = true;
    }

    env->readline_terminal_suspended = false;
    env->readline_event_pending = (env->readline_event_callback != NULL);
    if (env->suspended_mouse_reporting_enabled) {
        edit_set_mouse_reporting_enabled(env, eb, true);
    }
    if (env->suspended_focus_reporting_enabled) {
        edit_set_mouse_focus_reporting(env, eb, true);
    }
    env->suspended_mouse_reporting_enabled = false;
    env->suspended_focus_reporting_enabled = false;

    term_reset_line_state(env->term);
    term_start_of_line(env->term);
    eb->cur_row = 0;
    eb->cur_rows = 1;
    eb->input_rows = 1;
    eb->view_first_row = 0;
    eb->view_rows = 1;
    eb->view_input_rows = 1;
    edit_write_prompt(env, eb, 0, false, 0, 0, 0, false);
    edit_refresh(env, eb);
    return true;
}

ic_public bool ic_request_submit(void) {
    ic_env_t* env = ic_get_env();
    if (env == NULL || env->current_editor == NULL) {
        return false;
    }

    editor_t* eb = env->current_editor;
    eb->request_submit = true;
    return true;
}

ic_public bool ic_current_loop_advance_with_prompt(const char* new_buffer,
                                                   const char* preserved_prompt,
                                                   const char* preserved_inline_right) {
    ic_env_t* env = ic_get_env();
    if (env == NULL || env->current_editor == NULL) {
        return false;
    }

    editor_t* eb = env->current_editor;
    const char* original_inline_right = eb->inline_right_text;
    stringbuf_t* original_prompt = NULL;

    if (preserved_prompt != NULL) {
        original_prompt = sbuf_new(env->mem);
        if (original_prompt == NULL) {
            return false;
        }
        if (eb->prompt_prefix_text != NULL) {
            (void)sbuf_append(original_prompt, eb->prompt_prefix_text);
        }
        (void)sbuf_append(original_prompt, eb->prompt_text);
    }

    if ((preserved_prompt != NULL || preserved_inline_right != NULL) &&
        !ic_current_loop_reset(NULL, preserved_prompt, preserved_inline_right)) {
        sbuf_free(original_prompt);
        return false;
    }

    // Leave only the prompt and real input behind. Transient menu, status, and hint rows
    // belong to the active editor and should not become terminal output.
    sbuf_clear(eb->extra);
    sbuf_clear(eb->status);
    sbuf_clear(eb->status_shortcuts);
    sbuf_clear(eb->mouse_status);
    sbuf_clear(eb->hint);
    sbuf_clear(eb->hint_help);
    edit_refresh(env, eb);

    // Move below the complete rendered editor without clearing it. Prompt prefix lines live
    // above the viewport, so the visible cursor offset is sufficient to reach its last row.
    const ssize_t visible_cursor_row = edit_view_cursor_row(eb);
    const ssize_t rendered_rows = (eb->view_rows > 0 ? eb->view_rows : 1);
    term_start_of_line(env->term);
    term_down(env->term, rendered_rows - visible_cursor_row - 1);
    term_writeln(env->term, "");

    sbuf_replace(eb->input, (new_buffer != NULL ? new_buffer : ""));
    eb->pos = sbuf_len(eb->input);
    eb->modified = true;
    eb->cur_rows = 1;
    eb->input_rows = 1;
    eb->cur_row = 0;
    eb->view_first_row = 0;
    eb->view_rows = 1;
    eb->view_input_rows = 1;

    if (original_prompt != NULL) {
        const char* prompt_text = sbuf_string(original_prompt);
        mem_free(env->mem, (void*)eb->prompt_text);
        eb->prompt_text = extract_last_prompt_line(env->mem, prompt_text);
        eb->prompt_prefix_lines = print_prompt_prefix_lines(env, eb, prompt_text);
        eb->prompt_begins_with_newline = (prompt_text[0] == '\n');
        eb->replace_prompt_line_with_number = prompt_line_should_use_line_numbers(env, eb);
    } else if (eb->prompt_prefix_lines > 0) {
        redraw_prompt_prefix_lines(env, eb);
    }
    if (preserved_inline_right != NULL) {
        eb->inline_right_text = original_inline_right;
        eb->inline_right_width = 0;
    }
    edit_write_prompt(env, eb, 0, false, 0, 0, 0, false);
    edit_refresh(env, eb);
    sbuf_free(original_prompt);
    return true;
}

ic_public bool ic_current_loop_advance(const char* new_buffer) {
    return ic_current_loop_advance_with_prompt(new_buffer, NULL, NULL);
}

ic_public bool ic_show_menu(const char* prompt_text, const ic_menu_item_t* items, size_t count,
                            size_t* selected_index) {
    return ic_show_menu_ex(prompt_text, items, count, selected_index, NULL);
}

ic_public bool ic_show_menu_ex(const char* prompt_text, const ic_menu_item_t* items, size_t count,
                               size_t* selected_index, ic_menu_accept_t* accept) {
    if (accept != NULL) {
        *accept = IC_MENU_ACCEPT_NONE;
    }
    ic_env_t* env = ic_get_env();
    if (env == NULL || env->current_editor == NULL || env->tty == NULL || items == NULL ||
        count == 0) {
        return false;
    }

    const ssize_t item_count = to_ssize_t(count);
    if (item_count <= 0) {
        return false;
    }
    for (ssize_t i = 0; i < item_count; ++i) {
        if (items[i].label == NULL || items[i].label[0] == '\0') {
            return false;
        }
    }

    const char* prompt = (prompt_text != NULL ? prompt_text : "select: ");
    return edit_custom_menu(env, env->current_editor, prompt, items, item_count, selected_index,
                            accept);
}

ic_public bool ic_current_loop_refresh_status(void) {
    ic_env_t* env = ic_get_env();
    if (env == NULL || env->current_editor == NULL) {
        return false;
    }

    editor_t* eb = env->current_editor;
    if (eb->refresh_suppressed) {
        eb->refresh_pending = true;
    } else if (edit_update_status_message(env, eb)) {
        edit_refresh(env, eb);
    }
    return true;
}

ic_public bool ic_current_loop_reset(const char* new_buffer, const char* new_prompt,
                                     const char* new_inline_right) {
    ic_env_t* env = ic_get_env();
    if (env == NULL || env->current_editor == NULL) {
        return false;
    }

    editor_t* eb = env->current_editor;

    // Prefix lines live outside eb->cur_rows, so clear the complete old prompt before
    // replacing any of the state used to locate it.
    const ssize_t old_prompt_prefix_lines = eb->prompt_prefix_lines;
    term_begin_update(env->term);
    edit_clear_for_redraw(env, eb, old_prompt_prefix_lines);

    // Update buffer if provided
    if (new_buffer != NULL) {
        sbuf_replace(eb->input, new_buffer);
        eb->pos = sbuf_len(eb->input);  // Move cursor to end
        eb->modified = true;
    }

    // Update prompt if provided
    if (new_prompt != NULL) {
        // Free the old prompt text
        mem_free(env->mem, (void*)eb->prompt_text);

        // Extract and set the new prompt (handle multi-line prompts)
        char* last_line_prompt = extract_last_prompt_line(env->mem, new_prompt);
        eb->prompt_text = last_line_prompt;

        // Print prefix lines if any
        eb->prompt_prefix_lines = print_prompt_prefix_lines(env, eb, new_prompt);
        eb->prompt_begins_with_newline = (new_prompt[0] == '\n');
        eb->replace_prompt_line_with_number = prompt_line_should_use_line_numbers(env, eb);
    } else if (old_prompt_prefix_lines > 0) {
        // The display was fully cleared even when only the buffer or right prompt changed.
        redraw_prompt_prefix_lines(env, eb);
    }

    // Update inline right text if provided
    if (new_inline_right != NULL) {
        eb->inline_right_text = new_inline_right;
        eb->inline_right_width = 0;  // Will be recalculated
    }

    // Rewrite the prompt
    edit_write_prompt(env, eb, 0, false, 0, 0, 0, false);

    if (edit_update_status_message(env, eb) && eb->refresh_suppressed) {
        eb->refresh_pending = true;
    }

    // Refresh the entire display
    edit_refresh(env, eb);
    term_end_update(env->term);

    return true;
}

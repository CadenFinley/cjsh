/*
  editline_loop.c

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

/* The main edit loop and its helpers.
   This file is included in editline.c. */

static bool apply_default_multiline_start_lines(ic_env_t* env, editor_t* eb) {
    if (env == NULL || eb == NULL || eb->input == NULL || env->singleline_only) {
        return false;
    }

    size_t desired = env->multiline_start_line_count;
    if (desired <= 1) {
        return false;
    }

    if (sbuf_len(eb->input) > 0) {
        return false;
    }

    const size_t max_lines = 256;
    if (desired > max_lines) {
        desired = max_lines;
    }

    bool appended = false;
    for (size_t i = 1; i < desired; ++i) {
        if (sbuf_append_char(eb->input, '\n') < 0) {
            break;
        }
        appended = true;
    }

    return appended;
}

static bool insert_initial_input(const char* initial_input, editor_t* eb, size_t cursor_pos,
                                 bool cursor_pos_set) {
    if (initial_input == NULL) {
        return false;
    }

    ssize_t length = ic_strlen(initial_input);
    bool has_trailing_enter = false;
    while (!cursor_pos_set && length > 0) {
        char ch = initial_input[length - 1];
        if (ch == '\n' || ch == '\r') {
            has_trailing_enter = true;
            length--;
        } else {
            break;
        }
    }

    sbuf_clear(eb->input);
    if (length > 0) {
        (void)sbuf_append_n(eb->input, initial_input, length);
    }
    eb->pos = sbuf_len(eb->input);
    if (cursor_pos_set && cursor_pos < to_size_t(eb->pos)) {
        eb->pos = to_ssize_t(cursor_pos);
    }
    return has_trailing_enter;
}

static bool edit_set_status_text(stringbuf_t* block, const char* text) {
    if (strcmp(sbuf_string(block), text) == 0) {
        return false;
    }
    sbuf_replace(block, text);
    return true;
}

static bool edit_update_status_message(ic_env_t* env, editor_t* eb) {
    if (env == NULL || eb == NULL || eb->status == NULL) {
        return false;
    }

    // A bracketed paste already batches redraws. Batch status callbacks too:
    // they may parse the input or search the filesystem for every character.
    // The next loop iteration after the paste ends updates the complete input.
    // Typed-ahead keys also wait: the deferred redraw updates the status once.
    if (eb->refresh_suppressed || eb->refresh_deferred) {
        return false;
    }

    const char* custom_message = NULL;
    if (env->status_message_callback != NULL) {
        const char* input_text = sbuf_string(eb->input);
        custom_message = env->status_message_callback(input_text != NULL ? input_text : "",
                                                      env->status_message_arg);
        if (custom_message != NULL && custom_message[0] == '\0') {
            custom_message = NULL;
        }
    }

    char spell_buffer[EDIT_STATUS_HINT_BUFFER_LEN];
    const char* spell_message = NULL;
    if (edit_format_spell_status_hint(env, eb, spell_buffer, sizeof(spell_buffer))) {
        spell_message = spell_buffer;
    }
    stringbuf_t* custom_combined = NULL;
    if (spell_message != NULL) {
        if (custom_message == NULL) {
            custom_message = spell_message;
        } else {
            custom_combined = sbuf_new(eb->mem);
            if (custom_combined != NULL) {
                (void)sbuf_append(custom_combined, custom_message);
                ssize_t custom_len = sbuf_len(custom_combined);
                if (custom_len > 0) {
                    const char* existing = sbuf_string(custom_combined);
                    if (existing != NULL && existing[custom_len - 1] != '\n') {
                        (void)sbuf_append_char(custom_combined, '\n');
                    }
                }
                (void)sbuf_append(custom_combined, spell_message);
                custom_message = sbuf_string(custom_combined);
            }
        }
    }

    const bool has_custom_message = (custom_message != NULL);
    const bool input_empty = (eb->input == NULL ? true : (sbuf_len(eb->input) == 0));
    const ic_status_hint_mode_t mode = env->status_hint_mode;

    bool request_default = false;
    switch (mode) {
        case IC_STATUS_HINT_OFF:
            request_default = false;
            break;
        case IC_STATUS_HINT_NORMAL:
            request_default = (!has_custom_message && input_empty);
            break;
        case IC_STATUS_HINT_TRANSIENT:
            request_default = !has_custom_message;
            break;
        case IC_STATUS_HINT_PERSISTENT:
            request_default = true;
            break;
        default:
            request_default = !has_custom_message;
            break;
    }

    char shortcuts[EDIT_STATUS_HINT_BUFFER_LEN] = "";
    if (request_default) {
        (void)edit_format_default_status_hints(env, shortcuts, sizeof(shortcuts));
    }

    const char* mouse_status = "";
    char mouse_status_bbcode[EDIT_STATUS_HINT_BUFFER_LEN];
    if ((eb->mouse_reporting_enabled || eb->mouse_terminal_selection_suspended) &&
        env->mouse_reporting_status_line_enabled) {
        char mouse_status_text[EDIT_STATUS_HINT_BUFFER_LEN];
        edit_format_mouse_enabled_status_hint(env, true, mouse_status_text,
                                              sizeof(mouse_status_text));
        if (snprintf(mouse_status_bbcode, sizeof(mouse_status_bbcode), "[ic-status]%s[/]",
                     mouse_status_text) >= 0) {
            mouse_status = mouse_status_bbcode;
        } else {
            mouse_status = "[ic-status]Mouse clicking is enabled[/]";
        }
    }

    bool changed = edit_set_status_text(eb->mouse_status, mouse_status);
    changed = edit_set_status_text(eb->status_shortcuts, shortcuts) || changed;
    changed = edit_set_status_text(eb->status, has_custom_message ? custom_message : "") || changed;
    sbuf_free(custom_combined);
    return changed;
}

// Text keys and backspace only edit the buffer. A burst of them can share one redraw.
static bool edit_key_is_burst_edit(code_t c) {
    unicode_t u = 0;
    return c == KEY_BACKSP || (code_is_unicode(c, &u) && ((u >= ' ' && u < 0x7F) || u >= 0xA0));
}

// Do the hint, status, and redraw that typed-ahead keys postponed.
static void edit_flush_deferred_refresh(ic_env_t* env, editor_t* eb) {
    if (!eb->refresh_deferred) {
        return;
    }
    eb->main_key_dispatch = true;
    eb->burst_key = false;
    edit_refresh_hint(env, eb);
    eb->refresh_deferred = false;
    eb->main_key_dispatch = false;
    // As the loop top does after an edit: a delayed hint redraw has not shown the status.
    if (edit_update_status_message(env, eb)) {
        edit_refresh(env, eb);
    }
}

static bool edit_should_submit_current_buffer(ic_env_t* env, editor_t* eb) {
    if (env == NULL || eb == NULL) {
        return true;
    }

    ic_check_for_continuation_or_return_fun_t* callback = env->continuation_check_callback;
    if (callback == NULL) {
        return true;
    }

    const char* buffer = sbuf_string(eb->input);
    if (buffer == NULL) {
        buffer = "";
    }

    return callback(buffer, env->continuation_check_arg);
}

static bool edit_prepare_submission(ic_env_t* env, editor_t* eb) {
    bool should_submit = edit_should_submit_current_buffer(env, eb);
    if (should_submit && edit_try_spell_correct_on_enter(env, eb)) {
        should_submit = edit_should_submit_current_buffer(env, eb);
    }
    if (!should_submit && !env->singleline_only) {
        eb->request_submit = false;
        edit_insert_auto_indented_linefeed(env, eb);
        return false;
    }
    return true;
}

static void edit_release_editor(ic_env_t* env, editor_t* eb) {
    if (env == NULL || eb == NULL) {
        return;
    }
    editstate_done(env->mem, &eb->undo);
    editstate_done(env->mem, &eb->redo);
    attrbuf_free(eb->attrs);
    attrbuf_free(eb->attrs_extra);
    edit_highlight_cache_clear(eb);
    mem_free(env->mem, eb->highlight_cache);
    sbuf_free(eb->input);
    sbuf_free(eb->extra);
    sbuf_free(eb->status);
    sbuf_free(eb->status_shortcuts);
    sbuf_free(eb->mouse_status);
    sbuf_free(eb->hint);
    sbuf_free(eb->hint_help);
    sbuf_free(eb->history_prefix);
    history_snapshot_free(env->history, &eb->history_snapshot);
    mem_free(env->mem, eb->rendered_hint_snapshot);
    mem_free(env->mem, (void*)eb->prompt_text);
    mem_free(env->mem, eb->prompt_prefix_text);
}

static char* edit_line(ic_env_t* env, const char* prompt_text, const char* inline_right_text) {
    env->last_readline_disposition = IC_READLINE_DISPOSITION_ERROR;

    // set up an edit buffer
    editor_t eb;
    memset(&eb, 0, sizeof(eb));
    eb.mem = env->mem;
    eb.input = sbuf_new(env->mem);
    // Show control bytes in the input as "^[" so they never reach the terminal raw.
    sbuf_set_caret_controls(eb.input, true);
    eb.extra = sbuf_new(env->mem);
    eb.status = sbuf_new(env->mem);
    eb.status_shortcuts = sbuf_new(env->mem);
    eb.mouse_status = sbuf_new(env->mem);
    eb.hint = sbuf_new(env->mem);
    eb.hint_help = sbuf_new(env->mem);
    eb.history_prefix = sbuf_new(env->mem);
    eb.termw = term_get_width(env->term);
    eb.inputw = eb.termw;
    eb.termh = term_get_height(env->term);
    eb.pos = 0;
    eb.cur_rows = 1;
    eb.input_rows = 1;
    eb.cur_row = 0;
    eb.view_rows = 1;
    eb.view_input_rows = 1;
    eb.modified = false;

    const char* original_prompt = (prompt_text != NULL ? prompt_text : "");
    bool line_has_content = term_line_has_visible_content(env->term);
    bool cursor_at_line_start = (!line_has_content || term_is_cursor_at_line_start(env->term));
    if (!line_has_content && env->tty != NULL && tty_input_pending(env->tty)) {
        line_has_content = true;
        cursor_at_line_start = false;
    }
    if (line_has_content && !cursor_at_line_start) {
        ssize_t eol_width = 0;
        const char* eol_mark = env->prompt_eol_mark;

        if (eol_mark != NULL) {
            if (env->bbcode != NULL) {
                eol_width = bbcode_column_width(env->bbcode, eol_mark);
                if (eol_width < 0) {
                    eol_width = 0;
                }
                if (eol_mark[0] != '\0') {
                    bbcode_print(env->bbcode, eol_mark);
                }
            } else {
                eol_width = ic_strlen(eol_mark);
                term_write(env->term, eol_mark);
            }
        } else {
            char fallback_mark = '%';
#if !defined(_WIN32)
            if (geteuid() == 0) {
                fallback_mark = '#';
            }
#endif

            attr_t eol_attr = attr_default();
            eol_attr.x.bold = IC_ON;
            eol_attr.x.reverse = IC_ON;
            term_set_attr(env->term, eol_attr);
            term_write_char(env->term, fallback_mark);
            term_attr_reset(env->term);
            eol_width = 1;
        }

        ssize_t termw = term_get_width(env->term);
        ssize_t pad = termw - eol_width;
        if (pad < 0) {
            pad = 0;
        }
        if (pad > 0) {
            term_write_repeat(env->term, " ", pad);
        }
        term_write_char(env->term, '\r');
        term_write_repeat(env->term, " ", eol_width);
        term_write_char(env->term, '\r');
    }

    term_set_track_output(env->term, false);

    // Initialize unused rows with the default background before drawing a new prompt.
    term_attr_reset(env->term);
    term_clear_lines_to_end(env->term);

    if (!env->bracketed_paste_enabled && env->term != NULL && term_is_interactive(env->term)) {
        term_write(env->term, "\x1b[?2004h");
        env->bracketed_paste_enabled = true;
    }

    // Handle multi-line prompts: print prefix lines and use only the last line
    // as the prompt
    eb.prompt_prefix_lines = print_prompt_prefix_lines(env, &eb, original_prompt);
    eb.prompt_begins_with_newline = (original_prompt[0] == '\n');
    char* last_line_prompt = extract_last_prompt_line(env->mem, original_prompt);
    eb.prompt_text = last_line_prompt;
    eb.replace_prompt_line_with_number = prompt_line_should_use_line_numbers(env, &eb);

    eb.inline_right_text = inline_right_text;
    eb.inline_right_width = 0;
    eb.line_number_column_width = 0;

    eb.history_idx = 0;
    editstate_init(&eb.undo);
    editstate_init(&eb.redo);

    // Set this editor as the current active editor
    env->current_editor = &eb;
    // Catch events that arrived before this readline installed its wakeup channel.
    env->readline_event_pending = (env->readline_event_callback != NULL);
    edit_reset_mouse_reporting_session(env, &eb, true);

    // Insert initial input if present
    bool seeded_multiline_lines = false;
    bool initial_requests_submit = false;

    if (env->initial_input != NULL) {
        initial_requests_submit = insert_initial_input(
            env->initial_input, &eb, env->initial_cursor_pos, env->initial_cursor_pos_set);
        // Expand pending abbreviations in pre-seeded buffers (e.g., typeahead with trailing
        // space). A caller-supplied cursor means this is an exact editor-state restore.
        if (!env->initial_cursor_pos_set) {
            (void)edit_expand_abbreviation_if_needed(env, &eb, false);
        }
    } else {
        seeded_multiline_lines = apply_default_multiline_start_lines(env, &eb);
    }

    if (eb.input == NULL || eb.extra == NULL || eb.status == NULL || eb.status_shortcuts == NULL ||
        eb.mouse_status == NULL || eb.hint == NULL || eb.hint_help == NULL ||
        eb.history_prefix == NULL) {
        env->current_editor = NULL;
        edit_release_editor(env, &eb);
        return NULL;
    }

    // caching
    if (!(env->no_highlight && env->no_bracematch)) {
        eb.attrs = attrbuf_new(env->mem);
        eb.attrs_extra = attrbuf_new(env->mem);
    }

    // show prompt
    edit_write_prompt(env, &eb, 0, false, 0, 0, 0, false);

    // Force refresh if initial input was provided to display it immediately
    if (env->initial_input != NULL) {
        edit_refresh(env, &eb);
    } else if (inline_right_text != NULL || seeded_multiline_lines) {
        edit_refresh(env, &eb);
    }

    // always a history entry for the current input
    history_begin_edit(env->history);

    if (edit_update_status_message(env, &eb)) {
        if (eb.refresh_suppressed) {
            eb.refresh_pending = true;
        } else {
            edit_refresh(env, &eb);
        }
    }

    // process keys
    code_t c = KEY_NONE;  // current key code
    bool has_pending_key = false;
    code_t pending_key = KEY_NONE;
    bool ctrl_c_pressed = false;
    bool ctrl_d_pressed = false;
    bool stop_event_received = false;
    bool idle_timeout_received = false;
    bool hint_delay_satisfied = false;
    edit_note_input_activity(env, &eb);
    eb.refresh_deadline_ms =
        edit_deadline_after(edit_monotonic_time_ms(), env->prompt_refresh_interval);

edit_loop_entry:
    if (!initial_requests_submit) {
        while (true) {
            eb.main_key_dispatch = false;
            edit_process_readline_event(env);
            if (eb.refresh_deferred && !eb.refresh_suppressed &&
                (eb.request_submit || !tty_input_pending(env->tty))) {
                edit_flush_deferred_refresh(env, &eb);
            }
            if (edit_update_status_message(env, &eb)) {
                if (eb.refresh_suppressed) {
                    eb.refresh_pending = true;
                } else {
                    edit_refresh(env, &eb);
                }
            }
            edit_flush_notifications(env, &eb);

            if (eb.request_submit) {
                // Clear history preview when submitting
                edit_clear_history_preview(&eb);
                if (edit_expand_abbreviation_if_needed(env, &eb, false)) {
                    edit_refresh(env, &eb);
                }
                if (!edit_prepare_submission(env, &eb)) {
                    continue;
                }
                c = KEY_ENTER;
                break;
            }

            if (has_pending_key) {
                c = pending_key;
                has_pending_key = false;
            } else {
                // read a character
                term_flush(env->term);
                // Wheel bursts prevent a synchronous position query once input is queued.
                // Locate a scrollable editor while idle, then maintain the cache on redraw.
                if (eb.input_scrollbar.rows > 0 && eb.mouse_reporting_enabled &&
                    !eb.refresh_suppressed && !eb.last_screen_cursor_known &&
                    !eb.input_scrollbar_cursor_query_attempted && !tty_input_pending(env->tty)) {
                    eb.input_scrollbar_cursor_query_attempted = true;
                    (void)edit_query_screen_cursor_pos(env, &eb);
                }
                if (env->idle_timeout > 0 || eb.status_message_refresh_pending ||
                    edit_prompt_refresh_enabled(env)) {
                    while (true) {
                        // A negative wait blocks until input arrives.
                        long idle_remaining =
                            (env->idle_timeout > 0 ? edit_milliseconds_until(eb.idle_deadline_ms)
                                                   : -1);
                        if (idle_remaining == 0) {
                            idle_timeout_received = true;
                            c = KEY_NONE;
                            break;
                        }

                        long wait_ms = idle_remaining;
                        if (eb.status_message_refresh_pending &&
                            env->status_message_callback != NULL) {
                            long status_remaining =
                                edit_milliseconds_until(eb.status_message_deadline_ms);
                            if (wait_ms < 0 || status_remaining < wait_ms) {
                                wait_ms = status_remaining;
                            }
                        }
                        bool waiting_for_hint =
                            (!hint_delay_satisfied && env->hint_delay > 0 && sbuf_len(eb.hint) > 0);
                        int64_t hint_deadline_ms = eb.last_activity_ms + (int64_t)env->hint_delay;
                        if (waiting_for_hint) {
                            long hint_remaining = edit_milliseconds_until(hint_deadline_ms);
                            if (hint_remaining == 0) {
                                edit_refresh(env, &eb);
                                hint_delay_satisfied = true;
                                continue;
                            }
                            if (wait_ms < 0 || hint_remaining < wait_ms) {
                                wait_ms = hint_remaining;
                            }
                        }
                        if (edit_prompt_refresh_enabled(env)) {
                            if (edit_run_prompt_refresh(env, &eb)) {
                                continue;
                            }
                            long refresh_remaining =
                                edit_milliseconds_until(eb.refresh_deadline_ms);
                            if (wait_ms < 0 || refresh_remaining < wait_ms) {
                                wait_ms = refresh_remaining;
                            }
                        }

                        if (tty_read_timeout(env->tty, wait_ms, &c)) {
                            if (c != KEY_EVENT_RESIZE && c != KEY_EVENT_READLINE) {
                                edit_note_input_activity(env, &eb);
                                hint_delay_satisfied = false;
                                if (waiting_for_hint) {
                                    sbuf_clear(eb.hint);
                                    sbuf_clear(eb.hint_help);
                                }
                            }
                            break;
                        }

                        if (env->idle_timeout > 0 &&
                            edit_milliseconds_until(eb.idle_deadline_ms) == 0) {
                            idle_timeout_received = true;
                            c = KEY_NONE;
                            break;
                        }
                        if (eb.status_message_refresh_pending &&
                            env->status_message_callback != NULL &&
                            edit_milliseconds_until(eb.status_message_deadline_ms) == 0) {
                            eb.status_message_refresh_pending = false;
                            env->status_message_debounce_active = true;
                            if (edit_update_status_message(env, &eb)) {
                                edit_refresh(env, &eb);
                            }
                            env->status_message_debounce_active = false;
                            continue;
                        }
                        if (waiting_for_hint && edit_milliseconds_until(hint_deadline_ms) == 0) {
                            edit_refresh(env, &eb);
                            hint_delay_satisfied = true;
                            continue;
                        }
                        if (edit_prompt_refresh_enabled(env) &&
                            edit_milliseconds_until(eb.refresh_deadline_ms) == 0) {
                            continue;
                        }

                        // An asynchronous terminal notification woke the reader.
                        // Let the normal resize/event path process it without
                        // treating it as user activity.
                        c = KEY_NONE;
                        break;
                    }
                } else if (env->hint_delay <= 0 || sbuf_len(eb.hint) == 0) {
                    // blocking read
                    c = tty_read(env->tty);
                } else {
                    // timeout to display hint
                    if (!tty_read_timeout(env->tty, env->hint_delay, &c)) {
                        // timed-out
                        if (sbuf_len(eb.hint) > 0) {
                            // display hint
                            edit_refresh(env, &eb);
                        }
                        c = tty_read(env->tty);
                    } else if (c != KEY_EVENT_READLINE && c != KEY_EVENT_RESIZE) {
                        // clear the pending hint if we got input before the delay
                        // expired
                        sbuf_clear(eb.hint);
                        sbuf_clear(eb.hint_help);
                    }
                }
            }

            if (idle_timeout_received) {
                break;
            }

            // update terminal in case of a resize (also detect polling changes)
            bool should_resize = c == KEY_EVENT_RESIZE || tty_term_resize_event(env->tty);
            // Pasted bytes skip the size poll: SIGWINCH still reports a resize during a paste.
            if (!should_resize && !eb.refresh_suppressed && term_update_dim(env->term)) {
                should_resize = true;
            }
            if (should_resize) {
                (void)edit_resize(env, &eb);
            }

            if (c == KEY_EVENT_RESIZE) {
                continue;
            }
            if (c == KEY_EVENT_READLINE) {
                env->readline_event_pending = true;
                continue;
            }

            if (!eb.refresh_suppressed) {
                const bool burst_key = edit_key_is_burst_edit(c);
                if (eb.refresh_deferred && !burst_key) {
                    // Other keys may read the hint, menus, or screen layout: draw first.
                    edit_flush_deferred_refresh(env, &eb);
                }
                eb.burst_key = burst_key;
                eb.main_key_dispatch = true;
            }

            if (eb.refresh_suppressed && c != IC_KEY_PASTE_END && c != KEY_EVENT_STOP &&
                c != KEY_EVENT_INTERRUPT) {
                // pasted bytes are data: insert text literally and drop control keys,
                // bindings, and abbreviations so a paste can never submit the line.
                unicode_t uchr = 0;
                if (c == KEY_TAB || (c == KEY_LINEFEED && !env->singleline_only)) {
                    edit_insert_unicode(env, &eb, c == KEY_TAB ? '\t' : '\n');
                } else if (code_is_unicode(c, &uchr) &&
                           ((uchr >= ' ' && uchr < 0x7F) || uchr >= 0xA0)) {
                    edit_insert_unicode(env, &eb, uchr);
                }
                continue;
            }

            ssize_t scrollbar_row = eb.cur_row;
            if (edit_scrollbar_event(env, &eb, &eb.input_scrollbar, c,
                                     eb.mouse_reporting_enabled && env->show_scrollbars,
                                     &eb.input_scrollbar.scroll_offset, &scrollbar_row)) {
                eb.input_scrollbar.scroll_pending =
                    (eb.input_scrollbar.scroll_offset != eb.view_first_row);
                if (scrollbar_row != eb.cur_row) {
                    rowcol_t scrollbar_rc = {0};
                    (void)edit_get_rowcol(env, &eb, &scrollbar_rc);
                    edit_set_pos_at_rowcol(env, &eb, scrollbar_row, scrollbar_rc.col);
                } else if (eb.input_scrollbar.scroll_pending) {
                    edit_refresh(env, &eb);
                }
                continue;
            }

            if (edit_maybe_resume_smart_mouse_reporting(env, &eb, c)) {
                continue;
            }

            if (edit_handle_input_scroll_wheel(env, &eb, c)) {
                continue;
            }

            if (eb.completion_auto_menu_visible && edit_menu_controls_handle_key(env, c)) {
                edit_refresh_completion_auto_menu(env, &eb, false);
                continue;
            }

            if (eb.completion_auto_menu_visible && (c == KEY_LINEFEED || c == WITH_ALT('r'))) {
                if (c == KEY_LINEFEED) {
                    eb.completion_menu_maximized = !eb.completion_menu_maximized;
                } else {
                    eb.clear_to_end_on_refresh = true;
                }
                edit_refresh_completion_auto_menu(env, &eb, false);
                continue;
            }

            // Activate before dismissing the passive list or yielding wheel input to the
            // terminal in smart mouse mode. The displayed candidates remain the source.
            if (edit_handle_completion_auto_menu_key(env, &eb, c)) {
                continue;
            }

            // clear hint only after a potential resize (so resize row calculations
            // are correct)
            const bool had_hint = (sbuf_len(eb.hint) > 0);
            char* pending_hint = (had_hint ? sbuf_strdup(eb.hint) : NULL);
            const char* hint_source =
                (had_hint ? completions_get_source(env->completions, 0) : NULL);
            const bool spell_hint = (hint_source != NULL && strcmp(hint_source, "spell") == 0);
            sbuf_clear(eb.hint);
            sbuf_clear(eb.hint_help);

            // Preserve the passive layout for mouse hit testing and resize events. Keyboard
            // input dismisses the old rendering; editing operations rebuild it for the new buffer.
            const code_t base_key = KEY_NO_MODS(c);
            if (eb.completion_auto_menu_visible && c != KEY_NONE && c != KEY_EVENT_RESIZE &&
                base_key != KEY_EVENT_MOUSE_OTHER && base_key != KEY_EVENT_MOUSE_WHEEL_UP &&
                base_key != KEY_EVENT_MOUSE_WHEEL_DOWN && base_key != KEY_EVENT_FOCUS_IN &&
                base_key != KEY_EVENT_FOCUS_OUT) {
                eb.completion_auto_menu_visible = false;
                eb.completion_menu_maximized = false;
                sbuf_clear(eb.extra);
                completions_clear(env->completions);
                if (code_is_virt_key(c)) {
                    edit_refresh(env, &eb);
                }
                if (c == KEY_ESC) {
                    eb.completion_auto_menu_dismissed = true;
                    mem_free(eb.mem, pending_hint);
                    continue;  // preserve input and wait for explicit completion to resume
                               // suggestions
                }
            }

            bool request_submit = false;

            if (c == KEY_CTRL_O) {
                c = KEY_ENTER;
            }

            if (edit_key_resets_last_arg_state(env, c)) {
                edit_reset_last_arg_state(&eb);
            }

            // if the user tries to move into a hint with right-cursor or end, either
            // materialize it or fall back to completion logic
            if ((c == KEY_RIGHT || c == KEY_END) && had_hint) {
                bool allow_force_completion = (c == KEY_END) || edit_pos_is_at_row_end(env, &eb);
                if (allow_force_completion) {
                    if (pending_hint != NULL && editor_pos_is_at_end(&eb) && !spell_hint) {
                        // Apply the inline hint directly when already at the end of the input
                        editor_start_modify(&eb);
                        ssize_t new_pos = sbuf_insert_at(eb.input, pending_hint, eb.pos);
                        if (new_pos >= 0) {
                            eb.pos = new_pos;
                        }
                        edit_refresh_hint(env, &eb);
                        mem_free(eb.mem, pending_hint);
                        pending_hint = NULL;
                        continue;
                    }
                    edit_generate_completions(env, &eb, true);
                    c = KEY_NONE;
                }
            }

            if ((c < IC_KEY_EVENT_BASE || c >= IC_KEY_UNICODE_MAX) &&
                key_binding_execute(env, &eb, c)) {
                if (pending_hint != NULL) {
                    mem_free(eb.mem, pending_hint);
                    pending_hint = NULL;
                }
                continue;
            }

            if (edit_key_is_mouse_toggle_binding(env, c)) {
                edit_toggle_mouse_reporting(env, &eb);
                if (pending_hint != NULL) {
                    mem_free(eb.mem, pending_hint);
                    pending_hint = NULL;
                }
                continue;
            }

            bool terminal_selection = false;
            if (edit_should_auto_suspend_mouse_reporting(env, &eb, c, &terminal_selection)) {
                edit_set_mouse_auto_suspended(env, &eb, true, terminal_selection);
                if (pending_hint != NULL) {
                    mem_free(eb.mem, pending_hint);
                    pending_hint = NULL;
                }
                continue;
            }

            if (eb.mouse_reporting_enabled && KEY_NO_MODS(c) == KEY_EVENT_MOUSE_OTHER &&
                (edit_activate_completion_auto_menu_on_click(env, &eb) ||
                 edit_handle_mouse_click(env, &eb, pending_hint))) {
                if (pending_hint != NULL) {
                    mem_free(eb.mem, pending_hint);
                    pending_hint = NULL;
                }
                continue;
            }

            if (pending_hint != NULL) {
                mem_free(eb.mem, pending_hint);
                pending_hint = NULL;
            }

            // Operations that may return
            if (c == KEY_ENTER) {
                // Clear history preview when submitting
                edit_clear_history_preview(&eb);
                if (!env->singleline_only && editor_pos_is_at_end(&eb) && eb.pos > 0 &&
                    sbuf_string(eb.input)[eb.pos - 1] == env->multiline_eol &&
                    edit_pos_is_at_row_end(env, &eb)) {
                    // At the end of the buffer, start a new row after a line-continuation.
                    // A continuation on an earlier line is already followed by content, so Enter
                    // there submits the complete buffer instead of adding another continuation.
                    edit_multiline_eol(env, &eb);
                } else if (!env->singleline_only && edit_pos_is_inside_auto_pair(env, &eb)) {
                    // Enter inside `{}`, `()`, or `[]` opens an indented block instead of
                    // submitting.
                    edit_insert_auto_indented_linefeed(env, &eb);
                } else {
                    // otherwise done
                    if (edit_expand_abbreviation_if_needed(env, &eb, false)) {
                        edit_refresh(env, &eb);
                    }
                    request_submit = true;
                }
            } else if (c == KEY_CTRL_D) {
                if (eb.pos == 0 && editor_pos_is_at_end(&eb)) {
                    ctrl_d_pressed = true;
                    break;  // ctrl+D on empty quits with CTRL+D token
                }
                edit_delete_char(env, &eb);  // otherwise it is like delete
            } else if (c == KEY_CTRL_C || c == KEY_EVENT_STOP || c == KEY_EVENT_INTERRUPT) {
                // Clear history preview when cancelling
                edit_clear_history_preview(&eb);
                if (c == KEY_EVENT_STOP) {
                    stop_event_received = true;
                }
                ctrl_c_pressed = true;
                break;  // ctrl+C or STOP event quits with CTRL+C token
            } else if (c == KEY_ESC) {
                // Clear history preview on ESC
                edit_clear_history_preview(&eb);
                if (eb.pos == 0 && editor_pos_is_at_end(&eb)) {
                    // Keep the prompt in place when ESC is pressed on an empty buffer.
                    continue;
                }
                edit_delete_all(env, &eb);  // otherwise delete the current input
                // edit_delete_line(env,&eb);  // otherwise delete the current line
            } else if (c == KEY_BELL /* ^G */) {
                edit_delete_all(env, &eb);
                break;  // ctrl+G cancels (and returns empty input)
            }

            // Editing Operations
            else {
                switch (c) {
                        // events
                    case KEY_EVENT_AUTOTAB:
                        edit_generate_completions(env, &eb, true);
                        break;
                    case IC_KEY_PASTE_START:  // bracketed paste start marker
                        eb.refresh_suppressed = true;
                        eb.refresh_pending = false;
                        eb.paste_known_prefix = 0;
                        break;
                    case IC_KEY_PASTE_END:  // bracketed paste end marker
                        eb.refresh_suppressed = false;
                        eb.paste_known_prefix = 0;
                        if (eb.refresh_pending) {
                            eb.refresh_pending = false;
                            if (env->completion_auto_menu) {
                                edit_refresh_hint(env, &eb);
                            } else {
                                edit_refresh(env, &eb);
                            }
                        }
                        break;

                    // completion, history, help, undo
                    case KEY_TAB:
                    case WITH_ALT('?'):
                        edit_generate_completions(env, &eb, false);
                        break;
                    case KEY_CTRL_R:
                    case KEY_CTRL_S:
                        edit_history_search_with_current_line(env, &eb);
                        break;
                    case WITH_ALT('p'):
                    case WITH_ALT('P'):
                        edit_command_palette(env, &eb);
                        break;
                    case KEY_CTRL_P:
                        edit_history_prev(env, &eb);
                        break;
                    case KEY_CTRL_N:
                    case WITH_SHIFT(KEY_DOWN):
                        edit_history_next(env, &eb);
                        break;
                    case KEY_CTRL_L:
                        edit_clear_screen(env, &eb);
                        break;
                    case KEY_CTRL_Z:
                    case WITH_CTRL('_'):
                        edit_undo_restore(env, &eb);
                        break;
                    case KEY_CTRL_Y:
                        edit_redo_restore(env, &eb);
                        break;
                    case KEY_F1:
                        edit_show_help(env, &eb);
                        break;

                    // navigation
                    case KEY_LEFT:
                    case KEY_CTRL_B:
                        edit_cursor_left(env, &eb);
                        break;
                    case KEY_RIGHT:
                    case KEY_CTRL_F:
                        if (!env->completion_auto_menu && eb.pos == sbuf_len(eb.input) &&
                            edit_pos_is_at_row_end(env, &eb)) {
                            edit_generate_completions(env, &eb, false);
                        } else {
                            edit_cursor_right(env, &eb);
                        }
                        break;
                    case KEY_UP:
                        edit_cursor_row_up(env, &eb);
                        break;
                    case WITH_SHIFT(KEY_UP):
                        edit_history_prev_with_spell(env, &eb);
                        break;
                    case KEY_DOWN:
                        edit_cursor_row_down(env, &eb);
                        break;
                    case KEY_HOME:
                        edit_cursor_line_start(env, &eb);
                        break;
                    case KEY_CTRL_A:
                        edit_cursor_ctrl_a(env, &eb);
                        break;
                    case KEY_END:
                        edit_cursor_line_end(env, &eb);
                        break;
                    case KEY_CTRL_E:
                        edit_cursor_ctrl_e(env, &eb);
                        break;
                    case KEY_CTRL_LEFT:
                    case WITH_SHIFT(KEY_LEFT):
                    case WITH_ALT('b'):
                        edit_cursor_prev_word(env, &eb);
                        break;
                    case KEY_CTRL_RIGHT:
                    case WITH_SHIFT(KEY_RIGHT):
                    case WITH_ALT('f'):
                        if (!env->completion_auto_menu && eb.pos == sbuf_len(eb.input) &&
                            edit_pos_is_at_row_end(env, &eb)) {
                            edit_generate_completions(env, &eb, false);
                        } else {
                            edit_cursor_next_word(env, &eb);
                        }
                        break;
                    case KEY_CTRL_HOME:
                    case WITH_SHIFT(KEY_HOME):
                    case KEY_PAGEUP:
                    case WITH_ALT('<'):
                        edit_cursor_to_start(env, &eb);
                        break;
                    case KEY_CTRL_END:
                    case WITH_SHIFT(KEY_END):
                    case KEY_PAGEDOWN:
                    case WITH_ALT('>'):
                        edit_cursor_to_end(env, &eb);
                        break;
                    case WITH_ALT('m'):
                        edit_cursor_match_brace(env, &eb);
                        break;

                    // deletion
                    case KEY_BACKSP:
                        edit_backspace(env, &eb);
                        break;
                    case KEY_DEL:
                        edit_delete_char(env, &eb);
                        break;
                    case WITH_ALT('d'):
                        edit_delete_to_end_of_word(env, &eb);
                        break;
                    case KEY_CTRL_W:
                        edit_delete_to_start_of_ws_word(env, &eb);
                        break;
                    case WITH_ALT(KEY_DEL):
                    case WITH_ALT(KEY_BACKSP):
                        edit_delete_to_start_of_word(env, &eb);
                        break;
                    case KEY_CTRL_U:
                        edit_delete_to_start_of_line(env, &eb);
                        break;
                    case KEY_CTRL_K:
                        edit_delete_to_end_of_line(env, &eb);
                        break;
                    case KEY_CTRL_T:
                        edit_swap_char(env, &eb);
                        break;
                    case WITH_ALT('.'):
                    case WITH_ALT('_'):
                        edit_yank_last_arg(env, &eb);
                        break;

                    // Editing
                    case KEY_SHIFT_TAB:
                    case KEY_LINEFEED:  // '\n' (ctrl+J, shift+enter)
                        if (!env->singleline_only) {
                            edit_insert_char(env, &eb, '\n');
                        }
                        break;
                    default: {
                        char chr;
                        unicode_t uchr;
                        if (code_is_ascii_char(c, &chr)) {
                            edit_insert_char(env, &eb, chr);
                        } else if (code_is_unicode(c, &uchr)) {
                            edit_insert_unicode(env, &eb, uchr);
                        } else {
                            // Try the unhandled key callback before ignoring
                            // bool handled = false;
                            // if (env->unhandled_key_handler != NULL) {
                            //     handled = env->unhandled_key_handler(c, env->unhandled_key_arg);
                            // }
                            // if (!handled) {
                            //     debug_msg("edit: ignore code: 0x%04x\n", c);
                            // }
                            // debug_msg("edit: ignore code: 0x%04x\n", c);
                        }
                        break;
                    }
                }
            }

            if (request_submit || eb.request_submit) {
                if (!edit_prepare_submission(env, &eb)) {
                    continue;
                }
                c = KEY_ENTER;
                break;
            }
        }
    } else {
        if (!edit_should_submit_current_buffer(env, &eb) && !env->singleline_only) {
            initial_requests_submit = false;
            edit_insert_auto_indented_linefeed(env, &eb);
            goto edit_loop_entry;
        }
        (void)edit_expand_abbreviation_if_needed(env, &eb, false);
        c = KEY_ENTER;
    }

    // goto end

    edit_scrollbar_release(env, &eb, &eb.input_scrollbar);
    eb.input_scrollbar_suppressed = true;
    edit_process_readline_event(env);
    edit_flush_notifications(env, &eb);

    if (!idle_timeout_received) {
        eb.pos = sbuf_len(eb.input);
    }

    // Final chance to expand pending abbreviations (e.g., buffered typeahead ending in space)
    if (!idle_timeout_received && !ctrl_c_pressed && !ctrl_d_pressed && c != KEY_EVENT_STOP) {
        (void)edit_expand_abbreviation_if_needed(env, &eb, false);
    }

    eb.mouse_terminal_selection_suspended = false;
    sbuf_clear(eb.status);
    sbuf_clear(eb.status_shortcuts);
    sbuf_clear(eb.mouse_status);

    if (line_numbers_enabled(env)) {
        eb.force_linear_line_numbers = true;
    }

    if (idle_timeout_received) {
        edit_clear_with_prompt_prefix(env, &eb, eb.prompt_prefix_lines);
        term_flush(env->term);
    } else {
        const bool full_input = (c == KEY_ENTER && env->multiline_expand_on_submit);
        if (full_input) {
            sbuf_clear(eb.extra);
            sbuf_clear(eb.hint);
            sbuf_clear(eb.hint_help);
        }
        // refresh once more but without brace matching
        bool bm = env->no_bracematch;
        env->no_bracematch = true;
        edit_refresh_impl(env, &eb, full_input);
        env->no_bracematch = bm;
        if (!full_input) {
            edit_flush_notifications(env, &eb);
        }
    }

    // save result
    char* res;
    if (idle_timeout_received) {
        res = sbuf_strdup(eb.input);
    } else if (ctrl_d_pressed) {
        res = mem_strdup(env->mem, IC_READLINE_TOKEN_CTRL_D);
    } else if (ctrl_c_pressed) {
        res = mem_strdup(env->mem, IC_READLINE_TOKEN_CTRL_C);
    } else if ((c == KEY_CTRL_D && sbuf_len(eb.input) == 0) || c == KEY_CTRL_C ||
               c == KEY_EVENT_STOP) {
        res = NULL;
    } else if (!tty_is_utf8(env->tty)) {
        res = sbuf_strdup_from_utf8(eb.input);
    } else {
        res = sbuf_strdup(eb.input);
    }

    env->last_readline_cursor_pos = to_size_t(eb.pos);
    if (idle_timeout_received) {
        env->last_readline_disposition = IC_READLINE_DISPOSITION_IDLE;
    } else if (ctrl_d_pressed || (c == KEY_CTRL_D && sbuf_len(eb.input) == 0)) {
        env->last_readline_disposition = IC_READLINE_DISPOSITION_EOF;
    } else if (ctrl_c_pressed || c == KEY_CTRL_C) {
        env->last_readline_disposition = (stop_event_received ? IC_READLINE_DISPOSITION_STOP
                                                              : IC_READLINE_DISPOSITION_INTERRUPT);
    } else if (c == KEY_EVENT_STOP) {
        env->last_readline_disposition = IC_READLINE_DISPOSITION_STOP;
    } else if (res == NULL) {
        env->last_readline_disposition = IC_READLINE_DISPOSITION_ERROR;
    } else {
        env->last_readline_disposition = IC_READLINE_DISPOSITION_SUBMIT;
    }

    // Discard the private draft. Hosts can record the submitted command after
    // execution; standalone isocline callers retain automatic history recording.
    history_end_edit(env->history, env->last_readline_disposition == IC_READLINE_DISPOSITION_SUBMIT
                                       ? sbuf_string(eb.input)
                                       : NULL);

    edit_reset_mouse_reporting_session(env, &eb, false);

    // Clear the current editor pointer
    env->current_editor = NULL;

    edit_release_editor(env, &eb);
    return res;
}

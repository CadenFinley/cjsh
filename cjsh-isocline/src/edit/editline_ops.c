/*
  editline_ops.c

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

/* Cursor movement, deletion, insertion, auto-pairs, and abbreviations.
   This file is included in editline.c. */

static void edit_undo_restore(ic_env_t* env, editor_t* eb) {
    editor_undo_restore(eb, true);
    if (env->completion_auto_menu) {
        edit_refresh_hint(env, eb);
    } else {
        edit_refresh(env, eb);
    }
}

static void edit_redo_restore(ic_env_t* env, editor_t* eb) {
    editor_redo_restore(eb);
    if (env->completion_auto_menu) {
        edit_refresh_hint(env, eb);
    } else {
        edit_refresh(env, eb);
    }
}

static void edit_cursor_left(ic_env_t* env, editor_t* eb) {
    ssize_t cwidth = 1;
    ssize_t prev = sbuf_prev(eb->input, eb->pos, &cwidth);
    if (prev < 0) {
        return;
    }
    rowcol_t rc;
    (void)edit_get_rowcol(env, eb, &rc);
    eb->pos = prev;
    edit_refresh_hint(env, eb);
}

static void edit_cursor_right(ic_env_t* env, editor_t* eb) {
    ssize_t cwidth = 1;
    ssize_t next = sbuf_next(eb->input, eb->pos, &cwidth);
    if (next < 0) {
        return;
    }
    rowcol_t rc;
    (void)edit_get_rowcol(env, eb, &rc);
    eb->pos = next;
    edit_refresh_hint(env, eb);
}

static void edit_cursor_line_end(ic_env_t* env, editor_t* eb) {
    ssize_t end = sbuf_find_line_end(eb->input, eb->pos);
    if (end < 0) {
        return;
    }
    eb->pos = end;
    edit_refresh_hint(env, eb);
}

static void edit_cursor_ctrl_e(ic_env_t* env, editor_t* eb) {
    edit_cursor_line_end(env, eb);
}

static void edit_cursor_ctrl_a(ic_env_t* env, editor_t* eb) {
    edit_cursor_line_start(env, eb);
}

static void edit_cursor_line_start(ic_env_t* env, editor_t* eb) {
    ssize_t start = sbuf_find_line_start(eb->input, eb->pos);
    if (start < 0) {
        return;
    }
    eb->pos = start;
    edit_refresh_hint(env, eb);
}

static void edit_cursor_next_word(ic_env_t* env, editor_t* eb) {
    ssize_t end = sbuf_find_word_end(eb->input, eb->pos);
    if (end < 0) {
        return;
    }
    eb->pos = end;
    edit_refresh_hint(env, eb);
}

static void edit_cursor_prev_word(ic_env_t* env, editor_t* eb) {
    ssize_t start = sbuf_find_word_start(eb->input, eb->pos);
    if (start < 0) {
        return;
    }
    eb->pos = start;
    edit_refresh_hint(env, eb);
}

static void edit_cursor_to_start(ic_env_t* env, editor_t* eb) {
    eb->pos = 0;
    edit_refresh_hint(env, eb);
}

static void edit_cursor_to_end(ic_env_t* env, editor_t* eb) {
    eb->pos = sbuf_len(eb->input);
    edit_refresh_hint(env, eb);
}

static void edit_cursor_row_up(ic_env_t* env, editor_t* eb) {
    rowcol_t rc;
    (void)edit_get_rowcol(env, eb, &rc);
    // Recalled entries end here so repeated Up presses can skip multiline content.
    if (editor_pos_is_at_end(eb) || rc.row == 0) {
        edit_history_prev(env, eb);
    } else {
        edit_set_pos_at_rowcol(env, eb, rc.row - 1, rc.col);
    }
}

static void edit_history_prev_with_spell(ic_env_t* env, editor_t* eb) {
    ssize_t previous_history_idx = eb->history_idx;
    char* previous_input = mem_strdup(env->mem, sbuf_string(eb->input));
    edit_history_prev(env, eb);

    bool history_changed = (eb->history_idx != previous_history_idx);
    if (!history_changed && previous_input != NULL) {
        const char* current_input = sbuf_string(eb->input);
        history_changed = (current_input == NULL || strcmp(previous_input, current_input) != 0);
    }
    if (previous_input != NULL) {
        mem_free(env->mem, previous_input);
    }
    if (!history_changed || !env->spell_correct) {
        return;
    }

    eb->pos = sbuf_len(eb->input);
    const char* input = sbuf_string(eb->input);
    if (input == NULL || eb->pos <= 0) {
        completions_clear(env->completions);
        return;
    }

    ssize_t prev = str_prev_ofs(input, eb->pos, NULL);
    if (prev <= 0 || ic_char_is_separator(input + eb->pos - prev, (long)prev)) {
        completions_clear(env->completions);
        return;
    }

    ssize_t word_start = edit_find_word_start(input, eb->pos);
    if (word_start < 0 || word_start >= eb->pos) {
        completions_clear(env->completions);
        return;
    }

    ssize_t word_len = eb->pos - word_start;
    char* original_word = mem_strndup(env->mem, input + word_start, word_len);
    if (original_word == NULL) {
        completions_clear(env->completions);
        return;
    }

    ssize_t count = completions_generate(env, env->completions, sbuf_string(eb->input), eb->pos,
                                         IC_MAX_COMPLETIONS_TO_TRY);
    if (count <= 0) {
        completions_clear(env->completions);
        mem_free(env->mem, original_word);
        return;
    }

    if (completions_all_sources_equal(env->completions, "spell")) {
        (void)edit_complete(env, eb, 0);
        mem_free(env->mem, original_word);
        completions_clear(env->completions);
        return;
    }

    const ssize_t best_spell_idx = edit_best_spell_candidate(env, original_word, count, "spell");
    if (best_spell_idx >= 0) {
        (void)edit_complete(env, eb, best_spell_idx);
    }

    mem_free(env->mem, original_word);
    completions_clear(env->completions);
}

static void edit_cursor_row_down(ic_env_t* env, editor_t* eb) {
    rowcol_t rc;
    ssize_t rows = edit_get_rowcol(env, eb, &rc);
    if (editor_pos_is_at_end(eb) || rc.row + 1 >= rows) {
        edit_history_next(env, eb);
    } else {
        edit_set_pos_at_rowcol(env, eb, rc.row + 1, rc.col);
    }
}

static void edit_cursor_match_brace(ic_env_t* env, editor_t* eb) {
    ssize_t match =
        find_matching_brace(sbuf_string(eb->input), eb->pos, ic_env_get_match_braces(env), NULL);
    if (match < 0) {
        return;
    }
    eb->pos = match;
    edit_refresh_hint(env, eb);
}

static void edit_backspace(ic_env_t* env, editor_t* eb) {
    if (eb->pos <= 0) {
        return;
    }
    editor_start_modify(eb);
    eb->pos = sbuf_delete_char_before(eb->input, eb->pos);
    edit_refresh_hint(env, eb);
}

static void edit_delete_char(ic_env_t* env, editor_t* eb) {
    if (eb->pos >= sbuf_len(eb->input)) {
        return;
    }
    editor_start_modify(eb);
    sbuf_delete_char_at(eb->input, eb->pos);
    edit_refresh_hint(env, eb);
}

static void edit_delete_all(ic_env_t* env, editor_t* eb) {
    if (sbuf_len(eb->input) <= 0) {
        return;
    }
    editor_start_modify(eb);
    sbuf_clear(eb->input);
    eb->pos = 0;
    edit_refresh(env, eb);
}

static bool edit_get_line_bounds(editor_t* eb, ssize_t* start, ssize_t* end) {
    if (eb == NULL || start == NULL || end == NULL) {
        return false;
    }
    *start = sbuf_find_line_start(eb->input, eb->pos);
    if (*start < 0) {
        return false;
    }
    *end = sbuf_find_line_end(eb->input, eb->pos);
    if (*end < 0) {
        return false;
    }
    return true;
}

typedef ssize_t (*edit_boundary_finder_t)(stringbuf_t*, ssize_t);

static void edit_delete_to_boundary(ic_env_t* env, editor_t* eb, edit_boundary_finder_t finder,
                                    bool delete_to_start) {
    if (finder == NULL) {
        return;
    }
    ssize_t boundary = finder(eb->input, eb->pos);
    if (boundary < 0) {
        return;
    }
    editor_start_modify(eb);
    if (delete_to_start) {
        sbuf_delete_from_to(eb->input, boundary, eb->pos);
        eb->pos = boundary;
    } else {
        sbuf_delete_from_to(eb->input, eb->pos, boundary);
    }
    edit_refresh(env, eb);
}

static void edit_delete_to_end_of_line(ic_env_t* env, editor_t* eb) {
    ssize_t start = 0;
    ssize_t end = 0;
    if (!edit_get_line_bounds(eb, &start, &end)) {
        return;
    }
    editor_start_modify(eb);
    // if on an empty line, remove it completely
    if (start == end && sbuf_char_at(eb->input, end) == '\n') {
        end++;
    } else if (start == end && sbuf_char_at(eb->input, start - 1) == '\n') {
        eb->pos--;
    }
    sbuf_delete_from_to(eb->input, eb->pos, end);
    edit_refresh(env, eb);
}

static void edit_delete_to_start_of_line(ic_env_t* env, editor_t* eb) {
    ssize_t start = 0;
    ssize_t end = 0;
    if (!edit_get_line_bounds(eb, &start, &end)) {
        return;
    }
    editor_start_modify(eb);
    // delete start newline if it was an empty line
    bool goright = false;
    if (start > 0 && sbuf_char_at(eb->input, start - 1) == '\n' && start == end) {
        // if it is an empty line remove it
        start--;
        // afterwards, move to start of next line if it exists (so the cursor
        // stays on the same row)
        goright = true;
    }
    sbuf_delete_from_to(eb->input, start, eb->pos);
    eb->pos = start;
    if (goright) {
        edit_cursor_right(env, eb);
    }
    edit_refresh(env, eb);
}

static void edit_delete_to_start_of_word(ic_env_t* env, editor_t* eb) {
    edit_delete_to_boundary(env, eb, sbuf_find_word_start, true);
}

static void edit_delete_to_end_of_word(ic_env_t* env, editor_t* eb) {
    edit_delete_to_boundary(env, eb, sbuf_find_word_end, false);
}

static void edit_delete_to_start_of_ws_word(ic_env_t* env, editor_t* eb) {
    edit_delete_to_boundary(env, eb, sbuf_find_ws_word_start, true);
}

static void edit_swap_char(ic_env_t* env, editor_t* eb) {
    if (eb->pos <= 0 || eb->pos == sbuf_len(eb->input)) {
        return;
    }
    editor_start_modify(eb);
    eb->pos = sbuf_swap_char(eb->input, eb->pos);
    edit_refresh(env, eb);
}

static void edit_multiline_eol(ic_env_t* env, editor_t* eb) {
    if (eb->pos <= 0) {
        return;
    }
    if (sbuf_string(eb->input)[eb->pos - 1] != env->multiline_eol) {
        return;
    }
    editor_start_modify(eb);
    if (env->retain_multiline_continuation) {
        ssize_t nextpos = sbuf_insert_at(eb->input, "\n", eb->pos);
        if (nextpos >= 0) {
            eb->pos = nextpos;
        }
        edit_refresh(env, eb);
        return;
    }
    // replace line continuation with a real newline
    sbuf_delete_at(eb->input, eb->pos - 1, 1);
    (void)sbuf_insert_at(eb->input, "\n", eb->pos - 1);
    edit_refresh(env, eb);
}

static void edit_insert_unicode(ic_env_t* env, editor_t* eb, unicode_t u) {
    editor_start_modify(eb);
    ssize_t nextpos = sbuf_insert_unicode_at(eb->input, u, eb->pos);
    if (nextpos >= 0) {
        eb->pos = nextpos;
    }
    edit_refresh_hint(env, eb);
}

// The continuation callback determines whether a buffer is incomplete.  The
// editor can then give its newly created line a useful shell-style indent
// without needing to understand the caller's full grammar.
static bool edit_line_opens_indented_block(const char* input, ssize_t line_start,
                                           ssize_t line_end) {
    while (line_end > line_start && (input[line_end - 1] == ' ' || input[line_end - 1] == '\t')) {
        --line_end;
    }
    if (line_end <= line_start) {
        return false;
    }

    const char last = input[line_end - 1];
    if (last == '{' || last == '(' || last == '[') {
        return true;
    }

    ssize_t word_start = line_end;
    while (word_start > line_start && isalpha((unsigned char)input[word_start - 1])) {
        --word_start;
    }
    const ssize_t word_len = line_end - word_start;
    return (word_len == 2 && strncmp(input + word_start, "do", 2) == 0) ||
           (word_len == 4 && strncmp(input + word_start, "then", 4) == 0) ||
           (word_len == 2 && strncmp(input + word_start, "in", 2) == 0);
}

// Is the cursor between an auto-inserted pair such as `{}`? Quote pairs are excluded.
static bool edit_pos_is_inside_auto_pair(ic_env_t* env, editor_t* eb) {
    if (env->no_autobrace || eb->pos <= 0 || editor_pos_is_at_end(eb)) {
        return false;
    }
    const char open = sbuf_char_at(eb->input, eb->pos - 1);
    const char close = sbuf_char_at(eb->input, eb->pos);
    for (const char* b = ic_env_get_auto_braces(env); b[0] != 0 && b[1] != 0; b += 2) {
        if (b[0] != b[1] && b[0] == open && b[1] == close) {
            return true;
        }
    }
    return false;
}

static void edit_insert_auto_indented_linefeed(ic_env_t* env, editor_t* eb) {
    assert(env != NULL && eb != NULL);

    const bool split_pair = edit_pos_is_inside_auto_pair(env, eb);
    const ssize_t line_end = eb->pos;
    const char* input = sbuf_string(eb->input);
    ssize_t line_start = line_end;
    while (line_start > 0 && input[line_start - 1] != '\n') {
        --line_start;
    }
    ssize_t inherited_indent = line_start;
    while (inherited_indent < line_end &&
           (input[inherited_indent] == ' ' || input[inherited_indent] == '\t')) {
        ++inherited_indent;
    }
    inherited_indent -= line_start;
    const bool add_indent_level =
        !env->no_multiline_indent && edit_line_opens_indented_block(input, line_start, line_end);

    editor_start_modify(eb);
    ssize_t nextpos = sbuf_insert_char_at(eb->input, '\n', eb->pos);
    if (nextpos < 0) {
        return;
    }
    eb->pos = nextpos;

    if (!env->no_multiline_indent) {
        for (ssize_t i = 0; i < inherited_indent; ++i) {
            const char whitespace = sbuf_char_at(eb->input, line_start + i);
            nextpos = sbuf_insert_char_at(eb->input, whitespace, eb->pos);
            if (nextpos < 0) {
                break;
            }
            eb->pos = nextpos;
        }
        if (add_indent_level) {
            nextpos = sbuf_insert_at(eb->input, "  ", eb->pos);
            if (nextpos >= 0) {
                eb->pos = nextpos;
            }
        }
    }
    if (split_pair) {
        // Move the closer to its own line at the opener's indent, as code editors do.
        ssize_t at = sbuf_insert_char_at(eb->input, '\n', eb->pos);
        for (ssize_t i = 0; at >= 0 && !env->no_multiline_indent && i < inherited_indent; ++i) {
            at = sbuf_insert_char_at(eb->input, sbuf_char_at(eb->input, line_start + i), at);
        }
    }
    edit_refresh(env, eb);
}

static bool edit_is_word_char(char ch) {
    return (ch != 0 && (isalnum((unsigned char)ch) || ch == '_'));
}

static bool edit_is_escaped_at(stringbuf_t* input, ssize_t index) {
    if (input == NULL || index <= 0) {
        return false;
    }
    ssize_t backslash_count = 0;
    for (ssize_t i = index - 1; i >= 0; --i) {
        if (sbuf_char_at(input, i) != '\\') {
            break;
        }
        backslash_count++;
    }
    return (backslash_count % 2) == 1;
}

static void edit_auto_brace(ic_env_t* env, editor_t* eb, char c) {
    if (env->no_autobrace) {
        return;
    }
    const char* braces = ic_env_get_auto_braces(env);
    for (const char* b = braces; *b != 0; b += 2) {
        const char open = b[0];
        const char close = b[1];
        const bool symmetric = (open == close);
        if (open == c) {
            if (symmetric) {
                const ssize_t inserted_index = eb->pos - 1;
                const bool escaped = edit_is_escaped_at(eb->input, inserted_index);
                const char next = sbuf_char_at(eb->input, eb->pos);
                if (!escaped && next == close) {
                    // move over existing auto-inserted closing quote
                    sbuf_delete_char_at(eb->input, eb->pos);
                    return;
                }
                if (escaped) {
                    return;
                }
                if (open == '\'' &&
                    edit_is_word_char(sbuf_char_at(eb->input, inserted_index - 1))) {
                    return;
                }
                (void)sbuf_insert_char_at(eb->input, close, eb->pos);
                return;
            }
            (void)sbuf_insert_char_at(eb->input, close, eb->pos);
            bool balanced = false;
            (void)find_matching_brace(sbuf_string(eb->input), eb->pos, braces, &balanced);
            if (!balanced) {
                // don't insert if it leads to an unbalanced expression.
                sbuf_delete_char_at(eb->input, eb->pos);
            }
            return;
        } else if (!symmetric && close == c) {
            // close brace, check if we don't overwrite to the right
            if (sbuf_char_at(eb->input, eb->pos) == c) {
                sbuf_delete_char_at(eb->input, eb->pos);
            }
            return;
        }
    }
}

static void editor_auto_indent(editor_t* eb, const char* pre, const char* post) {
    assert(eb->pos > 0 && sbuf_char_at(eb->input, eb->pos - 1) == '\n');
    ssize_t prelen = ic_strlen(pre);
    if (prelen > 0) {
        if (eb->pos - 1 < prelen) {
            return;
        }
        if (!ic_starts_with(sbuf_string(eb->input) + eb->pos - 1 - prelen, pre)) {
            return;
        }
        if (!ic_starts_with(sbuf_string(eb->input) + eb->pos, post)) {
            return;
        }
        eb->pos = sbuf_insert_at(eb->input, "  ", eb->pos);
        (void)sbuf_insert_char_at(eb->input, '\n', eb->pos);
    }
}

static bool edit_expand_abbreviation_for_range(ic_env_t* env, editor_t* eb, const char* buffer,
                                               ssize_t word_start, ssize_t word_end,
                                               ssize_t cursor_delta, bool modification_started) {
    ssize_t word_len = word_end - word_start;
    if (word_len <= 0) {
        return false;
    }

    for (ssize_t i = 0; i < env->abbreviation_count; ++i) {
        ic_abbreviation_entry_t* entry = &env->abbreviations[i];
        if (entry->trigger_len == word_len &&
            strncmp(entry->trigger, buffer + word_start, (size_t)word_len) == 0) {
            if (!modification_started) {
                editor_start_modify(eb);
            }
            sbuf_delete_at(eb->input, word_start, word_len);
            if (cursor_delta < 0) {
                cursor_delta = 0;
            }
            eb->pos = word_start + cursor_delta;
            ssize_t new_pos = sbuf_insert_at(eb->input, entry->expansion, word_start);
            ssize_t expansion_len = new_pos - word_start;
            eb->pos += expansion_len;
            return true;
        }
    }

    return false;
}

static bool edit_try_expand_abbreviation(ic_env_t* env, editor_t* eb, bool boundary_char_present,
                                         bool modification_started) {
    if (env == NULL || eb == NULL) {
        return false;
    }
    if (env->abbreviation_count <= 0 || env->abbreviations == NULL) {
        return false;
    }

    const char* buffer = sbuf_string(eb->input);
    if (buffer == NULL) {
        return false;
    }

    ssize_t boundary_offset = (boundary_char_present ? 1 : 0);
    if (boundary_char_present && eb->pos <= boundary_offset) {
        return false;
    }

    if (eb->pos > boundary_offset) {
        if (boundary_char_present) {
            ssize_t boundary_index = eb->pos - 1;
            if (boundary_index < 0) {
                return false;
            }
            if (!ic_char_is_white(buffer + boundary_index, 1)) {
                return false;
            }
        }

        ssize_t word_end = eb->pos - boundary_offset;
        if (word_end > 0 && !ic_char_is_white(buffer + word_end - 1, 1)) {
            ssize_t word_start = sbuf_find_ws_word_start(eb->input, word_end);
            if (word_start < 0) {
                word_start = 0;
            }

            if (word_start == 0 || ic_char_is_white(buffer + word_start - 1, 1)) {
                ssize_t cursor_delta = eb->pos - word_end;
                if (edit_expand_abbreviation_for_range(env, eb, buffer, word_start, word_end,
                                                       cursor_delta, modification_started)) {
                    return true;
                }
            } else if (boundary_char_present) {
                return false;
            }
        } else if (boundary_char_present) {
            return false;
        }
    }

    if (!boundary_char_present) {
        ssize_t len = sbuf_len(eb->input);
        if ((eb->pos < len && !ic_char_is_white(buffer + eb->pos, 1)) &&
            (eb->pos == 0 || ic_char_is_white(buffer + eb->pos - 1, 1))) {
            ssize_t word_end = sbuf_find_ws_word_end(eb->input, eb->pos);
            if ((word_end > eb->pos) &&
                edit_expand_abbreviation_for_range(env, eb, buffer, eb->pos, word_end, 0,
                                                   modification_started)) {
                return true;
            }
        }
    }

    return false;
}

static bool edit_expand_abbreviation_if_needed(ic_env_t* env, editor_t* eb,
                                               bool modification_started) {
    if (env == NULL || eb == NULL || eb->input == NULL) {
        return false;
    }
    if (eb->pos <= 0) {
        return false;
    }

    const char* buffer = sbuf_string(eb->input);
    if (buffer == NULL) {
        return false;
    }

    if (ic_char_is_white(buffer + eb->pos - 1, 1) &&
        edit_try_expand_abbreviation(env, eb, true, modification_started)) {
        return true;
    }

    return edit_try_expand_abbreviation(env, eb, false, modification_started);
}

static void edit_insert_char(ic_env_t* env, editor_t* eb, char c) {
    editor_start_modify(eb);
    ssize_t nextpos = sbuf_insert_char_at(eb->input, c, eb->pos);
    if (nextpos >= 0) {
        eb->pos = nextpos;
    }
    if (c == ' ' || c == '\n' || c == '\r') {
        (void)edit_try_expand_abbreviation(env, eb, true, true);
    }
    edit_auto_brace(env, eb, c);
    if (c == '\n') {
        editor_auto_indent(eb, "{", "}");  // todo: custom auto indent tokens?
    }
    edit_refresh_hint(env, eb);
}

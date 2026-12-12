/*
  editline_prompt.c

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

/* Prompt, line number, and extra block rendering.
   This file is included in editline.c. */

// Helper function to extract the last line from a multi-line prompt
static char* extract_last_prompt_line(alloc_t* mem, const char* prompt_text) {
    if (prompt_text == NULL) {
        return mem_strdup(mem, "");
    }

    // Find the last newline in the prompt
    const char* last_newline = strrchr(prompt_text, '\n');
    if (last_newline == NULL) {
        // No newlines, return the whole prompt
        return mem_strdup(mem, prompt_text);
    }

    // Return everything after the last newline
    return mem_strdup(mem, last_newline + 1);
}

// Helper function to print all but the last line of a multi-line prompt
static ssize_t print_prompt_prefix_lines(ic_env_t* env, editor_t* eb, const char* prompt_text) {
    if (env == NULL || eb == NULL) {
        return 0;
    }

    if (eb->prompt_prefix_text != NULL) {
        mem_free(env->mem, eb->prompt_prefix_text);
        eb->prompt_prefix_text = NULL;
    }

    if (prompt_text == NULL) {
        return 0;
    }

    const char* last_newline = strrchr(prompt_text, '\n');
    if (last_newline == NULL) {
        // No newlines, nothing to print
        return 0;
    }

    ssize_t prefix_length = to_ssize_t(last_newline - prompt_text + 1);  // +1 to include newline
    if (prefix_length <= 0) {
        return 0;
    }

    char* prefix = mem_strndup(env->mem, prompt_text, prefix_length);
    if (prefix == NULL) {
        return 0;
    }

    eb->prompt_prefix_text = prefix;

    // Print the prefix lines directly to the terminal
    ic_term_mark_prompt_start(env, false);
    bbcode_print(env->bbcode, prefix);
    ic_term_mark_input_start(env);

    // Count how many lines we emitted (number of newline characters)
    ssize_t lines = 0;
    for (ssize_t i = 0; i < prefix_length; ++i) {
        if (prefix[i] == '\n') {
            lines++;
        }
    }

    return lines;
}

static void redraw_prompt_prefix_lines(ic_env_t* env, editor_t* eb) {
    if (env == NULL || eb == NULL) {
        return;
    }
    if (eb->prompt_prefix_text == NULL || eb->prompt_prefix_lines <= 0) {
        return;
    }
    term_start_of_line(env->term);
    ic_term_mark_prompt_start(env, false);
    bbcode_print(env->bbcode, eb->prompt_prefix_text);
    ic_term_mark_input_start(env);
}

static void format_line_number_prompt(char* buffer, size_t buffer_size, ssize_t row,
                                      ssize_t cursor_row, bool relative) {
    if (buffer == NULL || buffer_size == 0) {
        return;
    }
    if (relative) {
        if (cursor_row < 0) {
            (void)snprintf(buffer, buffer_size, "%zd| ", row + 1);
            return;
        }
        ssize_t diff = (row >= cursor_row ? row - cursor_row : cursor_row - row);
        if (diff == 0) {
            // current line number
            (void)snprintf(buffer, buffer_size, "%zd| ", row + 1);
        } else {
            (void)snprintf(buffer, buffer_size, "%zd| ", diff);
        }
    } else {
        (void)snprintf(buffer, buffer_size, "%zd| ", row + 1);
    }
}

static void edit_write_prompt(ic_env_t* env, editor_t* eb, ssize_t row, bool in_extra,
                              ssize_t cursor_row, ssize_t logical_line, ssize_t cursor_logical_line,
                              bool is_continuation_row) {
    if (in_extra) {
        return;
    }
    ic_term_mark_prompt_start(env, row > 0 || is_continuation_row);
    const bool line_numbers_active = line_numbers_enabled(env);
    const bool row_uses_prompt_text = (row == 0 && !eb->replace_prompt_line_with_number);
    const bool row_uses_line_numbers =
        (!in_extra && line_numbers_active && (row > 0 || eb->replace_prompt_line_with_number));

    bbcode_style_open(env->bbcode, "ic-prompt");
    if (row_uses_prompt_text) {
        // regular prompt text
        bbcode_print(env->bbcode, eb->prompt_text);
    } else if (row_uses_line_numbers) {
        // show line numbers for multiline input (row 0 or continuation rows)
        bbcode_style_close(env->bbcode, NULL);

        ssize_t textw = bbcode_column_width(env->bbcode, eb->prompt_text);
        ssize_t markerw = bbcode_column_width(env->bbcode, env->prompt_marker);
        ssize_t promptw = markerw + textw;
        ssize_t indent_target = compute_continuation_indent_target(env, eb, promptw);
        ssize_t desired_width =
            (eb->line_number_column_width > indent_target ? eb->line_number_column_width
                                                          : indent_target);

        if (!is_continuation_row) {
            const bool highlight_line = (cursor_row >= 0 && env->highlight_current_line_number &&
                                         logical_line == cursor_logical_line);
            const char* style = (highlight_line ? "ic-linenumber-current" : "ic-linenumbers");

            bbcode_style_open(env->bbcode, style);

            char line_number_str[16];
            format_line_number_prompt(line_number_str, sizeof(line_number_str), logical_line,
                                      cursor_logical_line, env->relative_line_numbers);
            ssize_t line_number_width = (ssize_t)strlen(line_number_str);
            if (line_number_width > desired_width) {
                desired_width = line_number_width;
            }

            ssize_t leading_spaces = desired_width - line_number_width;
            if (leading_spaces > 0) {
                term_write_repeat(env->term, " ", leading_spaces);
            }

            bbcode_print(env->bbcode, line_number_str);
            bbcode_style_close(env->bbcode, NULL);
        } else {
            term_write_repeat(env->term, " ", desired_width);
        }

        if (desired_width > eb->line_number_column_width) {
            eb->line_number_column_width = desired_width;
        }

        bbcode_style_open(env->bbcode, "ic-prompt");
    } else if (!env->no_multiline_indent) {
        ic_emit_continuation_indent(env, eb->prompt_text);
    }
    // the marker (skip for line numbers since we include our own separator)
    if ((row == 0 && !eb->replace_prompt_line_with_number) || !line_numbers_active) {
        bbcode_print(env->bbcode, (row == 0 ? env->prompt_marker : env->cprompt_marker));
    }
    bbcode_style_close(env->bbcode, NULL);
    ic_term_mark_input_start(env);
}

static ssize_t edit_decode_codepoint(const char* text, ssize_t len, ssize_t offset,
                                     unicode_t* code_out) {
    if (text == NULL || len <= 0 || offset >= len) {
        return 0;
    }
    ssize_t char_len = 0;
    unicode_t code = unicode_from_qutf8((const uint8_t*)text + offset, len - offset, &char_len);
    if (char_len <= 0 || offset + char_len > len) {
        char_len = 1;
        code = (uint8_t)text[offset];
    }
    if (code_out != NULL) {
        *code_out = code;
    }
    return char_len;
}

static void edit_write_row_text(ic_env_t* env, const char* text, ssize_t len, const attr_t* attrs,
                                bool in_extra) {
    if (env == NULL || text == NULL || len <= 0) {
        return;
    }

    // Step by whole characters: UTF-8 text also contains bytes 0x80..0x9f.
    ssize_t extra_columns = 0;
    for (ssize_t i = 0; i < len;) {
        ssize_t width = 0;
        const ssize_t unit = str_caret_unit(text + i, &width);
        extra_columns += (unit > 0 ? width - unit : 0);
        const ssize_t step = (unit > 0 ? unit : str_next_ofs(text, len, i, NULL));
        i += (step > 0 ? step : 1);
    }
    if (extra_columns > 0) {
        // Write each control character as its glyph, with the character's attribute.
        const ssize_t shown_len = len + extra_columns;
        // One more byte for a terminator: the terminal writer may read it.
        char* shown = mem_malloc_tp_n(env->mem, char, shown_len + 1);
        attr_t* shown_attrs = (attrs == NULL ? NULL : mem_malloc_tp_n(env->mem, attr_t, shown_len));
        const bool allocated = (shown != NULL && (attrs == NULL || shown_attrs != NULL));
        ssize_t n = 0;
        for (ssize_t i = 0; i < len;) {
            char glyph[5];
            const ssize_t glyph_len = str_caret_glyph(text + i, glyph);
            ssize_t step =
                (glyph_len > 0 ? str_caret_unit(text + i, NULL) : str_next_ofs(text, len, i, NULL));
            step = (step > 0 ? step : 1);
            const char* out = (glyph_len > 0 ? glyph : text + i);
            const ssize_t out_len = (glyph_len > 0 ? glyph_len : step);
            if (!allocated) {
                // Keep the columns that the cursor model expects even without memory.
                for (ssize_t k = 0; glyph_len > 0 && k < glyph_len; k++) {
                    term_write_n(env->term, "?", 1);
                }
                if (glyph_len == 0) {
                    term_write_n(env->term, out, out_len);
                }
            } else {
                for (ssize_t k = 0; k < out_len; k++) {
                    if (shown_attrs != NULL) {
                        shown_attrs[n] = attrs[i];
                    }
                    shown[n++] = out[k];
                }
            }
            i += step;
        }
        if (allocated) {
            shown[n] = '\0';
            edit_write_row_text(env, shown, n, shown_attrs, in_extra);
        }
        mem_free(env->mem, shown_attrs);
        mem_free(env->mem, shown);
        return;
    }

    if (!env->show_whitespace_characters || in_extra) {
        if (attrs == NULL) {
            term_write_n(env->term, text, len);
        } else {
            term_write_formatted_n(env->term, text, attrs, len);
        }
        return;
    }

    const char* marker = ic_env_get_whitespace_marker(env);
    ssize_t marker_len = ic_strlen(marker);
    if (marker_len <= 0) {
        marker = " ";
        marker_len = 1;
    }

    const attr_t whitespace_attr = bbcode_style(env->bbcode, "ic-whitespace-char");
    const bool has_whitespace_style = !attr_is_none(whitespace_attr);
    const attr_t hint_attr = bbcode_style(env->bbcode, "ic-hint");

    if (attrs == NULL) {
        attr_t default_attr = attr_none();
        bool whitespace_active = false;
        if (has_whitespace_style) {
            term_start_raw(env->term);
            default_attr = term_get_attr(env->term);
        }
        ssize_t offset = 0;
        while (offset < len) {
            unicode_t code = 0;
            ssize_t char_len = edit_decode_codepoint(text, len, offset, &code);
            if (char_len <= 0) {
                break;
            }

            if (code == ' ') {
                if (has_whitespace_style && !whitespace_active) {
                    term_set_attr(env->term, attr_update_with(default_attr, whitespace_attr));
                    whitespace_active = true;
                }
                term_write_n(env->term, marker, marker_len);
            } else {
                if (has_whitespace_style && whitespace_active) {
                    term_set_attr(env->term, default_attr);
                    whitespace_active = false;
                }
                term_write_n(env->term, text + offset, char_len);
            }
            offset += char_len;
        }
        if (has_whitespace_style) {
            term_set_attr(env->term, default_attr);
        }
        return;
    }

    term_start_raw(env->term);
    attr_t default_attr = term_get_attr(env->term);
    attr_t current_attr = attr_none();
    bool whitespace_active = false;
    attr_t whitespace_base_attr = attr_none();
    ssize_t offset = 0;
    while (offset < len) {
        unicode_t code = 0;
        ssize_t char_len = edit_decode_codepoint(text, len, offset, &code);
        if (char_len <= 0) {
            break;
        }

        attr_t attr = attrs[offset];
        attr_t base_attr = attr_update_with(default_attr, attr);
        if (!attr_is_eq(current_attr, attr)) {
            term_set_attr(env->term, base_attr);
            current_attr = attr;
            whitespace_active = false;
        }

        bool is_hint = attr_is_eq(attr, hint_attr);

        if (code == ' ' && !is_hint) {
            if (has_whitespace_style &&
                (!whitespace_active || !attr_is_eq(whitespace_base_attr, base_attr))) {
                term_set_attr(env->term, attr_update_with(base_attr, whitespace_attr));
                whitespace_active = true;
                whitespace_base_attr = base_attr;
            }

            term_write_n(env->term, marker, marker_len);
        } else {
            if (has_whitespace_style && whitespace_active) {
                term_set_attr(env->term, base_attr);
                whitespace_active = false;
            }
            term_write_n(env->term, text + offset, char_len);
        }
        offset += char_len;
    }
    term_set_attr(env->term, default_attr);
}

static stringbuf_t* edit_append_extra_block(ic_env_t* env, editor_t* eb, stringbuf_t* extra,
                                            stringbuf_t* block, attrbuf_t* attrs, ssize_t* pos) {
    if (sbuf_len(block) <= 0) {
        return extra;
    }

    if (extra == NULL) {
        extra = sbuf_new(eb->mem);
        if (extra == NULL) {
            return NULL;
        }
    }

    if (sbuf_len(extra) > 0 && !sbuf_ends_with_newline(extra)) {
        bbcode_append(env->bbcode, "\n", extra, attrs);
    }

    if (pos != NULL && *pos < 0) {
        *pos = sbuf_len(extra);
    }
    // menus and status lines show history and other outside text: never pass its
    // C0, DEL, or UTF-8 C1 controls to the terminal.
    char* text = mem_strdup(eb->mem, sbuf_string(block));
    if (text == NULL) {
        return extra;
    }
    for (unsigned char* p = (unsigned char*)text; *p != 0; p++) {
        if (p[0] == 0xC2 && p[1] >= 0x80 && p[1] <= 0x9F) {
            p[0] = ' ';
            p[1] = ' ';
            p++;
        } else if ((*p < 0x20 && *p != '\n') || *p == 0x7F) {
            *p = ' ';
        }
    }
    bbcode_append(env->bbcode, text, extra, attrs);
    mem_free(eb->mem, text);
    return extra;
}

static stringbuf_t* edit_render_extra(ic_env_t* env, editor_t* eb, attrbuf_t* attrs,
                                      ssize_t* menu_status_pos) {
    stringbuf_t* extra = NULL;
    const bool menu_active = (sbuf_len(eb->extra) > 0);
    if (!menu_active) {
        extra = edit_append_extra_block(env, eb, extra, eb->mouse_status, attrs, NULL);
        extra = edit_append_extra_block(env, eb, extra, eb->status_shortcuts, attrs, NULL);
        extra = edit_append_extra_block(env, eb, extra, eb->status, attrs, NULL);
    }
    extra = edit_append_extra_block(env, eb, extra, eb->hint_help, attrs, NULL);
    extra = edit_append_extra_block(env, eb, extra, eb->extra, attrs, NULL);
    if (menu_active && env->status_line_under_menu) {
        extra = edit_append_extra_block(env, eb, extra, eb->mouse_status, attrs, menu_status_pos);
        extra = edit_append_extra_block(env, eb, extra, eb->status, attrs, menu_status_pos);
    }
    return extra;
}

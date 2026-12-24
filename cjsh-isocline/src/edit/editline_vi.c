/*
  editline_vi.c

  This file is part of isocline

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

/* Opt-in modal Vi editing (insert and normal modes).
   This file is included in editline.c. */

#define IC_VI_MAX_COUNT (10000)

static void edit_vi_reset_pending(editor_t* eb) {
    if (eb == NULL) {
        return;
    }
    eb->vi_count = 0;
    eb->vi_op_count = 0;
    eb->vi_pending_op = 0;
    eb->vi_pending_find = 0;
    eb->vi_waiting_replace = false;
    eb->vi_waiting_g = false;
}

static int edit_vi_effective_count(const editor_t* eb) {
    const int op_c = (eb->vi_op_count > 0 ? eb->vi_op_count : 1);
    const int mot_c = (eb->vi_count > 0 ? eb->vi_count : 1);
    long long product = (long long)op_c * (long long)mot_c;
    if (product < 1) {
        return 1;
    }
    if (product > IC_VI_MAX_COUNT) {
        return IC_VI_MAX_COUNT;
    }
    return (int)product;
}

static void edit_vi_clamp_normal_cursor(editor_t* eb) {
    if (eb == NULL || eb->input == NULL) {
        return;
    }
    ssize_t line_start = 0;
    ssize_t line_end = 0;
    if (!edit_get_line_bounds(eb, &line_start, &line_end)) {
        return;
    }
    if (line_end <= line_start) {
        eb->pos = line_start;
        return;
    }
    if (eb->pos >= line_end) {
        ssize_t prev = sbuf_prev(eb->input, line_end, NULL);
        eb->pos = (prev >= line_start ? prev : line_start);
    } else if (eb->pos < line_start) {
        eb->pos = line_start;
    }
}

static void edit_vi_enter_insert(ic_env_t* env, editor_t* eb) {
    edit_vi_reset_pending(eb);
    eb->vi_mode = IC_VI_MODE_INSERT;
    edit_refresh_hint(env, eb);
}

static void edit_vi_enter_normal(ic_env_t* env, editor_t* eb) {
    edit_vi_reset_pending(eb);
    sbuf_clear(eb->hint);
    sbuf_clear(eb->hint_help);
    completions_clear(env->completions);
    edit_clear_history_preview(eb);
    eb->vi_mode = IC_VI_MODE_NORMAL;
    ssize_t line_start = 0;
    ssize_t line_end = 0;
    if (edit_get_line_bounds(eb, &line_start, &line_end) && eb->pos > line_start) {
        ssize_t prev = sbuf_prev(eb->input, eb->pos, NULL);
        if (prev >= line_start) {
            eb->pos = prev;
        }
    }
    edit_vi_clamp_normal_cursor(eb);
    edit_refresh(env, eb);
}

static void edit_vi_store_yank(ic_env_t* env, const char* text, ssize_t len, bool linewise) {
    if (env == NULL) {
        return;
    }
    if (len < 0) {
        len = 0;
    }
    char* copy = mem_strndup(env->mem, text != NULL ? text : "", len);
    if (copy == NULL) {
        return;
    }
    mem_free(env->mem, env->vi_yank_buffer);
    env->vi_yank_buffer = copy;
    env->vi_yank_linewise = linewise;
}

static int edit_vi_char_class(unsigned char ch, bool big_word) {
    if (ch == '\n' || ch == '\r') {
        return 3;
    }
    if (ch == ' ' || ch == '\t') {
        return 0;
    }
    if (big_word) {
        return 1;
    }
    if (isalnum(ch) || ch == '_' || ch >= 0x80) {
        return 1;
    }
    return 2;
}

static ssize_t edit_vi_motion_word_forward(stringbuf_t* sbuf, ssize_t pos, int count, bool big_word,
                                           bool stop_at_word_end) {
    const char* s = sbuf_string(sbuf);
    const ssize_t len = sbuf_len(sbuf);
    if (s == NULL || pos < 0 || pos >= len) {
        return len;
    }
    for (int step = 0; step < count && pos < len; ++step) {
        const int start_cls = edit_vi_char_class((unsigned char)s[pos], big_word);
        if (start_cls == 3) {
            pos++;
            while (pos < len && edit_vi_char_class((unsigned char)s[pos], big_word) == 0) {
                pos++;
            }
            continue;
        }
        if (start_cls != 0) {
            while (pos < len && edit_vi_char_class((unsigned char)s[pos], big_word) == start_cls) {
                ssize_t next = sbuf_next(sbuf, pos, NULL);
                if (next <= pos) {
                    pos = len;
                    break;
                }
                pos = next;
            }
            if (stop_at_word_end && step + 1 == count) {
                break;
            }
        }
        while (pos < len) {
            const int cls = edit_vi_char_class((unsigned char)s[pos], big_word);
            if (cls == 0 || cls == 3) {
                pos++;
            } else {
                break;
            }
        }
    }
    return pos;
}

static ssize_t edit_vi_motion_word_backward(stringbuf_t* sbuf, ssize_t pos, int count,
                                            bool big_word) {
    const char* s = sbuf_string(sbuf);
    if (s == NULL || pos <= 0) {
        return 0;
    }
    for (int step = 0; step < count && pos > 0; ++step) {
        ssize_t prev = sbuf_prev(sbuf, pos, NULL);
        if (prev < 0) {
            return 0;
        }
        pos = prev;
        while (pos > 0) {
            const int cls = edit_vi_char_class((unsigned char)s[pos], big_word);
            if (cls == 0 || cls == 3) {
                prev = sbuf_prev(sbuf, pos, NULL);
                if (prev < 0) {
                    return 0;
                }
                pos = prev;
            } else {
                break;
            }
        }
        const int target_cls = edit_vi_char_class((unsigned char)s[pos], big_word);
        if (target_cls == 0 || target_cls == 3) {
            continue;
        }
        while (pos > 0) {
            prev = sbuf_prev(sbuf, pos, NULL);
            if (prev < 0) {
                break;
            }
            if (edit_vi_char_class((unsigned char)s[prev], big_word) != target_cls) {
                break;
            }
            pos = prev;
        }
    }
    return pos;
}

static ssize_t edit_vi_motion_word_end(stringbuf_t* sbuf, ssize_t pos, int count, bool big_word) {
    const char* s = sbuf_string(sbuf);
    const ssize_t len = sbuf_len(sbuf);
    if (s == NULL || len <= 0 || pos >= len) {
        return len > 0 ? sbuf_prev(sbuf, len, NULL) : 0;
    }
    for (int step = 0; step < count && pos < len; ++step) {
        ssize_t next = sbuf_next(sbuf, pos, NULL);
        if (next < 0 || next >= len) {
            break;
        }
        pos = next;
        while (pos < len) {
            const int cls = edit_vi_char_class((unsigned char)s[pos], big_word);
            if (cls == 0 || cls == 3) {
                next = sbuf_next(sbuf, pos, NULL);
                if (next < 0 || next >= len) {
                    return sbuf_prev(sbuf, len, NULL);
                }
                pos = next;
            } else {
                break;
            }
        }
        const int cls = edit_vi_char_class((unsigned char)s[pos], big_word);
        while (pos < len) {
            next = sbuf_next(sbuf, pos, NULL);
            if (next < 0 || next >= len) {
                break;
            }
            if (edit_vi_char_class((unsigned char)s[next], big_word) != cls) {
                break;
            }
            pos = next;
        }
    }
    return pos;
}

static ssize_t edit_vi_first_nonblank(editor_t* eb) {
    ssize_t line_start = 0;
    ssize_t line_end = 0;
    if (!edit_get_line_bounds(eb, &line_start, &line_end)) {
        return 0;
    }
    const char* s = sbuf_string(eb->input);
    ssize_t pos = line_start;
    while (pos < line_end && (s[pos] == ' ' || s[pos] == '\t')) {
        pos++;
    }
    if (pos >= line_end && line_end > line_start) {
        ssize_t prev = sbuf_prev(eb->input, line_end, NULL);
        return prev >= line_start ? prev : line_start;
    }
    return pos;
}

static bool edit_vi_find_char_on_line(editor_t* eb, char op, unicode_t target, int count,
                                      bool skip_adjacent, ssize_t* target_pos_out) {
    ssize_t line_start = 0;
    ssize_t line_end = 0;
    if (!edit_get_line_bounds(eb, &line_start, &line_end)) {
        return false;
    }
    const char* s = sbuf_string(eb->input);
    const bool forward = (op == 'f' || op == 't');
    const bool till = (op == 't' || op == 'T');
    ssize_t pos = eb->pos;
    ssize_t found = -1;
    int remaining = count;

    if (forward) {
        ssize_t cur = sbuf_next(eb->input, pos, NULL);
        if (skip_adjacent && till && cur >= 0 && cur < line_end) {
            ssize_t next = sbuf_next(eb->input, cur, NULL);
            const ssize_t ch_len = (next > cur ? next - cur : line_end - cur);
            unicode_codepoint_t cp = 0;
            ssize_t read_len = 0;
            if (unicode_decode_utf8((const uint8_t*)(s + cur), ch_len, &cp, &read_len) &&
                (unicode_t)cp == target) {
                cur = (next > cur ? next : line_end);
            }
        }
        while (cur >= 0 && cur < line_end) {
            ssize_t next = sbuf_next(eb->input, cur, NULL);
            const ssize_t ch_len = (next > cur ? next - cur : line_end - cur);
            unicode_codepoint_t cp = 0;
            ssize_t read_len = 0;
            if (unicode_decode_utf8((const uint8_t*)(s + cur), ch_len, &cp, &read_len) &&
                (unicode_t)cp == target && --remaining == 0) {
                found = cur;
                break;
            }
            if (next <= cur) {
                break;
            }
            cur = next;
        }
        if (found < 0) {
            return false;
        }
        if (till) {
            ssize_t prev = sbuf_prev(eb->input, found, NULL);
            found = (prev >= line_start ? prev : line_start);
        }
    } else {
        ssize_t cur = sbuf_prev(eb->input, pos, NULL);
        if (skip_adjacent && till && cur >= line_start) {
            ssize_t next = sbuf_next(eb->input, cur, NULL);
            const ssize_t ch_len = (next > cur ? next - cur : line_end - cur);
            unicode_codepoint_t cp = 0;
            ssize_t read_len = 0;
            if (unicode_decode_utf8((const uint8_t*)(s + cur), ch_len, &cp, &read_len) &&
                (unicode_t)cp == target) {
                cur = (cur > line_start ? sbuf_prev(eb->input, cur, NULL) : -1);
            }
        }
        while (cur >= line_start) {
            ssize_t next = sbuf_next(eb->input, cur, NULL);
            const ssize_t ch_len = (next > cur ? next - cur : line_end - cur);
            unicode_codepoint_t cp = 0;
            ssize_t read_len = 0;
            if (unicode_decode_utf8((const uint8_t*)(s + cur), ch_len, &cp, &read_len) &&
                (unicode_t)cp == target && --remaining == 0) {
                found = cur;
                break;
            }
            if (cur == line_start) {
                break;
            }
            ssize_t prev = sbuf_prev(eb->input, cur, NULL);
            if (prev < line_start) {
                break;
            }
            cur = prev;
        }
        if (found < 0) {
            return false;
        }
        if (till) {
            ssize_t next = sbuf_next(eb->input, found, NULL);
            found = (next >= 0 && next < line_end ? next : found);
        }
    }

    *target_pos_out = found;
    return true;
}

static void edit_vi_apply_operator_range(ic_env_t* env, editor_t* eb, char op, ssize_t start,
                                         ssize_t end, bool linewise) {
    const ssize_t len = sbuf_len(eb->input);
    if (start < 0) {
        start = 0;
    }
    if (end > len) {
        end = len;
    }
    if (end < start) {
        const ssize_t tmp = start;
        start = end;
        end = tmp;
    }
    const char* s = sbuf_string(eb->input);
    edit_vi_store_yank(env, s + start, end - start, linewise);

    if (op == 'y') {
        eb->pos = start;
        edit_vi_clamp_normal_cursor(eb);
        edit_refresh(env, eb);
        return;
    }

    if (end > start) {
        editor_start_modify(eb);
        sbuf_delete_from_to(eb->input, start, end);
    }
    eb->pos = start;
    if (op == 'c') {
        edit_vi_enter_insert(env, eb);
    } else {
        edit_vi_clamp_normal_cursor(eb);
        edit_refresh(env, eb);
    }
}

static void edit_vi_apply_linewise_op(ic_env_t* env, editor_t* eb, char op, int count) {
    const char* s = sbuf_string(eb->input);
    const ssize_t len = sbuf_len(eb->input);
    ssize_t range_start = sbuf_find_line_start(eb->input, eb->pos);
    if (range_start < 0) {
        range_start = 0;
    }
    ssize_t range_end = sbuf_find_line_end(eb->input, range_start);
    if (range_end < 0) {
        range_end = len;
    }
    for (int i = 1; i < count && range_end < len; ++i) {
        ssize_t next_line = range_end + 1;
        ssize_t next_end = sbuf_find_line_end(eb->input, next_line);
        range_end = (next_end >= next_line ? next_end : len);
    }

    edit_vi_store_yank(env, s + range_start, range_end - range_start, true);
    if (op == 'y') {
        edit_refresh(env, eb);
        return;
    }

    if (op == 'c') {
        if (range_end > range_start) {
            editor_start_modify(eb);
            sbuf_delete_from_to(eb->input, range_start, range_end);
        }
        eb->pos = range_start;
        edit_vi_enter_insert(env, eb);
        return;
    }

    // Delete linewise: remove the trailing newline, or a preceding newline on the last line.
    ssize_t del_start = range_start;
    ssize_t del_end = range_end;
    if (del_end < len && s[del_end] == '\n') {
        del_end++;
    } else if (del_start > 0 && s[del_start - 1] == '\n') {
        del_start--;
    }
    if (del_end > del_start) {
        editor_start_modify(eb);
        sbuf_delete_from_to(eb->input, del_start, del_end);
    }
    eb->pos = del_start;
    if (del_start > 0 && del_start < sbuf_len(eb->input) &&
        sbuf_char_at(eb->input, del_start) == '\n') {
        eb->pos = sbuf_find_line_start(eb->input, del_start);
    }
    edit_vi_clamp_normal_cursor(eb);
    edit_refresh(env, eb);
}

static void edit_vi_paste(ic_env_t* env, editor_t* eb, bool after, int count) {
    if (env == NULL || env->vi_yank_buffer == NULL) {
        return;
    }
    const char* text = env->vi_yank_buffer;
    const ssize_t text_len = ic_strlen(text);
    if (text_len <= 0 && !env->vi_yank_linewise) {
        return;
    }

    editor_start_modify(eb);
    if (env->vi_yank_linewise && !env->singleline_only && sbuf_len(eb->input) > 0) {
        ssize_t line_start = 0;
        ssize_t line_end = 0;
        if (!edit_get_line_bounds(eb, &line_start, &line_end)) {
            return;
        }
        ssize_t insert_pos = after ? line_end : line_start;
        ssize_t first_pasted = insert_pos;
        for (int i = 0; i < count; ++i) {
            if (after) {
                insert_pos = sbuf_insert_at(eb->input, "\n", insert_pos);
                if (i == 0) {
                    first_pasted = insert_pos;
                }
                insert_pos = sbuf_insert_at(eb->input, text, insert_pos);
            } else {
                insert_pos = sbuf_insert_at(eb->input, text, insert_pos);
                insert_pos = sbuf_insert_at(eb->input, "\n", insert_pos);
            }
        }
        eb->pos = first_pasted;
        edit_vi_clamp_normal_cursor(eb);
        edit_refresh(env, eb);
        return;
    }

    ssize_t insert_pos = eb->pos;
    if (after) {
        ssize_t line_start = 0;
        ssize_t line_end = 0;
        if (edit_get_line_bounds(eb, &line_start, &line_end) && eb->pos < line_end) {
            ssize_t next = sbuf_next(eb->input, eb->pos, NULL);
            if (next > eb->pos) {
                insert_pos = next;
            }
        }
    }
    ssize_t end_pos = insert_pos;
    for (int i = 0; i < count; ++i) {
        end_pos = sbuf_insert_at(eb->input, text, end_pos);
    }
    if (end_pos > insert_pos) {
        ssize_t prev = sbuf_prev(eb->input, end_pos, NULL);
        eb->pos = (prev >= insert_pos ? prev : insert_pos);
    } else {
        eb->pos = insert_pos;
    }
    edit_vi_clamp_normal_cursor(eb);
    edit_refresh(env, eb);
}

static bool edit_vi_compute_motion(editor_t* eb, code_t c, int count, char pending_op,
                                   ssize_t* start_out, ssize_t* end_out, ssize_t* cursor_out,
                                   bool* linewise_out) {
    const ssize_t len = sbuf_len(eb->input);
    ssize_t line_start = 0;
    ssize_t line_end = 0;
    (void)edit_get_line_bounds(eb, &line_start, &line_end);
    *linewise_out = false;
    *start_out = eb->pos;
    *end_out = eb->pos;
    *cursor_out = eb->pos;

    if (c == 'h' || c == KEY_LEFT || c == KEY_BACKSP) {
        ssize_t p = eb->pos;
        for (int i = 0; i < count; ++i) {
            ssize_t prev = sbuf_prev(eb->input, p, NULL);
            if (prev < (c == 'h' ? line_start : 0)) {
                break;
            }
            p = prev;
        }
        *start_out = p;
        *end_out = eb->pos;
        *cursor_out = p;
        return true;
    }
    if (c == 'l' || c == KEY_RIGHT || c == ' ') {
        ssize_t p = eb->pos;
        const ssize_t limit = (c == 'l' ? line_end : len);
        for (int i = 0; i < count && p < limit; ++i) {
            ssize_t next = sbuf_next(eb->input, p, NULL);
            if (next < 0 || next > limit) {
                break;
            }
            p = next;
        }
        *start_out = eb->pos;
        *end_out = p;
        *cursor_out = p;
        return true;
    }
    if (c == '0' || c == KEY_HOME) {
        *start_out = line_start;
        *end_out = eb->pos;
        *cursor_out = line_start;
        return true;
    }
    if (c == '^') {
        ssize_t target = edit_vi_first_nonblank(eb);
        *start_out = target < eb->pos ? target : eb->pos;
        *end_out = target < eb->pos ? eb->pos : target;
        *cursor_out = target;
        return true;
    }
    if (c == '$' || c == KEY_END) {
        *start_out = eb->pos;
        *end_out = line_end;
        *cursor_out = line_end;
        return true;
    }
    if (c == 'w' || c == 'W') {
        const bool big = (c == 'W');
        const bool stop_end = (pending_op == 'c');
        ssize_t target = edit_vi_motion_word_forward(eb->input, eb->pos, count, big, stop_end);
        *start_out = eb->pos;
        *end_out = target;
        *cursor_out = target;
        return true;
    }
    if (c == 'b' || c == 'B') {
        const bool big = (c == 'B');
        ssize_t target = edit_vi_motion_word_backward(eb->input, eb->pos, count, big);
        *start_out = target;
        *end_out = eb->pos;
        *cursor_out = target;
        return true;
    }
    if (c == 'e' || c == 'E') {
        const bool big = (c == 'E');
        ssize_t target = edit_vi_motion_word_end(eb->input, eb->pos, count, big);
        ssize_t inclusive_end = sbuf_next(eb->input, target, NULL);
        if (inclusive_end < 0) {
            inclusive_end = len;
        }
        *start_out = eb->pos;
        *end_out = inclusive_end;
        *cursor_out = target;
        return true;
    }
    if (c == '%') {
        const char* s = sbuf_string(eb->input);
        ssize_t brace_pos = eb->pos;
        while (brace_pos < line_end && strchr("()[]{}", s[brace_pos]) == NULL) {
            brace_pos++;
        }
        if (brace_pos >= line_end) {
            return false;
        }
        ssize_t match_after = find_matching_brace(s, brace_pos + 1, "()[]{}", NULL);
        if (match_after <= 0) {
            return false;
        }
        const ssize_t match = match_after - 1;
        if (match >= eb->pos) {
            ssize_t next = sbuf_next(eb->input, match, NULL);
            *start_out = eb->pos;
            *end_out = (next >= 0 ? next : len);
        } else {
            ssize_t next = sbuf_next(eb->input, eb->pos, NULL);
            *start_out = match;
            *end_out = (next >= 0 ? next : len);
        }
        *cursor_out = match;
        return true;
    }
    if (c == 'G') {
        if (eb->vi_count > 0) {
            const char* s = sbuf_string(eb->input);
            int line = 1;
            ssize_t p = 0;
            while (line < eb->vi_count && p < len) {
                if (s[p] == '\n') {
                    line++;
                }
                p++;
            }
            *cursor_out = p;
        } else {
            ssize_t last_start = sbuf_find_line_start(eb->input, len);
            *cursor_out = (last_start >= 0 ? last_start : 0);
        }
        *start_out = *cursor_out < eb->pos ? *cursor_out : eb->pos;
        *end_out = *cursor_out < eb->pos ? eb->pos : len;
        return true;
    }
    if (c == ';' || c == ',') {
        if (eb->vi_last_find_op == 0) {
            return false;
        }
        char op = eb->vi_last_find_op;
        if (c == ',') {
            if (op == 'f') {
                op = 'F';
            } else if (op == 'F') {
                op = 'f';
            } else if (op == 't') {
                op = 'T';
            } else if (op == 'T') {
                op = 't';
            }
        }
        ssize_t found = 0;
        if (!edit_vi_find_char_on_line(eb, op, eb->vi_last_find_char, count, true, &found)) {
            return false;
        }
        if (found >= eb->pos) {
            ssize_t next = sbuf_next(eb->input, found, NULL);
            *start_out = eb->pos;
            *end_out = (next >= 0 ? next : len);
        } else {
            *start_out = found;
            *end_out = eb->pos;
        }
        *cursor_out = found;
        return true;
    }
    return false;
}

static bool edit_vi_format_status_badge(const ic_env_t* env, const editor_t* eb, char* buf,
                                        size_t buflen) {
    if (env == NULL || eb == NULL || !env->vi_mode_enabled || buf == NULL || buflen == 0) {
        return false;
    }
    if (eb->vi_mode == IC_VI_MODE_INSERT) {
        (void)snprintf(buf, buflen, "[ic-diminish][!pre][INSERT][/pre][/]");
        return true;
    }
    char pending[32] = "";
    size_t used = 0;
    if (eb->vi_op_count > 0) {
        int n = snprintf(pending + used, sizeof(pending) - used, "%d", eb->vi_op_count);
        if (n > 0) {
            used += (size_t)n;
        }
    }
    if (eb->vi_pending_op != 0 && used + 2 < sizeof(pending)) {
        pending[used++] = eb->vi_pending_op;
        pending[used] = '\0';
    }
    if (eb->vi_count > 0 && used + 12 < sizeof(pending)) {
        int n = snprintf(pending + used, sizeof(pending) - used, "%d", eb->vi_count);
        if (n > 0) {
            used += (size_t)n;
        }
    }
    if (eb->vi_waiting_replace && used + 2 < sizeof(pending)) {
        pending[used++] = 'r';
        pending[used] = '\0';
    } else if (eb->vi_pending_find != 0 && used + 2 < sizeof(pending)) {
        pending[used++] = eb->vi_pending_find;
        pending[used] = '\0';
    } else if (eb->vi_waiting_g && used + 2 < sizeof(pending)) {
        pending[used++] = 'g';
        pending[used] = '\0';
    }
    if (used > 0) {
        (void)snprintf(buf, buflen, "[ic-info][!pre][NORMAL %s][/pre][/]", pending);
    } else {
        (void)snprintf(buf, buflen, "[ic-info][!pre][NORMAL][/pre][/]");
    }
    return true;
}

// Handle one key while modal Vi mode is enabled. Return true when consumed.
static bool edit_vi_handle_key(ic_env_t* env, editor_t* eb, code_t c) {
    if (env == NULL || eb == NULL || !env->vi_mode_enabled) {
        return false;
    }

    if (eb->vi_mode == IC_VI_MODE_INSERT) {
        if (c == KEY_ESC) {
            edit_vi_enter_normal(env, eb);
            return true;
        }
        return false;
    }

    // Normal mode: preserve submission, signals, EOF, paste, and screen clear.
    if (c == KEY_ENTER || c == KEY_CTRL_O || c == KEY_CTRL_C || c == KEY_CTRL_D ||
        c == KEY_EVENT_STOP || c == KEY_EVENT_INTERRUPT || c == KEY_BELL) {
        edit_vi_reset_pending(eb);
        return false;
    }
    if (c == IC_KEY_PASTE_START) {
        // Switch to insert mode so pasted bytes are never executed as Vi commands.
        edit_vi_reset_pending(eb);
        eb->vi_mode = IC_VI_MODE_INSERT;
        return false;
    }
    if (eb->vi_pending_op == 0 && eb->vi_pending_find == 0 && !eb->vi_waiting_replace &&
        !eb->vi_waiting_g) {
        ic_key_action_t bound_action = IC_KEY_ACTION__MAX;
        if (key_binding_lookup_action(env, c, &bound_action) &&
            bound_action == IC_KEY_ACTION_RUNOFF && env->unhandled_key_handler != NULL &&
            env->unhandled_key_handler(c, env->unhandled_key_arg)) {
            edit_vi_reset_pending(eb);
            return true;
        }
    }
    if (c == KEY_CTRL_L) {
        edit_vi_reset_pending(eb);
        edit_clear_screen(env, eb);
        return true;
    }
    if (c == KEY_TAB) {
        edit_vi_reset_pending(eb);
        edit_generate_completions(env, eb, false);
        return true;
    }
    if (c == KEY_CTRL_R || c == '/' || c == '?') {
        edit_vi_reset_pending(eb);
        edit_history_search_with_current_line(env, eb);
        edit_vi_clamp_normal_cursor(eb);
        edit_refresh(env, eb);
        return true;
    }
    if (c == KEY_ESC) {
        edit_vi_reset_pending(eb);
        edit_refresh(env, eb);
        return true;
    }

    // Complete pending `r<ch>` single-character replacement.
    if (eb->vi_waiting_replace) {
        const int count = edit_vi_effective_count(eb);
        edit_vi_reset_pending(eb);
        unicode_t uchr = 0;
        if (code_is_unicode(c, &uchr) && ((uchr >= ' ' && uchr < 0x7F) || uchr >= 0xA0)) {
            ssize_t line_start = 0;
            ssize_t line_end = 0;
            if (edit_get_line_bounds(eb, &line_start, &line_end) && eb->pos < line_end) {
                ssize_t end_pos = eb->pos;
                int actual = 0;
                for (int i = 0; i < count && end_pos < line_end; ++i) {
                    ssize_t next = sbuf_next(eb->input, end_pos, NULL);
                    if (next <= end_pos || next > line_end) {
                        break;
                    }
                    end_pos = next;
                    actual++;
                }
                if (actual > 0) {
                    editor_start_modify(eb);
                    sbuf_delete_from_to(eb->input, eb->pos, end_pos);
                    ssize_t p = eb->pos;
                    for (int i = 0; i < actual; ++i) {
                        p = sbuf_insert_unicode_at(eb->input, uchr, p);
                    }
                    ssize_t prev = sbuf_prev(eb->input, p, NULL);
                    eb->pos = (prev >= eb->pos ? prev : eb->pos);
                    edit_vi_clamp_normal_cursor(eb);
                    edit_refresh(env, eb);
                }
            }
        }
        return true;
    }

    // Complete pending `f`/`F`/`t`/`T` character find.
    if (eb->vi_pending_find != 0) {
        const char find_op = eb->vi_pending_find;
        const char pending_op = eb->vi_pending_op;
        const int count = edit_vi_effective_count(eb);
        edit_vi_reset_pending(eb);
        unicode_t uchr = 0;
        if (code_is_unicode(c, &uchr) && ((uchr >= ' ' && uchr < 0x7F) || uchr >= 0xA0)) {
            eb->vi_last_find_op = find_op;
            eb->vi_last_find_char = uchr;
            ssize_t found = 0;
            if (edit_vi_find_char_on_line(eb, find_op, uchr, count, false, &found)) {
                if (pending_op != 0) {
                    ssize_t start = eb->pos;
                    ssize_t end = 0;
                    if (found >= eb->pos) {
                        ssize_t next = sbuf_next(eb->input, found, NULL);
                        end = (next >= 0 ? next : sbuf_len(eb->input));
                    } else {
                        start = found;
                        end = eb->pos;
                    }
                    edit_vi_apply_operator_range(env, eb, pending_op, start, end, false);
                } else {
                    eb->pos = found;
                    edit_vi_clamp_normal_cursor(eb);
                    edit_refresh(env, eb);
                }
            } else {
                term_beep(env->term);
            }
        }
        return true;
    }

    // Complete pending `g` prefix (`gg`).
    if (eb->vi_waiting_g) {
        const char pending_op = eb->vi_pending_op;
        edit_vi_reset_pending(eb);
        if (c == 'g') {
            if (pending_op != 0) {
                edit_vi_apply_operator_range(env, eb, pending_op, 0, eb->pos, false);
            } else {
                eb->pos = 0;
                edit_vi_clamp_normal_cursor(eb);
                edit_refresh(env, eb);
            }
        } else {
            term_beep(env->term);
        }
        return true;
    }

    // Accumulate numeric counts (`1`-`9`, and `0` once a count has started).
    if ((c >= '1' && c <= '9') || (c == '0' && eb->vi_count > 0)) {
        const int digit = (int)(c - '0');
        long long next = (long long)eb->vi_count * 10 + digit;
        eb->vi_count = (next > IC_VI_MAX_COUNT ? IC_VI_MAX_COUNT : (int)next);
        edit_refresh(env, eb);
        return true;
    }

    // Start find motion (`f`/`F`/`t`/`T`) or `g` prefix.
    if (c == 'f' || c == 'F' || c == 't' || c == 'T') {
        eb->vi_pending_find = (char)c;
        edit_refresh(env, eb);
        return true;
    }
    if (c == 'g') {
        eb->vi_waiting_g = true;
        edit_refresh(env, eb);
        return true;
    }

    // Operator-pending doubled commands (`dd`, `cc`, `yy`) or starting a new operator.
    if (c == 'd' || c == 'c' || c == 'y') {
        if (eb->vi_pending_op == (char)c) {
            const int count = edit_vi_effective_count(eb);
            edit_vi_reset_pending(eb);
            edit_vi_apply_linewise_op(env, eb, (char)c, count);
            return true;
        }
        if (eb->vi_pending_op == 0) {
            eb->vi_op_count = eb->vi_count;
            eb->vi_count = 0;
            eb->vi_pending_op = (char)c;
            edit_refresh(env, eb);
            return true;
        }
        edit_vi_reset_pending(eb);
        term_beep(env->term);
        return true;
    }

    // Resolve motion (standalone or paired with a pending operator).
    {
        const int count = edit_vi_effective_count(eb);
        ssize_t start = 0;
        ssize_t end = 0;
        ssize_t cursor = 0;
        bool linewise = false;
        if (edit_vi_compute_motion(eb, c, count, eb->vi_pending_op, &start, &end, &cursor,
                                   &linewise)) {
            const char op = eb->vi_pending_op;
            edit_vi_reset_pending(eb);
            if (op != 0) {
                edit_vi_apply_operator_range(env, eb, op, start, end, linewise);
            } else {
                eb->pos = cursor;
                edit_vi_clamp_normal_cursor(eb);
                edit_refresh(env, eb);
            }
            return true;
        }
    }

    // If an operator was pending and the next key is not a valid motion, cancel it.
    if (eb->vi_pending_op != 0) {
        edit_vi_reset_pending(eb);
        term_beep(env->term);
        edit_refresh(env, eb);
        return true;
    }

    const int count = edit_vi_effective_count(eb);
    edit_vi_reset_pending(eb);

    switch (c) {
        case 'i':
            edit_vi_enter_insert(env, eb);
            return true;
        case 'I':
            eb->pos = edit_vi_first_nonblank(eb);
            edit_vi_enter_insert(env, eb);
            return true;
        case 'a': {
            ssize_t line_start = 0;
            ssize_t line_end = 0;
            if (edit_get_line_bounds(eb, &line_start, &line_end) && eb->pos < line_end) {
                ssize_t next = sbuf_next(eb->input, eb->pos, NULL);
                if (next >= 0 && next <= line_end) {
                    eb->pos = next;
                }
            }
            edit_vi_enter_insert(env, eb);
            return true;
        }
        case 'A': {
            ssize_t line_start = 0;
            ssize_t line_end = 0;
            if (edit_get_line_bounds(eb, &line_start, &line_end)) {
                eb->pos = line_end;
            }
            edit_vi_enter_insert(env, eb);
            return true;
        }
        case 'o':
            if (!env->singleline_only) {
                ssize_t line_start = 0;
                ssize_t line_end = 0;
                if (edit_get_line_bounds(eb, &line_start, &line_end)) {
                    editor_start_modify(eb);
                    eb->pos = sbuf_insert_at(eb->input, "\n", line_end);
                }
                edit_vi_enter_insert(env, eb);
            } else {
                term_beep(env->term);
            }
            return true;
        case 'O':
            if (!env->singleline_only) {
                ssize_t line_start = 0;
                ssize_t line_end = 0;
                if (edit_get_line_bounds(eb, &line_start, &line_end)) {
                    editor_start_modify(eb);
                    (void)sbuf_insert_at(eb->input, "\n", line_start);
                    eb->pos = line_start;
                }
                edit_vi_enter_insert(env, eb);
            } else {
                term_beep(env->term);
            }
            return true;
        case 'x':
        case KEY_DEL: {
            ssize_t line_start = 0;
            ssize_t line_end = 0;
            if (edit_get_line_bounds(eb, &line_start, &line_end) && eb->pos < line_end) {
                ssize_t end = eb->pos;
                for (int i = 0; i < count && end < line_end; ++i) {
                    ssize_t next = sbuf_next(eb->input, end, NULL);
                    if (next <= end || next > line_end) {
                        break;
                    }
                    end = next;
                }
                edit_vi_apply_operator_range(env, eb, 'd', eb->pos, end, false);
            }
            return true;
        }
        case 'X': {
            ssize_t line_start = 0;
            ssize_t line_end = 0;
            if (edit_get_line_bounds(eb, &line_start, &line_end) && eb->pos > line_start) {
                ssize_t start = eb->pos;
                for (int i = 0; i < count && start > line_start; ++i) {
                    ssize_t prev = sbuf_prev(eb->input, start, NULL);
                    if (prev < line_start) {
                        break;
                    }
                    start = prev;
                }
                edit_vi_apply_operator_range(env, eb, 'd', start, eb->pos, false);
            }
            return true;
        }
        case 's': {
            ssize_t line_start = 0;
            ssize_t line_end = 0;
            if (edit_get_line_bounds(eb, &line_start, &line_end)) {
                ssize_t end = eb->pos;
                for (int i = 0; i < count && end < line_end; ++i) {
                    ssize_t next = sbuf_next(eb->input, end, NULL);
                    if (next <= end || next > line_end) {
                        break;
                    }
                    end = next;
                }
                edit_vi_apply_operator_range(env, eb, 'c', eb->pos, end, false);
            }
            return true;
        }
        case 'S':
            edit_vi_apply_linewise_op(env, eb, 'c', count);
            return true;
        case 'D': {
            ssize_t line_start = 0;
            ssize_t line_end = 0;
            if (edit_get_line_bounds(eb, &line_start, &line_end)) {
                edit_vi_apply_operator_range(env, eb, 'd', eb->pos, line_end, false);
            }
            return true;
        }
        case 'C': {
            ssize_t line_start = 0;
            ssize_t line_end = 0;
            if (edit_get_line_bounds(eb, &line_start, &line_end)) {
                edit_vi_apply_operator_range(env, eb, 'c', eb->pos, line_end, false);
            }
            return true;
        }
        case 'Y': {
            ssize_t line_start = 0;
            ssize_t line_end = 0;
            if (edit_get_line_bounds(eb, &line_start, &line_end)) {
                edit_vi_apply_operator_range(env, eb, 'y', eb->pos, line_end, false);
            }
            return true;
        }
        case 'r':
            eb->vi_count = (count > 1 ? count : 0);
            eb->vi_waiting_replace = true;
            edit_refresh(env, eb);
            return true;
        case '~': {
            ssize_t line_start = 0;
            ssize_t line_end = 0;
            if (edit_get_line_bounds(eb, &line_start, &line_end) && eb->pos < line_end) {
                editor_start_modify(eb);
                for (int i = 0; i < count && eb->pos < line_end; ++i) {
                    const char ch = sbuf_char_at(eb->input, eb->pos);
                    if (ch >= 'a' && ch <= 'z') {
                        sbuf_delete_char_at(eb->input, eb->pos);
                        eb->pos = sbuf_insert_char_at(eb->input, (char)(ch - 'a' + 'A'), eb->pos);
                    } else if (ch >= 'A' && ch <= 'Z') {
                        sbuf_delete_char_at(eb->input, eb->pos);
                        eb->pos = sbuf_insert_char_at(eb->input, (char)(ch - 'A' + 'a'), eb->pos);
                    } else {
                        ssize_t next = sbuf_next(eb->input, eb->pos, NULL);
                        if (next <= eb->pos) {
                            break;
                        }
                        eb->pos = next;
                    }
                }
                edit_vi_clamp_normal_cursor(eb);
                edit_refresh(env, eb);
            }
            return true;
        }
        case 'p':
            edit_vi_paste(env, eb, true, count);
            return true;
        case 'P':
            edit_vi_paste(env, eb, false, count);
            return true;
        case 'u':
            for (int i = 0; i < count; ++i) {
                editor_undo_restore(eb, true);
            }
            edit_vi_clamp_normal_cursor(eb);
            edit_refresh(env, eb);
            return true;
        case KEY_CTRL_Y:
            for (int i = 0; i < count; ++i) {
                editor_redo_restore(eb);
            }
            edit_vi_clamp_normal_cursor(eb);
            edit_refresh(env, eb);
            return true;
        case 'k':
        case KEY_UP:
        case KEY_CTRL_P:
            for (int i = 0; i < count; ++i) {
                edit_cursor_row_up(env, eb);
            }
            edit_vi_clamp_normal_cursor(eb);
            edit_refresh(env, eb);
            return true;
        case 'j':
        case KEY_DOWN:
        case KEY_CTRL_N:
            for (int i = 0; i < count; ++i) {
                edit_cursor_row_down(env, eb);
            }
            edit_vi_clamp_normal_cursor(eb);
            edit_refresh(env, eb);
            return true;
        default:
            return true;
    }
}

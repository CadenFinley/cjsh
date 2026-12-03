/*
  stringbuf.h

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

#ifndef IC_STRINGBUF_H
#define IC_STRINGBUF_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "common.h"

//-------------------------------------------------------------
// string buffer
// in-place modified buffer with edit operations
// that grows on demand.
//-------------------------------------------------------------

// abstract string buffer
struct stringbuf_s;
typedef struct stringbuf_s stringbuf_t;

ic_private stringbuf_t* sbuf_new(alloc_t* mem);
ic_private void sbuf_free(stringbuf_t* sbuf);
ic_private char* sbuf_free_dup(stringbuf_t* sbuf);
ic_private ssize_t sbuf_len(const stringbuf_t* s);

ic_private const char* sbuf_string_at(stringbuf_t* sbuf, ssize_t pos);
ic_private const char* sbuf_string(stringbuf_t* sbuf);
ic_private char sbuf_char_at(stringbuf_t* sbuf, ssize_t pos);
ic_private char* sbuf_strdup(stringbuf_t* sbuf);
ic_private char* sbuf_strdup_from_utf8(stringbuf_t* sbuf);  // decode to locale

ic_private ssize_t sbuf_appendf(stringbuf_t* sb, const char* fmt, ...);
ic_private ssize_t sbuf_append_vprintf(stringbuf_t* sb, const char* fmt, va_list args);

// primitive edit operations (inserts return the new position)
ic_private void sbuf_clear(stringbuf_t* sbuf);
ic_private void sbuf_replace(stringbuf_t* sbuf, const char* s);
ic_private void sbuf_delete_at(stringbuf_t* sbuf, ssize_t pos, ssize_t count);
ic_private void sbuf_delete_from_to(stringbuf_t* sbuf, ssize_t pos, ssize_t end);
ic_private void sbuf_delete_from(stringbuf_t* sbuf, ssize_t pos);
ic_private ssize_t sbuf_insert_at_n(stringbuf_t* sbuf, const char* s, ssize_t n, ssize_t pos);
ic_private ssize_t sbuf_insert_at(stringbuf_t* sbuf, const char* s, ssize_t pos);
ic_private ssize_t sbuf_insert_char_at(stringbuf_t* sbuf, char c, ssize_t pos);
ic_private ssize_t sbuf_insert_unicode_at(stringbuf_t* sbuf, unicode_t u, ssize_t pos);
ic_private ssize_t sbuf_append_n(stringbuf_t* sbuf, const char* s, ssize_t n);
ic_private bool sbuf_append_bytes(stringbuf_t* sbuf, const uint8_t* data, size_t length);
ic_private ssize_t sbuf_append(stringbuf_t* sbuf, const char* s);
ic_private ssize_t sbuf_append_char(stringbuf_t* sbuf, char c);

// high level edit operations (return the new position)
ic_private ssize_t sbuf_next(stringbuf_t* sbuf, ssize_t pos, ssize_t* cwidth);
ic_private ssize_t sbuf_prev(stringbuf_t* sbuf, ssize_t pos, ssize_t* cwidth);
ic_private ssize_t sbuf_next_ofs(stringbuf_t* sbuf, ssize_t pos, ssize_t* cwidth);

ic_private ssize_t sbuf_delete_char_before(stringbuf_t* sbuf, ssize_t pos);
ic_private void sbuf_delete_char_at(stringbuf_t* sbuf, ssize_t pos);
ic_private ssize_t sbuf_swap_char(stringbuf_t* sbuf, ssize_t pos);

ic_private ssize_t sbuf_find_line_start(stringbuf_t* sbuf, ssize_t pos);
ic_private ssize_t sbuf_find_line_end(stringbuf_t* sbuf, ssize_t pos);
ic_private ssize_t sbuf_find_word_start(stringbuf_t* sbuf, ssize_t pos);
ic_private ssize_t sbuf_find_word_end(stringbuf_t* sbuf, ssize_t pos);
ic_private ssize_t sbuf_find_ws_word_start(stringbuf_t* sbuf, ssize_t pos);
ic_private ssize_t sbuf_find_ws_word_end(stringbuf_t* sbuf, ssize_t pos);

ic_private ssize_t ic_count_end_overlap(const char* s, const char* postfix);

// parse a decimal
ic_private bool ic_atoz(const char* s, ssize_t* i);
// parse two decimals separated by a semicolon
ic_private bool ic_atoz2(const char* s, ssize_t* i, ssize_t* j);

// row/column info
typedef struct rowcol_s {
    ssize_t row;
    ssize_t col;
    ssize_t row_start;
    ssize_t row_len;
    bool first_on_row;
    bool last_on_row;
} rowcol_t;

// find row/col position
ic_private ssize_t sbuf_get_pos_at_rc(stringbuf_t* sbuf, ssize_t termw, ssize_t promptw,
                                      ssize_t cpromptw, ssize_t wrap_marker_width, ssize_t row,
                                      ssize_t col);
// get row/col for a given position
ic_private ssize_t sbuf_get_rc_at_pos(stringbuf_t* sbuf, ssize_t termw, ssize_t promptw,
                                      ssize_t cpromptw, ssize_t wrap_marker_width, ssize_t pos,
                                      rowcol_t* rc);

ic_private ssize_t sbuf_get_wrapped_rc_at_pos(stringbuf_t* sbuf, ssize_t termw, ssize_t newtermw,
                                              ssize_t promptw, ssize_t cpromptw,
                                              ssize_t wrap_marker_width, ssize_t pos, rowcol_t* rc);

// row iteration
typedef bool(row_fun_t)(const char* s, ssize_t row, ssize_t row_start, ssize_t row_len,
                        ssize_t startw,  // prompt width
                        bool is_wrap, const void* arg, void* res);

ic_private ssize_t sbuf_for_each_row(stringbuf_t* sbuf, ssize_t termw, ssize_t promptw,
                                     ssize_t cpromptw, ssize_t wrap_marker_width, row_fun_t* fun,
                                     void* arg, void* res);

//-------------------------------------------------------------
// Strings
//-------------------------------------------------------------

// skip a terminal escape sequence (CSI, OSC, DCS, charset shifts, etc.)
ic_private bool skip_esc(const char* s, ssize_t len, ssize_t* esclen);

ic_private ssize_t str_column_width(const char* s);
ic_private ssize_t str_column_width_n(const char* s, ssize_t len);
ic_private ssize_t str_prev_ofs(const char* s, ssize_t pos, ssize_t* cwidth);
// Show the control characters of `sbuf` as visible glyphs: a C0 control (except a
// newline) or DEL as "^[" (2 columns), and a C1 control or a stray byte 0x80..0x9F
// as "<9b>" (4 columns).
ic_private void sbuf_set_caret_controls(stringbuf_t* sbuf, bool enable);
// At `s` inside such a buffer, return the byte length of a control character and
// set `width` to its glyph width. Return 0 for other text.
ic_private ssize_t str_caret_unit(const char* s, ssize_t* width);
// Write the glyph for the control character at `s` to `out` and return its length.
ic_private ssize_t str_caret_glyph(const char* s, char out[5]);
ic_private ssize_t str_next_ofs(const char* s, ssize_t len, ssize_t pos, ssize_t* cwidth);
ic_private ssize_t str_skip_until_fit(const char* s,
                                      ssize_t max_width);  // tail that fits
ic_private ssize_t str_take_while_fit(const char* s,
                                      ssize_t max_width);  // prefix that fits

#endif  // IC_STRINGBUF_H

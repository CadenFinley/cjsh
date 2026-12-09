/*
  attr.c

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

#include "attr.h"

#include <assert.h>
#include <string.h>
#include <sys/types.h>

#include "common.h"
#include "stringbuf.h"
#include "term.h"

//-------------------------------------------------------------
// Attributes
//-------------------------------------------------------------

ic_private attr_t attr_none(void) {
    attr_t attr;
    memset(&attr, 0, sizeof(attr));
    return attr;
}

ic_private attr_t attr_default(void) {
    attr_t attr = attr_none();
    attr.x.color = IC_ANSI_DEFAULT;
    attr.x.bgcolor = IC_ANSI_DEFAULT;
    attr.x.bold = IC_OFF;
    attr.x.underline = IC_OFF;
    attr.x.reverse = IC_OFF;
    attr.x.italic = IC_OFF;
    attr.x.underline_color = IC_ANSI_DEFAULT;
    return attr;
}

ic_private bool attr_is_none(attr_t attr) {
    static const attr_t none = {0};
    return (memcmp(&attr.x, &none.x, sizeof(attr.x)) == 0);
}

ic_private bool attr_is_eq(attr_t attr1, attr_t attr2) {
    return (memcmp(&attr1.x, &attr2.x, sizeof(attr1.x)) == 0);
}

ic_private attr_t attr_update_with(attr_t oldattr, attr_t newattr) {
    attr_t attr = oldattr;
    if (newattr.x.color != IC_COLOR_NONE) {
        attr.x.color = newattr.x.color;
    }
    if (newattr.x.bgcolor != IC_COLOR_NONE) {
        attr.x.bgcolor = newattr.x.bgcolor;
    }
    if (newattr.x.underline_color != IC_COLOR_NONE) {
        attr.x.underline_color = newattr.x.underline_color;
    }
    if (newattr.x.bold != IC_NONE) {
        attr.x.bold = newattr.x.bold;
    }
    if (newattr.x.italic != IC_NONE) {
        attr.x.italic = newattr.x.italic;
    }
    if (newattr.x.reverse != IC_NONE) {
        attr.x.reverse = newattr.x.reverse;
    }
    if (newattr.x.underline != IC_NONE) {
        attr.x.underline = newattr.x.underline;
    }
    return attr;
}

static bool sgr_is_digit(char c) {
    return (c >= '0' && c <= '9');
}

static bool sgr_is_sep(char c) {
    return (c == ';' || c == ':');
}

static bool sgr_next_par(const char* s, ssize_t* pi, ssize_t* par) {
    const ssize_t i = *pi;
    ssize_t n = 0;
    while (sgr_is_digit(s[i + n])) {
        n++;
    }
    if (n == 0) {
        *par = 0;
        return true;
    } else {
        *pi = i + n;
        return ic_atoz_span(s + i, n, par);
    }
}

static bool sgr_next_par3(const char* s, ssize_t* pi, ssize_t* p1, ssize_t* p2, ssize_t* p3) {
    bool ok = false;
    ssize_t i = *pi;
    if (sgr_next_par(s, &i, p1) && sgr_is_sep(s[i])) {
        i++;
        if (sgr_next_par(s, &i, p2) && sgr_is_sep(s[i])) {
            i++;
            if (sgr_next_par(s, &i, p3)) {
                ok = true;
            };
        }
    }
    *pi = i;
    return ok;
}

ic_private attr_t attr_from_sgr(const char* s, ssize_t len) {
    attr_t attr = attr_none();
    // the parameter parsers read until a non-digit, so give them a terminated copy
    // of s[0..len) instead of the text after the sequence.
    char copy[128];
    if (s == NULL || len < 0) {
        len = 0;
    }
    if (len >= (ssize_t)sizeof(copy)) {
        len = (ssize_t)sizeof(copy) - 1;
    }
    if (len > 0) {
        memcpy(copy, s, (size_t)len);
    }
    copy[len] = 0;
    s = copy;
    for (ssize_t i = 0; i < len && s[i] != 0; i++) {
        ssize_t cmd = 0;
        if (!sgr_next_par(s, &i, &cmd)) {
            continue;
        }
        switch (cmd) {
            case 0:
                attr = attr_default();
                break;
            case 1:
                attr.x.bold = IC_ON;
                break;
            case 3:
                attr.x.italic = IC_ON;
                break;
            case 4:
                attr.x.underline = IC_ON;
                break;
            case 7:
                attr.x.reverse = IC_ON;
                break;
            case 22:
                attr.x.bold = IC_OFF;
                break;
            case 23:
                attr.x.italic = IC_OFF;
                break;
            case 24:
                attr.x.underline = IC_OFF;
                break;
            case 27:
                attr.x.reverse = IC_OFF;
                break;
            case 39:
                attr.x.color = IC_ANSI_DEFAULT;
                break;
            case 49:
                attr.x.bgcolor = IC_ANSI_DEFAULT;
                break;
            case 59:
                attr.x.underline_color = IC_ANSI_DEFAULT;
                break;
            default: {
                if (cmd >= 30 && cmd <= 37) {
                    attr.x.color = IC_ANSI_BLACK + (unsigned)(cmd - 30);
                } else if (cmd >= 40 && cmd <= 47) {
                    attr.x.bgcolor = IC_ANSI_BLACK + (unsigned)(cmd - 40);
                } else if (cmd >= 90 && cmd <= 97) {
                    attr.x.color = IC_ANSI_DARKGRAY + (unsigned)(cmd - 90);
                } else if (cmd >= 100 && cmd <= 107) {
                    attr.x.bgcolor = IC_ANSI_DARKGRAY + (unsigned)(cmd - 100);
                } else if ((cmd == 38 || cmd == 48 || cmd == 58) && sgr_is_sep(s[i])) {
                    // non-associative SGR :-(
                    ssize_t par = 0;
                    i++;
                    if (sgr_next_par(s, &i, &par)) {
                        if (par == 5 && sgr_is_sep(s[i])) {
                            // ansi 256 index
                            i++;
                            if (sgr_next_par(s, &i, &par) && par >= 0 && par <= 0xFF) {
                                ic_color_t color = color_from_ansi256(par);
                                if (cmd == 38) {
                                    attr.x.color = color;
                                } else if (cmd == 48) {
                                    attr.x.bgcolor = color;
                                } else {
                                    attr.x.underline_color = color;
                                }
                            }
                        } else if (par == 2 && sgr_is_sep(s[i])) {
                            // rgb value
                            i++;
                            ssize_t r, g, b;
                            if (sgr_next_par3(s, &i, &r, &g, &b)) {
                                ic_color_t color = ic_rgbx(r, g, b);
                                if (cmd == 38) {
                                    attr.x.color = color;
                                } else if (cmd == 48) {
                                    attr.x.bgcolor = color;
                                } else {
                                    attr.x.underline_color = color;
                                }
                            }
                        }
                    }
                } else {
                    debug_msg("attr: unknow ANSI SGR code: %zd\n", cmd);
                }
            }
        }
    }
    return attr;
}

ic_private attr_t attr_from_esc_sgr(const char* s, ssize_t len) {
    if (len <= 2 || s[0] != '\x1B' || s[1] != '[' || s[len - 1] != 'm') {
        return attr_none();
    }
    return len == 3 ? attr_default() : attr_from_sgr(s + 2, len - 3);
}

//-------------------------------------------------------------
// Attribute buffer
//-------------------------------------------------------------
struct attrbuf_s {
    attr_t* attrs;
    ssize_t capacity;
    ssize_t count;
    alloc_t* mem;
};

static bool attrbuf_ensure_capacity(attrbuf_t* ab, ssize_t needed) {
    if (needed <= ab->capacity) {
        return true;
    }
    ssize_t newcap =
        (ab->capacity <= 0 ? 512 : (ab->capacity > 1000 ? ab->capacity + 1000 : 2 * ab->capacity));
    if (needed > newcap) {
        newcap = needed;
    }
    attr_t* newattrs = mem_realloc_tp(ab->mem, attr_t, ab->attrs, newcap);
    if (newattrs == NULL) {
        return false;
    }
    ab->attrs = newattrs;
    ab->capacity = newcap;
    assert(needed <= ab->capacity);
    return true;
}

static bool attrbuf_ensure_extra(attrbuf_t* ab, ssize_t extra) {
    const ssize_t needed = ab->count + extra;
    return attrbuf_ensure_capacity(ab, needed);
}

ic_private attrbuf_t* attrbuf_new(alloc_t* mem) {
    attrbuf_t* ab = mem_zalloc_tp(mem, attrbuf_t);
    if (ab == NULL) {
        return NULL;
    }
    ab->mem = mem;
    (void)attrbuf_ensure_extra(ab, 1);
    return ab;
}

ic_private void attrbuf_free(attrbuf_t* ab) {
    if (ab == NULL) {
        return;
    }
    mem_free(ab->mem, ab->attrs);
    mem_free(ab->mem, ab);
}

ic_private void attrbuf_clear(attrbuf_t* ab) {
    if (ab == NULL) {
        return;
    }
    ab->count = 0;
}

ic_private ssize_t attrbuf_len(attrbuf_t* ab) {
    return (ab == NULL ? 0 : ab->count);
}

ic_private const attr_t* attrbuf_attrs(attrbuf_t* ab, ssize_t expected_len) {
    assert(expected_len <= ab->count);
    // expand if needed
    if (ab->count < expected_len) {
        if (!attrbuf_ensure_capacity(ab, expected_len)) {
            return NULL;
        }
        for (ssize_t i = ab->count; i < expected_len; i++) {
            ab->attrs[i] = attr_none();
        }
        ab->count = expected_len;
    }
    return ab->attrs;
}

static void attrbuf_update_set_at(attrbuf_t* ab, ssize_t pos, ssize_t count, attr_t attr,
                                  bool update) {
    const ssize_t end = pos + count;
    if (!attrbuf_ensure_capacity(ab, end)) {
        return;
    }
    ssize_t i;
    // initialize if end is beyond the count (todo: avoid duplicate init and set
    // if update==false?)
    if (ab->count < end) {
        for (i = ab->count; i < end; i++) {
            ab->attrs[i] = attr_none();
        }
        ab->count = end;
    }
    // fill pos to end with attr
    for (i = pos; i < end; i++) {
        ab->attrs[i] = (update ? attr_update_with(ab->attrs[i], attr) : attr);
    }
}

ic_private void attrbuf_set_at(attrbuf_t* ab, ssize_t pos, ssize_t count, attr_t attr) {
    attrbuf_update_set_at(ab, pos, count, attr, false);
}

ic_private void attrbuf_update_at(attrbuf_t* ab, ssize_t pos, ssize_t count, attr_t attr) {
    attrbuf_update_set_at(ab, pos, count, attr, true);
}

ic_private void attrbuf_insert_at(attrbuf_t* ab, ssize_t pos, ssize_t count, attr_t attr) {
    if (ab == NULL || pos < 0 || pos > ab->count || count <= 0) {
        return;
    }
    if (!attrbuf_ensure_extra(ab, count)) {
        return;
    }
    ic_memmove(ab->attrs + pos + count, ab->attrs + pos, (ab->count - pos) * ssizeof(attr_t));
    ab->count += count;
    attrbuf_set_at(ab, pos, count, attr);
}

// note: must allow ab == NULL!
ic_private ssize_t attrbuf_append_n(stringbuf_t* sb, attrbuf_t* ab, const char* s, ssize_t len,
                                    attr_t attr) {
    if (s == NULL || len == 0) {
        return sbuf_len(sb);
    }
    if (ab != NULL) {
        if (!attrbuf_ensure_extra(ab, len)) {
            return sbuf_len(sb);
        }
        attrbuf_set_at(ab, ab->count, len, attr);
    }
    return sbuf_append_n(sb, s, len);
}

ic_private attr_t attrbuf_attr_at(attrbuf_t* ab, ssize_t pos) {
    if (ab == NULL || pos < 0 || pos >= ab->count) {
        return attr_none();
    }
    return ab->attrs[pos];
}

ic_private bool attrbuf_brace_skip_at(attrbuf_t* ab, ssize_t pos) {
    return (ab != NULL && pos >= 0 && pos < ab->count && ab->attrs[pos].brace_skip);
}

ic_private void attrbuf_brace_skip_at_set(attrbuf_t* ab, ssize_t pos) {
    if (ab == NULL || pos < 0 || pos >= ab->count) {
        return;
    }
    ab->attrs[pos].brace_skip = true;
}

ic_private void attrbuf_delete_at(attrbuf_t* ab, ssize_t pos, ssize_t count) {
    if (ab == NULL || pos < 0 || pos > ab->count) {
        return;
    }
    if (pos + count > ab->count) {
        count = ab->count - pos;
    }
    if (count <= 0) {
        return;
    }
    assert(pos + count <= ab->count);
    // ic_memmove counts bytes, not elements.
    ic_memmove(ab->attrs + pos, ab->attrs + pos + count,
               (ab->count - (pos + count)) * ssizeof(attr_t));
    ab->count -= count;
}

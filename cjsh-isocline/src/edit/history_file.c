/*
  history_file.c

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

/* History file encoding, loading, locking, and writing.
   This file is included in history.c. */

static void history_load(history_t* h);
ic_private void history_load_from(history_t* h, const char* fname, long max_entries) {
    if (h == NULL) {
        return;
    }

    history_store_release(h->disk_store);
    h->disk_store = NULL;
    h->disk_lock_gen = 0;
    h->has_disk_lock_gen = false;
    if (h->fname != NULL) {
        mem_free(h->mem, h->fname);
        h->fname = NULL;
    }

    if (fname != NULL) {
#ifndef _WIN32
        // Follow an existing data-file symlink before choosing the lock name.
        // Sessions using aliases must share the target's lock and replacement.
        char* resolved = realpath(fname, NULL);
        h->fname = mem_strdup(h->mem, resolved == NULL ? fname : resolved);
        free(resolved);
#else
        h->fname = mem_strdup(h->mem, fname);
#endif
    }

    if (max_entries == 0) {
        h->max_entries = 0;
    } else if (max_entries < 0) {
        h->max_entries = IC_DEFAULT_HISTORY;
    } else if (max_entries > IC_HISTORY_MAX_ENTRIES) {
        h->max_entries = IC_HISTORY_MAX_ENTRIES;
    } else {
        h->max_entries = max_entries;
    }

    if (!history_is_disabled(h)) {
        history_load(h);
    }
}

static char from_xdigit(int c) {
    if (c >= '0' && c <= '9') {
        return (char)(c - '0');
    }
    if (c >= 'A' && c <= 'F') {
        return (char)(10 + (c - 'A'));
    }
    if (c >= 'a' && c <= 'f') {
        return (char)(10 + (c - 'a'));
    }
    return 0;
}

static char to_xdigit(uint8_t c) {
    static const char k_hex[] = "0123456789ABCDEF";
    return k_hex[c & 0x0F];
}

static bool ic_isxdigit(int c) {
    return ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || (c >= '0' && c <= '9'));
}

typedef enum history_decode_state_e {
    HISTORY_DECODE_TEXT,
    HISTORY_DECODE_ESCAPE,
    HISTORY_DECODE_HEX_HIGH,
    HISTORY_DECODE_HEX_LOW
} history_decode_state_t;

typedef struct history_decoder_s {
    history_decode_state_t state;
    unsigned char high;
} history_decoder_t;

// Both the parser and the public buffer decoder use the same escape rules.
static bool history_decode_byte(history_decoder_t* decoder, unsigned char byte, char* value,
                                bool* emit) {
    *emit = false;
    switch (decoder->state) {
        case HISTORY_DECODE_TEXT:
            if (byte == '\\') {
                decoder->state = HISTORY_DECODE_ESCAPE;
                return true;
            }
            break;
        case HISTORY_DECODE_ESCAPE:
            decoder->state = HISTORY_DECODE_TEXT;
            switch (byte) {
                case 'n':
                    byte = '\n';
                    break;
                case 't':
                    byte = '\t';
                    break;
                case '\\':
                    break;
                case 'r':
                    return true;
                case 'x':
                    decoder->state = HISTORY_DECODE_HEX_HIGH;
                    return true;
                default:
                    return false;
            }
            break;
        case HISTORY_DECODE_HEX_HIGH:
            decoder->high = byte;
            decoder->state = HISTORY_DECODE_HEX_LOW;
            return true;
        case HISTORY_DECODE_HEX_LOW:
            if (!ic_isxdigit(decoder->high) || !ic_isxdigit(byte)) {
                return false;
            }
            byte = (unsigned char)(from_xdigit(decoder->high) * 16 + from_xdigit(byte));
            decoder->state = HISTORY_DECODE_TEXT;
            break;
    }
    *value = (char)byte;
    *emit = true;
    return true;
}

ic_public bool ic_history_decode_entry(const char* encoded, size_t encoded_length, char* decoded,
                                       size_t decoded_capacity, size_t* decoded_length) {
    if (decoded_length != NULL) {
        *decoded_length = 0;
    }
    if (encoded == NULL || decoded == NULL || decoded_capacity <= encoded_length) {
        return false;
    }
    history_decoder_t decoder = {HISTORY_DECODE_TEXT, 0};
    size_t length = 0;
    for (size_t i = 0; i < encoded_length; ++i) {
        char value = 0;
        bool emit = false;
        if (!history_decode_byte(&decoder, (unsigned char)encoded[i], &value, &emit)) {
            return false;
        }
        if (emit) {
            decoded[length++] = value;
        }
    }
    if (decoder.state != HISTORY_DECODE_TEXT) {
        return false;
    }
    decoded[length] = '\0';
    if (decoded_length != NULL) {
        *decoded_length = length;
    }
    return true;
}

typedef struct history_bytebuf_s {
    alloc_t* mem;
    char* data;
    size_t len;
    size_t cap;
} history_bytebuf_t;

static bool history_bytebuf_reserve(history_bytebuf_t* buf, size_t extra) {
    if (extra > SIZE_MAX - buf->len) {
        return false;
    }
    const size_t needed = buf->len + extra;
    if (needed <= buf->cap) {
        return true;
    }
    size_t new_cap = (buf->cap == 0 ? 256 : buf->cap);
    while (new_cap < needed) {
        if (new_cap > SIZE_MAX / 2) {
            new_cap = needed;
            break;
        }
        new_cap *= 2;
    }
    if (new_cap > (size_t)SSIZE_MAX) {
        return false;
    }
    char* next = mem_realloc_tp(buf->mem, char, buf->data, (ssize_t)new_cap);
    if (next == NULL) {
        return false;
    }
    buf->data = next;
    buf->cap = new_cap;
    return true;
}

static bool history_bytebuf_append_n(history_bytebuf_t* buf, const char* s, size_t n) {
    if (n == 0) {
        return true;
    }
    if (!history_bytebuf_reserve(buf, n)) {
        return false;
    }
    memcpy(buf->data + buf->len, s, n);
    buf->len += n;
    return true;
}

static bool history_bytebuf_append_char(history_bytebuf_t* buf, char c) {
    if (!history_bytebuf_reserve(buf, 1)) {
        return false;
    }
    buf->data[buf->len++] = c;
    return true;
}

static bool history_append_encoded_command(history_bytebuf_t* buf, const char* entry) {
    const size_t entry_len = strlen(entry);
    if (entry_len == 0) {
        return history_bytebuf_append_char(buf, '\n');
    }
    // Worst case escapes every byte as \xHH plus trailing newline.
    if (!history_bytebuf_reserve(buf, entry_len * 4 + 1)) {
        return false;
    }
    char* dst = buf->data + buf->len;
    bool wrote_any = false;
    for (size_t i = 0; i < entry_len; ++i) {
        const uint8_t c = (uint8_t)entry[i];
        if (c == '\r') {
            continue;
        }
        wrote_any = true;
        if (c >= ' ' && c <= '~' && c != '\\' && c != '#') {
            *dst++ = (char)c;
        } else if (c == '\\') {
            *dst++ = '\\';
            *dst++ = '\\';
        } else if (c == '\n') {
            *dst++ = '\\';
            *dst++ = 'n';
        } else if (c == '\t') {
            *dst++ = '\\';
            *dst++ = 't';
        } else {
            *dst++ = '\\';
            *dst++ = 'x';
            *dst++ = to_xdigit(c >> 4);
            *dst++ = to_xdigit(c & 0x0F);
        }
    }
    if (wrote_any) {
        *dst++ = '\n';
    }
    buf->len = (size_t)(dst - buf->data);
    return true;
}

static bool history_append_escaped_metadata_value(history_bytebuf_t* buf, const char* value) {
    if (value == NULL || value[0] == '\0') {
        return true;
    }
    const size_t len = strlen(value);
    if (!history_bytebuf_reserve(buf, len * 3)) {
        return false;
    }
    char* dst = buf->data + buf->len;
    for (size_t i = 0; i < len; ++i) {
        const uint8_t c = (uint8_t)value[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            *dst++ = (char)c;
        } else {
            *dst++ = '%';
            *dst++ = to_xdigit(c >> 4);
            *dst++ = to_xdigit(c & 0x0F);
        }
    }
    buf->len = (size_t)(dst - buf->data);
    return true;
}

static bool history_append_record_to_buf(history_bytebuf_t* buf, const history_entry_t* entry) {
    if (entry == NULL || entry->command == NULL) {
        return true;
    }
    if (!history_bytebuf_append_char(buf, '#')) {
        return false;
    }
    for (ssize_t i = 0; i < entry->metadata_count; ++i) {
        const char* key = entry->metadata[i].key;
        if (!history_metadata_key_valid(key)) {
            continue;
        }
        const size_t key_len = strlen(key);
        if (!history_bytebuf_reserve(buf, key_len + 2)) {
            return false;
        }
        buf->data[buf->len++] = ' ';
        memcpy(buf->data + buf->len, key, key_len);
        buf->len += key_len;
        buf->data[buf->len++] = '=';
        if (!history_append_escaped_metadata_value(buf, entry->metadata[i].value)) {
            return false;
        }
    }
    if (!history_bytebuf_append_char(buf, '\n')) {
        return false;
    }
    return history_append_encoded_command(buf, entry->command);
}

static bool history_format_record(alloc_t* mem, const history_entry_t* entry, char** buf_out,
                                  size_t* len_out) {
    history_bytebuf_t buf = {.mem = mem, .data = NULL, .len = 0, .cap = 0};
    if (!history_bytebuf_reserve(&buf, 256) || !history_append_record_to_buf(&buf, entry)) {
        mem_free(mem, buf.data);
        return false;
    }
    *buf_out = buf.data;
    *len_out = buf.len;
    return true;
}

static char* history_metadata_decode_escaped_arena(alloc_t* mem, history_arena_t* arena,
                                                   const char* encoded, size_t len) {
    if (memchr(encoded, '%', len) == NULL) {
        return history_arena_strndup(mem, arena, encoded, len);
    }
    char* out = (char*)history_arena_alloc(mem, arena, len + 1, 1);
    if (out == NULL) {
        return NULL;
    }
    size_t o = 0;
    for (size_t i = 0; i < len; ++i) {
        char c = encoded[i];
        if (c == '%' && i + 2 < len && ic_isxdigit((unsigned char)encoded[i + 1]) &&
            ic_isxdigit((unsigned char)encoded[i + 2])) {
            uint8_t hi = (uint8_t)from_xdigit((unsigned char)encoded[i + 1]);
            uint8_t lo = (uint8_t)from_xdigit((unsigned char)encoded[i + 2]);
            out[o++] = (char)(hi * 16 + lo);
            i += 2;
        } else {
            out[o++] = c;
        }
    }
    out[o] = '\0';
    return out;
}

typedef enum {
    HISTORY_HEADER_INVALID,
    HISTORY_HEADER_VALID,
    HISTORY_HEADER_ERROR
} history_header_t;

static history_header_t history_parse_metadata_header_line_n(alloc_t* mem, history_arena_t* arena,
                                                             history_entry_t* entry,
                                                             const char* line, size_t line_len) {
    if (entry == NULL || line == NULL || line_len == 0) {
        return HISTORY_HEADER_INVALID;
    }

    size_t pos = 1;
    while (pos < line_len && (line[pos] == ' ' || line[pos] == '\t')) {
        pos++;
    }
    if (pos >= line_len || line[pos] == '\n' || line[pos] == '\r') {
        return HISTORY_HEADER_INVALID;
    }

    size_t end = line_len;
    while (end > pos && (line[end - 1] == '\n' || line[end - 1] == '\r')) {
        end--;
    }
    if (memchr(line + pos, '=', end - pos) == NULL) {
        return HISTORY_HEADER_INVALID;
    }

    while (pos < end) {
        while (pos < end && (line[pos] == ' ' || line[pos] == '\t')) {
            pos++;
        }
        if (pos >= end) {
            break;
        }

        const size_t token_start = pos;
        while (pos < end && line[pos] != ' ' && line[pos] != '\t') {
            pos++;
        }
        const size_t token_end = pos;

        const char* eq = (const char*)memchr(line + token_start, '=', token_end - token_start);
        if (eq != NULL) {
            const size_t key_len = (size_t)(eq - (line + token_start));
            const size_t val_start = (size_t)(eq - line) + 1;
            const size_t val_len = token_end - val_start;
            if (key_len > 0 && history_metadata_key_valid_n(line + token_start, key_len)) {
                char* value =
                    history_metadata_decode_escaped_arena(mem, arena, line + val_start, val_len);
                if (value == NULL) {
                    return HISTORY_HEADER_ERROR;
                }
                if (!history_entry_set_metadata_arena(mem, arena, entry, line + token_start,
                                                      key_len, value, true)) {
                    return HISTORY_HEADER_ERROR;
                }
            }
        }
    }
    return HISTORY_HEADER_VALID;
}

// Decode one command line without its trailing newline.
// A malformed escape sets *command to NULL and returns true. An allocation failure returns false.
static bool history_decode_command_line_arena(alloc_t* mem, history_arena_t* arena,
                                              const char* line, size_t line_len, char** command) {
    *command = NULL;
    if (memchr(line, '\\', line_len) == NULL && memchr(line, '\0', line_len) == NULL) {
        // Fast path for plain lines with no escapes and no NUL bytes.
        bool has_content = false;
        bool has_cr = false;
        for (size_t i = 0; i < line_len; ++i) {
            const char c = line[i];
            if (c == '\r') {
                has_cr = true;
                break;
            }
            if (!history_char_is_blank(c)) {
                has_content = true;
            }
        }
        if (!has_cr) {
            *command = has_content ? history_arena_strndup(mem, arena, line, line_len)
                                   : history_arena_strndup(mem, arena, "", 0);
            return *command != NULL;
        }
        *command = history_entry_dup_trimmed_arena(mem, arena, line, (ssize_t)line_len);
        return *command != NULL;
    }

    char stack_buf[512];
    char* tmp = stack_buf;
    if (line_len + 1 > sizeof(stack_buf)) {
        tmp = mem_malloc_tp_n(mem, char, (ssize_t)line_len + 1);
        if (tmp == NULL) {
            return false;
        }
    }

    history_decoder_t decoder = {HISTORY_DECODE_TEXT, 0};
    size_t decoded_len = 0;
    bool valid = true;
    for (size_t i = 0; i < line_len; ++i) {
        char value = 0;
        bool emit = false;
        valid = history_decode_byte(&decoder, (unsigned char)line[i], &value, &emit);
        if (!valid) {
            break;
        }
        if (emit && value != '\0') {
            tmp[decoded_len++] = value;
        }
    }
    if (!valid || decoder.state != HISTORY_DECODE_TEXT) {
        if (tmp != stack_buf) {
            mem_free(mem, tmp);
        }
        return true;
    }
    tmp[decoded_len] = '\0';
    *command = history_entry_dup_trimmed_arena(mem, arena, tmp, (ssize_t)decoded_len);
    if (tmp != stack_buf) {
        mem_free(mem, tmp);
    }
    return *command != NULL;
}

static bool history_read_file_to_buffer(alloc_t* mem, const char* fname, char** buf_out,
                                        size_t* len_out, size_t* cap_out, struct stat* st_out,
                                        bool* has_status_out, bool* missing_out) {
    *buf_out = NULL;
    *len_out = 0;
    *cap_out = 0;
    *has_status_out = false;
    *missing_out = false;

#ifndef _WIN32
    // Open without blocking and check the opened file so a FIFO cannot hang the reader.
    const int fd = open(fname, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) {
            *missing_out = true;
            return true;
        }
        return false;
    }
    struct stat st;
    const int fd_flags = fcntl(fd, F_GETFL);
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || fd_flags == -1 ||
        fcntl(fd, F_SETFL, fd_flags & ~O_NONBLOCK) == -1) {
        (void)close(fd);
        return false;
    }

    size_t cap = (st.st_size > 0 && (uintmax_t)st.st_size < (uintmax_t)SSIZE_MAX - 64)
                     ? (size_t)st.st_size + 1
                     : 4096;
    char* buf = mem_malloc_tp_n(mem, char, (ssize_t)cap);
    if (buf == NULL) {
        (void)close(fd);
        return false;
    }
    size_t len = 0;
    while (true) {
        if (cap - len <= 1) {
            const size_t next_cap = cap < 4096 ? 4096 : cap * 2;
            if (next_cap <= cap || next_cap > (size_t)SSIZE_MAX) {
                mem_free(mem, buf);
                (void)close(fd);
                return false;
            }
            char* resized = mem_realloc_tp(mem, char, buf, (ssize_t)next_cap);
            if (resized == NULL) {
                mem_free(mem, buf);
                (void)close(fd);
                return false;
            }
            buf = resized;
            cap = next_cap;
        }
        const ssize_t nread = read(fd, buf + len, cap - len - 1);
        if (nread < 0) {
            if (errno == EINTR) {
                continue;
            }
            mem_free(mem, buf);
            (void)close(fd);
            return false;
        }
        if (nread == 0) {
            break;
        }
        len += (size_t)nread;
    }
    buf[len] = '\0';

    struct stat final_status;
    *has_status_out = fstat(fd, &final_status) == 0 && history_file_same(&st, &final_status, true);
    *st_out = st;
    const bool close_ok = (close(fd) == 0);
    if (!close_ok) {
        mem_free(mem, buf);
        return false;
    }
    *buf_out = buf;
    *len_out = len;
    *cap_out = cap;
    return true;
#else
    FILE* f = fopen(fname, "rb");
    if (f == NULL) {
        if (errno == ENOENT) {
            *missing_out = true;
            return true;
        }
        return false;
    }
    struct stat st;
    if (fstat(fileno(f), &st) != 0) {
        (void)fclose(f);
        return false;
    }
    size_t cap = (st.st_size > 0 ? (size_t)st.st_size + 1 : 4096);
    char* buf = mem_malloc_tp_n(mem, char, (ssize_t)cap);
    if (buf == NULL) {
        (void)fclose(f);
        return false;
    }
    size_t len = 0;
    while (true) {
        if (cap - len <= 1) {
            const size_t next_cap = cap * 2;
            char* resized = mem_realloc_tp(mem, char, buf, (ssize_t)next_cap);
            if (resized == NULL) {
                mem_free(mem, buf);
                (void)fclose(f);
                return false;
            }
            buf = resized;
            cap = next_cap;
        }
        const size_t nread = fread(buf + len, 1, cap - len - 1, f);
        len += nread;
        if (nread == 0) {
            if (ferror(f)) {
                mem_free(mem, buf);
                (void)fclose(f);
                return false;
            }
            break;
        }
    }
    buf[len] = '\0';
    struct stat final_status;
    *has_status_out =
        fstat(fileno(f), &final_status) == 0 && history_file_same(&st, &final_status, true);
    *st_out = st;
    const bool close_ok = (fclose(f) == 0);
    if (!close_ok) {
        mem_free(mem, buf);
        return false;
    }
    *buf_out = buf;
    *len_out = len;
    *cap_out = cap;
    return true;
#endif
}

static ssize_t history_file_limit(const char* fname);

static bool history_collect_disk_entries(history_t* h, history_store_t** store_out) {
    *store_out = NULL;
    if (h == NULL) {
        return false;
    }
    history_store_t* store = history_store_new(h->mem);
    if (store == NULL) {
        return false;
    }
    if (history_is_disabled(h) || h->fname == NULL) {
        *store_out = store;
        return true;
    }

    char* raw_buf = NULL;
    size_t raw_len = 0;
    size_t raw_cap = 0;
    struct stat st;
    bool has_file_status = false;
    bool missing = false;
    if (!history_read_file_to_buffer(h->mem, h->fname, &raw_buf, &raw_len, &raw_cap, &st,
                                     &has_file_status, &missing)) {
        history_store_release(store);
        return false;
    }
    if (missing) {
        *store_out = store;
        return true;
    }

    store->raw_buf = raw_buf;
    store->raw_len = raw_len;
    store->raw_capacity = raw_cap;
    store->file_status = st;
    store->has_file_status = has_file_status;
#ifndef _WIN32
    store->needs_rewrite = (st.st_mode & 07777) != 0600;
#endif

    // Reserve entries using a rough average of 64 bytes per record to reduce reallocs.
    if (raw_len > 256) {
        ssize_t est = (ssize_t)(raw_len / 64);
        if (est < 16) {
            est = 16;
        }
        if (h->max_entries > 0 && est > h->max_entries + 16) {
            est = h->max_entries + 16;
        }
        if (!history_store_reserve(store, est)) {
            history_store_release(store);
            return false;
        }
    }

    const size_t max_header_length = 64 * 1024;
    size_t pos = 0;
    while (pos < raw_len) {
        const char first = raw_buf[pos];
        if (first == '\n' || first == '\r') {
            store->needs_rewrite = true;
            pos++;
            continue;
        }

        const size_t record_start = pos;
        history_entry_t entry = {0};

        if (first == '#') {
            const char* nl = (const char*)memchr(raw_buf + pos, '\n', raw_len - pos);
            const size_t line_end = (nl != NULL ? (size_t)(nl - raw_buf) + 1 : raw_len);
            const size_t header_len = line_end - pos;
            const char* header_ptr = raw_buf + pos;
            pos = line_end;

            if (header_len == 0 || header_len > max_header_length ||
                memchr(header_ptr, '\0', header_len) != NULL) {
                store->needs_rewrite = true;
                continue;
            }

            const history_header_t parsed = history_parse_metadata_header_line_n(
                h->mem, &store->arena, &entry, header_ptr, header_len);
            if (parsed != HISTORY_HEADER_VALID) {
                if (parsed == HISTORY_HEADER_ERROR) {
                    history_store_release(store);
                    return false;
                }
                store->needs_rewrite = true;
                continue;
            }

            if (pos >= raw_len) {
                store->needs_rewrite = true;
                break;
            }
            if (raw_buf[pos] == '#') {
                store->needs_rewrite = true;
                continue;
            }
        } else {
            store->needs_rewrite = true;
        }

        const char* cmd_nl = (const char*)memchr(raw_buf + pos, '\n', raw_len - pos);
        const size_t cmd_len =
            (cmd_nl != NULL ? (size_t)(cmd_nl - (raw_buf + pos)) : raw_len - pos);
        const size_t next_pos = (cmd_nl != NULL ? (size_t)(cmd_nl - raw_buf) + 1 : raw_len);
        if (cmd_nl == NULL) {
            store->needs_rewrite = true;
        }

        if (!history_decode_command_line_arena(h->mem, &store->arena, raw_buf + pos, cmd_len,
                                               &entry.command)) {
            history_store_release(store);
            return false;
        }
        pos = next_pos;

        if (entry.command == NULL) {
            store->needs_rewrite = true;
            continue;
        }

        if (!history_entry_normalize_metadata(h->mem, &store->arena, &entry,
                                              history_entry_frequency(&entry),
                                              &store->needs_rewrite)) {
            history_store_release(store);
            return false;
        }

        history_entry_refresh_identity_hash(&entry);
        entry.raw_offset = record_start;
        entry.raw_end = pos;

        if (!history_store_append(store, entry)) {
            history_store_release(store);
            return false;
        }
    }

    store->file_records = store->count;
    // Records past the limit of the last writer stay hidden, also for a reader with a larger limit.
    store->file_limit = history_file_limit(h->fname);
    const ssize_t keep =
        (store->file_limit > 0 && (h->max_entries < 0 || store->file_limit < h->max_entries))
            ? store->file_limit
            : h->max_entries;
    history_store_prune(store, keep);
    if (!history_store_remove_duplicates(h, store)) {
        history_store_release(store);
        return false;
    }
    if (history_file_needs_compaction(h, store->file_records, store->count)) {
        store->needs_rewrite = true;
    }

    store->has_raw_slices = !store->needs_rewrite;
    *store_out = store;
    return true;
}

ic_private bool history_matches_directory(const history_t* h, const char* cwd) {
    if (h == NULL || !h->directory_aware) {
        return true;
    }
    if (h->directory == NULL || h->directory[0] != '/' || cwd == NULL || cwd[0] != '/') {
        return false;
    }
    size_t len = strlen(h->directory);
    while (len > 1 && h->directory[len - 1] == '/') {
        len--;
    }
    size_t cwd_len = strlen(cwd);
    while (cwd_len > 1 && cwd[cwd_len - 1] == '/') {
        cwd_len--;
    }
    if (cwd_len == len) {
        return strncmp(cwd, h->directory, len) == 0;
    }
    if (cwd_len > len) {
        return h->directory_subdirs && strncmp(cwd, h->directory, len) == 0 &&
               (len == 1 || cwd[len] == '/');
    }
    return h->directory_parents && strncmp(h->directory, cwd, cwd_len) == 0 &&
           (cwd_len == 1 || h->directory[cwd_len] == '/');
}

static void history_persistence_error(history_t* h) {
    if (!h->persistence_failed) {
        (void)fputs("isocline: history storage unavailable\n", stderr);
        h->persistence_failed = true;
    }
}

// The lock has a stable inode across replacements of the data file. Readers
// need no lock: opening the data file sees either complete committed snapshot.
static int history_lock(history_t* h) {
    if (history_is_disabled(h) || h->fname == NULL) {
        return -1;
    }
#ifndef _WIN32
    const size_t len = strlen(h->fname) + 6;
    char* path = mem_malloc_tp_n(h->mem, char, (ssize_t)len);
    if (path == NULL) {
        return -1;
    }
    const int written = snprintf(path, len, "%s.lock", h->fname);
    if (written < 0 || (size_t)written >= len) {
        mem_free(h->mem, path);
        return -1;
    }
    const int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    mem_free(h->mem, path);
    if (fd >= 0) {
        struct stat st;
        if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid()) {
            int result;
            do {
                result = flock(fd, LOCK_EX);
            } while (result != 0 && errno == EINTR);
            if (result == 0) {
                return fd;
            }
        }
        close(fd);
    }
    history_persistence_error(h);
    return -1;
#else
    return 0;
#endif
}

static void history_unlock(int fd) {
#ifndef _WIN32
    if (fd >= 0) {
        close(fd);
    }
#else
    ic_unused(fd);
#endif
}

static uint64_t history_lock_read_gen(int lock_fd) {
#ifndef _WIN32
    uint64_t gen = 0;
    if (lock_fd >= 0 && pread(lock_fd, &gen, sizeof(gen), 0) == (ssize_t)sizeof(gen)) {
        return gen;
    }
#else
    ic_unused(lock_fd);
#endif
    return 0;
}

// The lock file holds {generation, limit, generation}. The limit is the number of newest records
// that readers keep. It is valid only while both generations match: an older writer that does
// not record the limit changes only the first generation.
static uint64_t history_lock_bump_gen(int lock_fd, ssize_t limit) {
#ifndef _WIN32
    const uint64_t gen = history_lock_read_gen(lock_fd) + 1;
    const uint64_t words[3] = {gen, limit > 0 ? (uint64_t)limit : 0, gen};
    if (lock_fd >= 0) {
        (void)pwrite(lock_fd, words, sizeof(words), 0);
    }
    return gen;
#else
    ic_unused(lock_fd);
    ic_unused(limit);
    return 0;
#endif
}

#ifndef _WIN32
static ssize_t history_lock_read_limit(int lock_fd) {
    uint64_t words[3] = {0, 0, 0};
    if (lock_fd >= 0 && pread(lock_fd, words, sizeof(words), 0) == (ssize_t)sizeof(words) &&
        words[0] == words[2] && words[1] > 0 && words[1] <= (uint64_t)SSIZE_MAX) {
        return (ssize_t)words[1];
    }
    return -1;
}
#endif

// Return the limit that the last writer of `fname` recorded, or -1 when it is unknown.
static ssize_t history_file_limit(const char* fname) {
#ifndef _WIN32
    char path[PATH_MAX + 8];
    const int written = snprintf(path, sizeof(path), "%s.lock", fname);
    const int fd = (written < 0 || (size_t)written >= sizeof(path))
                       ? -1
                       : open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    const ssize_t limit = history_lock_read_limit(fd);
    if (fd >= 0) {
        (void)close(fd);
    }
    return limit;
#else
    ic_unused(fname);
    return -1;
#endif
}

ic_public long ic_history_file_limit(const char* fname) {
    if (fname == NULL) {
        return -1;
    }
#ifndef _WIN32
    // Use the lock of the symlink target, as history_load_from() does.
    char* resolved = realpath(fname, NULL);
    const ssize_t limit = history_file_limit(resolved == NULL ? fname : resolved);
    free(resolved);
#else
    const ssize_t limit = history_file_limit(fname);
#endif
    return (long)limit;
}

#ifndef _WIN32
static bool history_write_fd_all(int fd, const char* data, size_t len) {
    size_t written = 0;
    while (written < len) {
        const ssize_t n = write(fd, data + written, len - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        written += (size_t)n;
    }
    return true;
}
#endif

static bool history_append_single_entry(history_t* h, history_store_t* store,
                                        history_entry_t* new_entry, const char* record_buf,
                                        size_t record_len, bool* appended_out) {
    *appended_out = false;
#ifdef _WIN32
    ic_unused(h);
    ic_unused(store);
    ic_unused(new_entry);
    ic_unused(record_buf);
    ic_unused(record_len);
    return true;
#else
    if (h == NULL || h->fname == NULL || store == NULL || record_buf == NULL || record_len == 0) {
        return true;
    }
    if ((store->file_status.st_mode & 07777) != 0600) {
        return true;
    }
    if (new_entry->command != NULL && strchr(new_entry->command, '\r') != NULL) {
        return true;
    }

    // Pre-reserve in-memory cache buffers before mutating the file on disk.
    const size_t old_len = store->raw_len;
    const size_t needed = old_len + record_len + 1;
    if (needed > store->raw_capacity) {
        size_t new_cap = store->raw_capacity == 0 ? 4096 : store->raw_capacity;
        while (new_cap < needed) {
            new_cap *= 2;
        }
        char* resized = mem_realloc_tp(h->mem, char, store->raw_buf, (ssize_t)new_cap);
        if (resized == NULL) {
            return false;
        }
        store->raw_buf = resized;
        store->raw_capacity = new_cap;
    }
    if (!history_store_reserve(store, store->count + 1)) {
        return false;
    }

    const int fd = open(h->fname, O_WRONLY | O_APPEND | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        return true;
    }
    struct stat opened_status;
    if (fstat(fd, &opened_status) != 0 ||
        !history_file_same(&store->file_status, &opened_status, true)) {
        (void)close(fd);
        return true;
    }

    // Write the small formatted record in one syscall under the file lock.
    const ssize_t wrote = write(fd, record_buf, record_len);
    if (wrote != (ssize_t)record_len) {
        (void)close(fd);
        return true;
    }
    if (fsync(fd) != 0) {
        (void)close(fd);
        return false;
    }

    struct stat after_status;
    const bool have_after = (fstat(fd, &after_status) == 0);
    if (close(fd) != 0) {
        return false;
    }

    *appended_out = true;

    struct stat current;
    if (have_after && stat(h->fname, &current) == 0 &&
        history_file_same(&after_status, &current, false)) {
        memcpy(store->raw_buf + old_len, record_buf, record_len);
        store->raw_len = old_len + record_len;
        store->raw_buf[store->raw_len] = '\0';

        new_entry->raw_offset = old_len;
        new_entry->raw_end = store->raw_len;
        store->entries[store->count++] = *new_entry;
        store->file_records++;
        store->file_limit = h->max_entries;
        history_store_prune_to_max(h, store);
        store->file_status = current;
        store->has_file_status = true;
        store->needs_rewrite = false;
        store->has_raw_slices = true;
        history_set_disk_store(h, store);
        return true;
    }

    history_store_release(store);
    return true;
#endif
}

static bool history_serialize_store(history_t* h, history_store_t* store, history_bytebuf_t* out,
                                    bool* cache_result) {
    out->mem = h->mem;
    out->data = NULL;
    out->len = 0;
    out->cap = 0;

    size_t estimated = store->raw_len > 0 ? store->raw_len + 256 : (size_t)store->count * 64 + 64;
    if (estimated < 256) {
        estimated = 256;
    }
    if (!history_bytebuf_reserve(out, estimated)) {
        return false;
    }

    const bool reuse_raw = store->has_raw_slices && store->raw_buf != NULL;
    ssize_t i = 0;
    while (i < store->count) {
        history_entry_t* entry = &store->entries[i];
        if (reuse_raw && entry->raw_end > entry->raw_offset && entry->raw_end <= store->raw_len) {
            // Coalesce contiguous untouched records into a single memcpy.
            const size_t run_start = entry->raw_offset;
            size_t run_end = entry->raw_end;
            ssize_t j = i + 1;
            while (j < store->count) {
                const history_entry_t* next = &store->entries[j];
                if (next->raw_end > next->raw_offset && next->raw_offset == run_end &&
                    next->raw_end <= store->raw_len) {
                    run_end = next->raw_end;
                    j++;
                } else {
                    break;
                }
            }
            const size_t dst_base = out->len;
            const size_t chunk_len = run_end - run_start;
            if (!history_bytebuf_append_n(out, store->raw_buf + run_start, chunk_len)) {
                mem_free(h->mem, out->data);
                out->data = NULL;
                return false;
            }
            for (ssize_t k = i; k < j; ++k) {
                const size_t rel_start = store->entries[k].raw_offset - run_start;
                const size_t rel_end = store->entries[k].raw_end - run_start;
                store->entries[k].raw_offset = dst_base + rel_start;
                store->entries[k].raw_end = dst_base + rel_end;
            }
            i = j;
            continue;
        }

        // The serializer removes carriage returns from commands.
        if (*cache_result && entry->command != NULL && strchr(entry->command, '\r') != NULL) {
            *cache_result = false;
        }
        const size_t rec_start = out->len;
        if (!history_append_record_to_buf(out, entry)) {
            mem_free(h->mem, out->data);
            out->data = NULL;
            return false;
        }
        entry->raw_offset = rec_start;
        entry->raw_end = out->len;
        i++;
    }

    if (!history_bytebuf_reserve(out, 1)) {
        mem_free(h->mem, out->data);
        out->data = NULL;
        return false;
    }
    out->data[out->len] = '\0';
    return true;
}

static bool history_write_store(history_t* h, history_store_t* store, bool cache_result) {
    if (h == NULL || h->fname == NULL || store == NULL) {
        return false;
    }

    history_bytebuf_t out = {0};
    if (!history_serialize_store(h, store, &out, &cache_result)) {
        return false;
    }

    const size_t len = strlen(h->fname) + 12;
    char* temporary = mem_malloc_tp_n(h->mem, char, (ssize_t)len);
    if (temporary == NULL) {
        mem_free(h->mem, out.data);
        return false;
    }
    const int written = snprintf(temporary, len, "%s.tmp.XXXXXX", h->fname);
    if (written < 0 || (size_t)written >= len) {
        mem_free(h->mem, out.data);
        mem_free(h->mem, temporary);
        return false;
    }

    bool ok = false;
    struct stat written_status;
    bool have_written_status = false;

#ifndef _WIN32
    int fd = mkstemp(temporary);
    if (fd >= 0) {
        ok = history_write_fd_all(fd, out.data, out.len);
        if (ok && fsync(fd) != 0) {
            ok = false;
        }
        if (ok && cache_result && fstat(fd, &written_status) == 0) {
            have_written_status = true;
        }
        if (close(fd) != 0) {
            ok = false;
        }
    }
#else
    FILE* f = NULL;
    if (_mktemp_s(temporary, len) == 0) {
        f = fopen(temporary, "wb");
    }
    if (f != NULL) {
        ok = (out.len == 0 || fwrite(out.data, 1, out.len, f) == out.len);
        if (ok && fflush(f) != 0) {
            ok = false;
        }
        if (fclose(f) != 0) {
            ok = false;
        }
        if (ok && cache_result && stat(temporary, &written_status) == 0) {
            have_written_status = true;
        }
    }
#endif

    const bool can_cache = ok && cache_result && have_written_status;
    if (ok) {
#ifndef _WIN32
        ok = rename(temporary, h->fname) == 0;
#else
        ok = MoveFileExA(temporary, h->fname, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) !=
             0;
#endif
    }
    if (!ok) {
        (void)remove(temporary);
        mem_free(h->mem, out.data);
        history_persistence_error(h);
    } else if (can_cache) {
        // Rename can change ctime. The file must still match the temporary file inode.
        struct stat current;
        if (stat(h->fname, &current) == 0 && history_file_same(&written_status, &current, false)) {
            mem_free(h->mem, store->raw_buf);
            store->raw_buf = out.data;
            store->raw_len = out.len;
            store->raw_capacity = out.cap;
            store->has_raw_slices = true;
            store->file_status = current;
            store->has_file_status = true;
            store->needs_rewrite = false;
            store->file_records = store->count;
            store->file_limit = h->max_entries;
            history_set_disk_store(h, history_store_retain(store));
        } else {
            mem_free(h->mem, out.data);
        }
    } else {
        mem_free(h->mem, out.data);
    }
    mem_free(h->mem, temporary);
    return ok;
}

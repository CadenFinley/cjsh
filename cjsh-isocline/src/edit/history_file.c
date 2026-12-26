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
static bool history_set_filename(history_t* h, const char* fname) {
#ifndef _WIN32
    // Follow an existing data-file symlink before choosing the lock name.
    // Sessions using aliases must share the target's lock and replacement.
    char* resolved = realpath(fname, NULL);
    h->fname = mem_strdup(h->mem, resolved == NULL ? fname : resolved);
    free(resolved);
#else
    h->fname = mem_strdup(h->mem, fname);
#endif
    return h->fname != NULL;
}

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
        (void)history_set_filename(h, fname);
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

// Find records in file data. A record is a line that is not empty and does not start with '#'.
typedef struct history_scan_s {
    bool in_line;
    bool is_record;
    bool stopped;
    ssize_t count;
    ssize_t stop;  // Stop after this many records. Zero reads all data.
    size_t stop_offset;
} history_scan_t;

static bool history_scan_data(void* arg, const char* data, size_t len, size_t offset) {
    history_scan_t* scan = (history_scan_t*)arg;
    size_t i = 0;
    while (i < len) {
        if (!scan->in_line) {
            if (data[i] == '\r') {
                i++;
                continue;
            }
            scan->is_record = data[i] != '#' && data[i] != '\n';
            scan->count += scan->is_record ? 1 : 0;
            scan->in_line = true;
        }
        const char* nl = (const char*)memchr(data + i, '\n', len - i);
        if (nl == NULL) {
            break;
        }
        i = (size_t)(nl - data) + 1;
        scan->in_line = false;
        if (scan->is_record && scan->count == scan->stop) {
            scan->stopped = true;
            scan->stop_offset = offset + i;
            return false;
        }
    }
    return true;
}

// Move the newest `want` records to the start of a buffer that holds the end of the file.
// Return false when the buffer holds too few records.
static bool history_trim_to_newest(char* buf, size_t* len, size_t* start, ssize_t want) {
    const char* nl = (const char*)memchr(buf, '\n', *len);
    if (nl == NULL) {
        return false;
    }
    const size_t first = (size_t)(nl - buf) + 1;
    history_scan_t scan = {0};
    (void)history_scan_data(&scan, buf + first, *len - first, 0);
    // One more record shows where the header of the oldest wanted record starts.
    if (scan.count <= want) {
        return false;
    }
    history_scan_t skip = {.stop = scan.count - want};
    (void)history_scan_data(&skip, buf + first, *len - first, first);
    *len -= skip.stop_offset;
    *start += skip.stop_offset;
    memmove(buf, buf + skip.stop_offset, *len);
    return true;
}

// Read the end of the file that holds the newest `want` records, or the full file when `want` is
// negative. *start_out is the file offset of the buffer.
static bool history_read_file_to_buffer(alloc_t* mem, const char* fname, ssize_t want,
                                        char** buf_out, size_t* len_out, size_t* start_out,
                                        struct stat* st_out, bool* has_status_out,
                                        bool* missing_out) {
    *buf_out = NULL;
    *len_out = 0;
    *start_out = 0;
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

    const size_t size =
        (st.st_size > 0 && (uintmax_t)st.st_size < (uintmax_t)SSIZE_MAX) ? (size_t)st.st_size : 0;
    size_t span = (want < 0 || (size_t)want > size / 128) ? size : (size_t)want * 128;
    if (span < 65536) {
        span = size < 65536 ? size : 65536;
    }
    char* buf = NULL;
    size_t len = 0;
    size_t start = 0;
    while (true) {
        buf = mem_malloc_tp_n(mem, char, (ssize_t)span + 1);
        if (buf == NULL) {
            (void)close(fd);
            return false;
        }
        start = size - span;
        len = 0;
        while (len < span) {
            const ssize_t nread = pread(fd, buf + len, span - len, (off_t)(start + len));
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
        if (start == 0 || history_trim_to_newest(buf, &len, &start, want)) {
            break;
        }
        mem_free(mem, buf);
        span = span > size / 2 ? size : span * 2;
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
    *start_out = start;
    return true;
#else
    ic_unused(want);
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
    return true;
#endif
}

static void history_read_lock_info(const char* fname, const struct stat* status, ssize_t* limit,
                                   ssize_t* records);

// Bash writes a comment line with the time in seconds before each command.
static bool history_is_epoch_line(const char* line, size_t len) {
    size_t i = 1;
    while (i < len && line[i] >= '0' && line[i] <= '9') {
        i++;
    }
    return i > 1 && (i == len || line[i] == '\n' || line[i] == '\r');
}

// history_blank_omitted() writes this line in place of a removed record.
static bool history_is_blank_line(const char* line, size_t len) {
    size_t i = 1;
    while (i < len && line[i] == ' ') {
        i++;
    }
    return i > 1 && i + 1 == len && line[i] == '\n';
}

// Parse the records in `buf`. All parts that are not removed stay in the file, also when they are
// malformed or come from another shell.
static bool history_parse_records(history_t* h, history_store_t* store, const char* buf,
                                  size_t len) {
    const size_t max_header_length = 64 * 1024;
    size_t pos = 0;
    while (pos < len) {
        const char first = buf[pos];
        if (first == '\n' || first == '\r') {
            pos++;
            continue;
        }

        const size_t record_start = pos;
        history_entry_t entry = {0};
        entry.foreign = true;

        if (first == '#') {
            const char* line = buf + pos;
            const char* nl = (const char*)memchr(line, '\n', len - pos);
            const size_t line_len = nl != NULL ? (size_t)(nl - line) + 1 : len - pos;
            pos += line_len;

            if (history_is_blank_line(line, line_len)) {
                if (!history_store_omit(store, store->window_start + record_start,
                                        store->window_start + pos, true)) {
                    return false;
                }
                continue;
            }
            if (line_len > max_header_length || memchr(line, '\0', line_len) != NULL) {
                continue;
            }
            if (history_is_epoch_line(line, line_len)) {
                const size_t digits = strspn(line + 1, "0123456789");
                char* timestamp = history_arena_strndup(h->mem, &store->arena, line + 1, digits);
                if (timestamp == NULL ||
                    !history_entry_set_metadata_arena(
                        h->mem, &store->arena, &entry, k_history_timestamp_key,
                        sizeof(k_history_timestamp_key) - 1, timestamp, true)) {
                    return false;
                }
            } else {
                const history_header_t parsed = history_parse_metadata_header_line_n(
                    h->mem, &store->arena, &entry, line, line_len);
                if (parsed == HISTORY_HEADER_ERROR) {
                    return false;
                }
                if (parsed == HISTORY_HEADER_INVALID) {
                    continue;
                }
                entry.foreign = false;
            }
            if (pos >= len) {
                break;
            }
            if (buf[pos] == '#') {
                continue;
            }
        }

        const char* line = buf + pos;
        const char* nl = (const char*)memchr(line, '\n', len - pos);
        const size_t line_len = nl != NULL ? (size_t)(nl - line) : len - pos;
        pos += line_len + (nl != NULL ? 1 : 0);
        entry.counted = strspn(line, "\r") < line_len;
        store->window_records += entry.counted ? 1 : 0;

        if (!history_decode_command_line_arena(h->mem, &store->arena, line, line_len,
                                               &entry.command)) {
            return false;
        }
        if (entry.command == NULL) {
            continue;
        }

        history_entry_refresh_identity_hash(&entry);
        entry.raw_offset = store->window_start + record_start;
        entry.raw_end = store->window_start + pos;
        if (!history_store_append(store, entry)) {
            return false;
        }
    }
    return true;
}

// Load the newest `want` records, or the full file when `want` is negative.
static bool history_load_records(history_t* h, history_store_t* store, ssize_t want) {
    char* buf = NULL;
    size_t len = 0;
    bool missing = false;
    if (!history_read_file_to_buffer(h->mem, h->fname, want, &buf, &len, &store->window_start,
                                     &store->file_status, &store->has_file_status, &missing)) {
        return false;
    }
    if (missing) {
        return true;
    }

    store->file_exists = true;
    store->loaded_bytes = len;
    store->missing_newline = len > 0 && buf[len - 1] != '\n';
    store->needs_rewrite = store->missing_newline;
#ifndef _WIN32
    store->needs_rewrite = store->needs_rewrite || (store->file_status.st_mode & 07777) != 0600;
#endif

    // Reserve entries using a rough average of 64 bytes per record to reduce reallocs.
    bool ok = true;
    if (len > 256) {
        ssize_t est = (ssize_t)(len / 64);
        if (est < 16) {
            est = 16;
        }
        if (h->max_entries > 0 && est > h->max_entries + 16) {
            est = h->max_entries + 16;
        }
        ok = history_store_reserve(store, est);
    }
    ok = ok && history_parse_records(h, store, buf, len);
    mem_free(h->mem, buf);
    return ok;
}

static bool history_collect_disk_entries(history_t* h, history_store_t** store_out) {
    *store_out = NULL;
    if (h == NULL) {
        return false;
    }
    history_store_t* store = NULL;
    ssize_t want = h->max_entries;
    while (true) {
        store = history_store_new(h->mem);
        if (store == NULL) {
            return false;
        }
        if (history_is_disabled(h) || h->fname == NULL) {
            *store_out = store;
            return true;
        }
        if (!history_load_records(h, store, want)) {
            history_store_release(store);
            return false;
        }
        if (!store->file_exists) {
            *store_out = store;
            return true;
        }
        if (store->window_start == 0 || store->count >= h->max_entries) {
            break;
        }
        // Some records do not decode. Load more of the file to get enough entries.
        want += 2 * (h->max_entries - store->count);
        history_store_release(store);
    }

    history_read_lock_info(h->fname, &store->file_status, &store->file_limit, &store->file_records);
    if (store->window_start == 0) {
        store->file_records = store->window_records;
    }
    // Records past the limit of the last writer stay hidden, also for a reader with a larger limit.
    const ssize_t keep =
        (store->file_limit > 0 && (h->max_entries < 0 || store->file_limit < h->max_entries))
            ? store->file_limit
            : h->max_entries;
    history_store_prune(store, keep);
    if (!history_store_remove_duplicates(h, store)) {
        history_store_release(store);
        return false;
    }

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
    if (h->file_changed) {
        // Another program changes the file too often. The next command can succeed.
        (void)fputs("isocline: history file is busy, the change was not saved\n", stderr);
        return;
    }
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

static uint64_t history_file_mtime(const struct stat* status) {
#if defined(__APPLE__)
    const long nanoseconds = status->st_mtimespec.tv_nsec;
#elif !defined(_WIN32)
    const long nanoseconds = status->st_mtim.tv_nsec;
#else
    const long nanoseconds = 0;
#endif
    return (uint64_t)status->st_mtime * 1000000000U + (uint64_t)nanoseconds;
}

// The lock file holds {generation, limit, generation, size, time, records + 1}. The limit is the
// number of newest records that readers keep, and zero stands for no limit or no count. The words
// are valid only while both generations match, and while the size and the modification time match
// the history file. A shell that does not know these words changes only the first generation or the
// history file, so its records are not hidden.
#define IC_HISTORY_LOCK_WORDS (6)

// Record the state of the file after a transaction.
static void history_lock_commit(history_t* h, int lock_fd) {
#ifndef _WIN32
    const uint64_t gen = history_lock_read_gen(lock_fd) + 1;
    uint64_t words[IC_HISTORY_LOCK_WORDS] = {gen, 0, gen, 0, 0, 0};
    const history_store_t* store = h->disk_store;
    if (store != NULL && store->has_file_status) {
        words[1] = store->file_limit > 0 ? (uint64_t)store->file_limit : 0;
        words[3] = (uint64_t)store->file_status.st_size;
        words[4] = history_file_mtime(&store->file_status);
        words[5] = store->file_records >= 0 ? (uint64_t)store->file_records + 1 : 0;
    }
    (void)pwrite(lock_fd, words, sizeof(words), 0);
    h->disk_lock_gen = gen;
#else
    ic_unused(lock_fd);
    h->disk_lock_gen = 0;
#endif
    h->has_disk_lock_gen = true;
}

// Read the limit and the number of records that the last writer of `fname` recorded. Each value
// is -1 when it is unknown.
static void history_read_lock_info(const char* fname, const struct stat* status, ssize_t* limit,
                                   ssize_t* records) {
    *limit = -1;
    *records = -1;
#ifndef _WIN32
    char path[PATH_MAX + 8];
    const int written = snprintf(path, sizeof(path), "%s.lock", fname);
    if (written < 0 || (size_t)written >= sizeof(path)) {
        return;
    }
    const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        return;
    }
    uint64_t words[IC_HISTORY_LOCK_WORDS] = {0};
    if (pread(fd, words, sizeof(words), 0) == (ssize_t)sizeof(words) && words[0] == words[2] &&
        words[3] == (uint64_t)status->st_size && words[4] == history_file_mtime(status)) {
        if (words[1] > 0 && words[1] <= (uint64_t)SSIZE_MAX) {
            *limit = (ssize_t)words[1];
        }
        if (words[5] > 0 && words[5] <= (uint64_t)SSIZE_MAX) {
            *records = (ssize_t)words[5] - 1;
        }
    }
    (void)close(fd);
#else
    ic_unused(fname);
    ic_unused(status);
#endif
}

// Lock the file. Drop the cached entries when another session changed the file.
static int history_begin_transaction(history_t* h) {
    h->file_changed = false;
    const int fd = history_lock(h);
    if (fd >= 0 && (!h->has_disk_lock_gen || history_lock_read_gen(fd) != h->disk_lock_gen)) {
        // The generation finds a change that keeps the size, the inode, and the time of the file.
        history_store_release(h->disk_store);
        h->disk_store = NULL;
    }
    return fd;
}

// Bash does not use the lock, so the file can change during a transaction. Return true when the
// caller must load the file again and repeat the transaction. After the last attempt,
// `file_changed` stays set.
static bool history_retry_transaction(history_t* h, int* attempts) {
    history_store_release(h->disk_store);
    h->disk_store = NULL;
    if (!h->file_changed || ++*attempts >= IC_HISTORY_WRITE_ATTEMPTS) {
        return false;
    }
    h->file_changed = false;
    return true;
}

static void history_end_transaction(history_t* h, int fd, bool ok) {
    if (ok) {
        history_lock_commit(h, fd);
    } else {
        history_persistence_error(h);
    }
    history_unlock(fd);
}

ic_public long ic_history_file_limit(const char* fname) {
    struct stat status;
    if (fname == NULL || stat(fname, &status) != 0) {
        return -1;
    }
    ssize_t limit = -1;
    ssize_t records = -1;
#ifndef _WIN32
    // Use the lock of the symlink target, as history_load_from() does.
    char* resolved = realpath(fname, NULL);
    history_read_lock_info(resolved == NULL ? fname : resolved, &status, &limit, &records);
    free(resolved);
#endif
    return (long)limit;
}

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

    // Reserve the entry before mutating the file on disk.
    if (!history_store_reserve(store, store->count + 1)) {
        return false;
    }

    const int fd = open(h->fname, O_RDWR | O_APPEND | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        return true;
    }
    struct stat opened_status;
    if (fstat(fd, &opened_status) != 0) {
        (void)close(fd);
        return true;
    }
    const size_t old_len = (size_t)opened_status.st_size;
    const bool unchanged = history_file_same(&store->file_status, &opened_status, true);
    if (!unchanged) {
        // An append is still correct when other programs only added complete lines.
        char last = '\0';
        if (opened_status.st_dev != store->file_status.st_dev ||
            opened_status.st_ino != store->file_status.st_ino ||
            opened_status.st_mode != store->file_status.st_mode ||
            opened_status.st_size <= store->file_status.st_size ||
            pread(fd, &last, 1, opened_status.st_size - 1) != 1 || last != '\n') {
            h->file_changed = true;
            (void)close(fd);
            return false;
        }
    }

    // Write the small formatted record in one syscall under the file lock.
    const ssize_t wrote = write(fd, record_buf, record_len);
    if (wrote != (ssize_t)record_len) {
        // Remove a partial record, unless another program also wrote to the file.
        if (wrote > 0 && fstat(fd, &opened_status) == 0 &&
            (size_t)opened_status.st_size == old_len + (size_t)wrote) {
            (void)!ftruncate(fd, (off_t)old_len);
        }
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

    // When another program wrote to the file before the append, the store does not have its records
    // or the place of the new record. The next reader then loads the file again.
    struct stat current;
    if (unchanged && have_after && (size_t)after_status.st_size == old_len + record_len &&
        stat(h->fname, &current) == 0 && history_file_same(&after_status, &current, false)) {
        new_entry->raw_offset = old_len;
        new_entry->raw_end = old_len + record_len;
        new_entry->counted = new_entry->command != NULL && new_entry->command[0] != '\0';
        store->entries[store->count++] = *new_entry;
        store->window_records += new_entry->counted ? 1 : 0;
        if (store->file_records >= 0) {
            store->file_records += new_entry->counted ? 1 : 0;
        }
        store->file_limit = history_session_limit(h);
        store->loaded_bytes += record_len;
        store->file_status = current;
        store->has_file_status = true;
        history_store_prune_to_max(h, store);
        if (!history_store_has_removals(store) || history_blank_omitted(h, store)) {
            store->mutations_since_compact++;
            history_set_disk_store(h, store);
            return true;
        }
    }

    history_store_release(store);
    return true;
#endif
}

#ifndef _WIN32
#define history_fseek(file, offset) fseeko((file), (off_t)(offset), SEEK_SET)
#else
#define history_fseek(file, offset) _fseeki64((file), (__int64)(offset), SEEK_SET)
#endif

// Return true when the file is still the file that the store describes.
static bool history_file_unchanged(history_t* h, const history_store_t* store) {
    if (store->replace_file) {
        return true;
    }
    struct stat current;
    const bool exists = stat(h->fname, &current) == 0;
    const bool unchanged = exists ? store->file_exists && store->has_file_status &&
                                        history_file_same(&store->file_status, &current, true)
                                  : !store->file_exists && errno == ENOENT;
    if (!unchanged) {
        h->file_changed = true;
    }
    return unchanged;
}

static FILE* history_open_file(history_t* h, const history_store_t* store) {
    if (!history_file_unchanged(h, store)) {
        return NULL;
    }
#ifndef _WIN32
    const int fd = open(h->fname, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    FILE* file = fd >= 0 ? fdopen(fd, "rb") : NULL;
    if (file == NULL && fd >= 0) {
        (void)close(fd);
    }
#else
    FILE* file = fopen(h->fname, "rb");
#endif
    return file;
}

static int history_compare_ranges(const void* a, const void* b) {
    const history_range_t* lhs = (const history_range_t*)a;
    const history_range_t* rhs = (const history_range_t*)b;
    return (lhs->start > rhs->start) - (lhs->start < rhs->start);
}

typedef bool(history_data_fun_t)(void* arg, const char* data, size_t len, size_t offset);

// Pass the file data in [from, to) to the visitor in small parts, without the omitted ranges.
// The omitted ranges must be in order. The visitor returns false to stop.
static bool history_visit_file(FILE* file, const history_store_t* store, size_t from, size_t to,
                               history_data_fun_t* visitor, void* arg) {
    char data[16384];
    size_t pos = from;
    ssize_t next = 0;
    while (pos < to) {
        while (next < store->omitted_count && store->omitted[next].end <= pos) {
            next++;
        }
        size_t end = to;
        if (next < store->omitted_count && store->omitted[next].start < to) {
            if (store->omitted[next].start <= pos) {
                pos = store->omitted[next].end;
                continue;
            }
            end = store->omitted[next].start;
        }
        if (history_fseek(file, pos) != 0) {
            return false;
        }
        while (pos < end) {
            const size_t wanted = end - pos < sizeof(data) ? end - pos : sizeof(data);
            if (fread(data, 1, wanted, file) != wanted) {
                return false;
            }
            if (!visitor(arg, data, wanted, pos)) {
                return true;
            }
            pos += wanted;
        }
    }
    return true;
}

// Count the records in the file when the count is unknown.
static bool history_count_file(history_t* h, history_store_t* store) {
    if (store->file_records >= 0) {
        return true;
    }
    if (!store->file_exists) {
        store->file_records = 0;
        return true;
    }
    FILE* file = history_open_file(h, store);
    if (file == NULL) {
        return false;
    }
    history_scan_t scan = {0};
    // The store removes only records that it loaded, so no range is omitted in this part.
    const bool ok =
        history_visit_file(file, store, 0, store->window_start, history_scan_data, &scan);
    (void)fclose(file);
    if (ok) {
        store->file_records = scan.count + store->window_records;
    }
    return ok;
}

static ssize_t history_count_past_limit(const history_store_t* store, ssize_t keep,
                                        ssize_t unsaved) {
    const ssize_t hidden = history_hidden_records(store);
    const ssize_t excess = keep < 0 ? 0 : store->file_records + unsaved - keep;
    return excess > hidden ? excess : hidden;
}

// Find the offset of the oldest record to keep, when the file must hold at most `keep` records
// together with the `unsaved` entries.
static bool history_find_first_kept(history_t* h, history_store_t* store, FILE* file, ssize_t keep,
                                    ssize_t unsaved, size_t* offset) {
    *offset = 0;
    if (file == NULL || (keep < 0 && store->file_limit <= 0)) {
        return true;
    }
    if (!history_count_file(h, store)) {
        return false;
    }
    const size_t size = (size_t)store->file_status.st_size;
    ssize_t discard = history_count_past_limit(store, keep, unsaved);
    if (discard <= 0) {
        return true;
    }
    // The lock file can give a wrong count, so count again before the removal of records.
    history_scan_t all = {0};
    if (!history_visit_file(file, store, 0, size, history_scan_data, &all)) {
        return false;
    }
    store->file_records = all.count;
    discard = history_count_past_limit(store, keep, unsaved);
    if (discard <= 0) {
        return true;
    }
    history_scan_t scan = {.stop = discard};
    if (!history_visit_file(file, store, 0, size, history_scan_data, &scan)) {
        return false;
    }
    *offset = scan.stopped && keep != 0 ? scan.stop_offset : size;
    store->file_records -= scan.count;
    return true;
}

// Return true when a removal must not replace the file. A copy of a large file is slow. Another
// shell can open the old file before a rename and write to it later, which loses its record.
static bool history_can_blank(const history_store_t* store) {
    if (store->file_status.st_size > IC_HISTORY_BLANK_FILE_SIZE) {
        return true;
    }
    for (ssize_t i = store->count - 1; i >= 0; --i) {
        if (store->entries[i].foreign) {
            return true;
        }
    }
    return false;
}

// Replace the removed records with comment lines of the same size. This change does not move the
// other records.
static bool history_blank_omitted(history_t* h, history_store_t* store) {
#ifdef _WIN32
    ic_unused(h);
    ic_unused(store);
    return false;
#else
    if (store->needs_rewrite || !history_can_blank(store) || !history_file_unchanged(h, store)) {
        return false;
    }
    const int fd = open(h->fname, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        return false;
    }
    // Another program can replace the file before the open.
    struct stat status;
    if (fstat(fd, &status) != 0 || !history_file_same(&store->file_status, &status, true)) {
        h->file_changed = true;
        (void)close(fd);
        return false;
    }
    bool ok = true;
    for (ssize_t i = 0; ok && i < store->omitted_count; ++i) {
        history_range_t* range = &store->omitted[i];
        if (range->blank) {
            continue;
        }
        const size_t len = range->end - range->start;
        char* line = mem_malloc_tp_n(h->mem, char, (ssize_t)len);
        if (line == NULL) {
            ok = false;
            break;
        }
        memset(line, ' ', len);
        line[0] = '#';
        line[len - 1] = '\n';
        ok = pwrite(fd, line, len, (off_t)range->start) == (ssize_t)len;
        mem_free(h->mem, line);
        range->blank = ok;
    }
    ok = ok && fsync(fd) == 0 && fstat(fd, &status) == 0;
    ok = close(fd) == 0 && ok;
    if (ok) {
        // A record that another program added in the meantime is not in the store.
        store->has_file_status = status.st_size == store->file_status.st_size;
        store->file_status = status;
        store->removed_records = 0;
    }
    return ok;
#endif
}

typedef struct history_copy_s {
    FILE* file;
    size_t written;
} history_copy_t;

static bool history_copy_data(void* arg, const char* data, size_t len, size_t offset) {
    ic_unused(offset);
    history_copy_t* copy = (history_copy_t*)arg;
    copy->written += len;
    // The caller finds a write error with ferror().
    return fwrite(data, 1, len, copy->file) == len;
}

// Create a temporary file next to the history file.
static FILE* history_create_temporary(history_t* h, char** path_out) {
    const size_t len = strlen(h->fname) + 12;
    char* path = mem_malloc_tp_n(h->mem, char, (ssize_t)len);
    *path_out = path;
    if (path == NULL) {
        return NULL;
    }
    const int written = snprintf(path, len, "%s.tmp.XXXXXX", h->fname);
    FILE* file = NULL;
    if (written >= 0 && (size_t)written < len) {
#ifndef _WIN32
        const int fd = mkstemp(path);
        if (fd >= 0) {
            file = fdopen(fd, "wb");
            if (file == NULL) {
                (void)close(fd);
                (void)remove(path);
            }
        }
#else
        if (_mktemp_s(path, len) == 0) {
            file = fopen(path, "wb");
        }
#endif
    }
    if (file == NULL) {
        mem_free(h->mem, path);
        *path_out = NULL;
    }
    return file;
}

// Update the store after a rewrite that dropped the data before `first_kept`. The copied data ends
// at `copied`, and the entries from `first_unsaved` follow it.
static void history_store_rebase(history_store_t* store, size_t first_kept, size_t copied,
                                 ssize_t first_unsaved) {
    size_t removed = first_kept;
    ssize_t next = 0;
    while (next < store->omitted_count && store->omitted[next].end <= first_kept) {
        next++;
    }
    for (ssize_t i = 0; i < store->count; ++i) {
        history_entry_t* entry = &store->entries[i];
        if (i >= first_unsaved) {
            entry->raw_offset += copied;
            entry->raw_end += copied;
            continue;
        }
        while (next < store->omitted_count && store->omitted[next].end <= entry->raw_offset) {
            removed += store->omitted[next].end - store->omitted[next].start;
            next++;
        }
        entry->raw_offset -= removed;
        entry->raw_end = entry->raw_end - removed < copied ? entry->raw_end - removed : copied;
    }
    store->window_start = store->window_start > first_kept ? store->window_start - first_kept : 0;
    store->omitted_count = 0;
    store->removed_records = 0;
    store->needs_rewrite = false;
    store->missing_newline = false;
}

#ifndef _WIN32
// A program that does not use the lock can append to the old file until the rename. Move these
// records to the new file. Set `moved` when there are any.
static bool history_move_late_records(history_t* h, int old_file, off_t offset, bool* moved) {
    char buf[4096];
    int file = -1;
    ssize_t len;
    bool ok = true;
    while (ok && (len = pread(old_file, buf, sizeof(buf), offset)) != 0) {
        if (file < 0) {
            *moved = true;
            file = open(h->fname, O_WRONLY | O_APPEND | O_CLOEXEC | O_NOFOLLOW);
        }
        ok = len > 0 && file >= 0 && write(file, buf, (size_t)len) == len;
        offset += len;
    }
    if (file >= 0) {
        ok = fsync(file) == 0 && ok;
        ok = close(file) == 0 && ok;
    }
    return ok;
}
#endif

// Replace the file with a copy that has no omitted ranges, keeps the newest `keep` records, and
// ends with the unsaved entries. The copy keeps all other data, also the records that the store
// did not load. A negative `keep` keeps all records.
static bool history_write_store(history_t* h, history_store_t* store, ssize_t keep,
                                bool cache_result) {
    if (h == NULL || h->fname == NULL || store == NULL) {
        return false;
    }

    // Only the last entries of the store can be unsaved.
    ssize_t first_unsaved = store->count;
    ssize_t unsaved = 0;
    while (first_unsaved > 0 && store->entries[first_unsaved - 1].raw_end == 0) {
        history_entry_t* entry = &store->entries[--first_unsaved];
        entry->foreign = false;
        entry->counted = entry->command != NULL && entry->command[0] != '\0';
        unsaved += entry->counted ? 1 : 0;
        // The serializer removes carriage returns from commands.
        if (entry->command != NULL && strchr(entry->command, '\r') != NULL) {
            cache_result = false;
        }
    }
    if (store->omitted_count > 1) {
        qsort(store->omitted, (size_t)store->omitted_count, sizeof(*store->omitted),
              history_compare_ranges);
    }

    FILE* source = NULL;
    if (store->file_exists && !store->replace_file) {
        source = history_open_file(h, store);
        if (source == NULL) {
            return false;
        }
    }
    size_t first_kept = 0;
    history_bytebuf_t records = {.mem = h->mem, .data = NULL, .len = 0, .cap = 0};
    bool ok = history_find_first_kept(h, store, source, keep, unsaved, &first_kept);
    ssize_t dropped = 0;
    while (dropped < first_unsaved && store->entries[dropped].raw_offset < first_kept) {
        store->window_records -= store->entries[dropped].counted ? 1 : 0;
        dropped++;
    }
    history_store_prune(store, store->count - dropped);
    first_unsaved -= dropped;
    for (ssize_t i = first_unsaved; ok && i < store->count; ++i) {
        store->entries[i].raw_offset = records.len;
        ok = history_append_record_to_buf(&records, &store->entries[i]);
        store->entries[i].raw_end = records.len;
    }

    char* temporary = NULL;
    FILE* file = ok ? history_create_temporary(h, &temporary) : NULL;
    ok = file != NULL;
    struct stat written_status;
    bool have_written_status = false;
    history_copy_t copy = {.file = file, .written = 0};
    if (ok) {
        const size_t size = (size_t)store->file_status.st_size;
        ok = source == NULL ||
             history_visit_file(source, store, first_kept, size, history_copy_data, &copy);
        if (ok && source != NULL && store->missing_newline && copy.written > 0) {
            ok = fputc('\n', file) != EOF;
            copy.written++;
        }
        ok = ok && (records.len == 0 || fwrite(records.data, 1, records.len, file) == records.len);
        ok = fflush(file) == 0 && ferror(file) == 0 && ok;
#ifndef _WIN32
        ok = ok && fsync(fileno(file)) == 0;
#endif
        have_written_status = ok && fstat(fileno(file), &written_status) == 0;
        ok = fclose(file) == 0 && ok;
    }
#ifdef _WIN32
    if (source != NULL) {
        (void)fclose(source);
    }
#endif
    mem_free(h->mem, records.data);

    // A program that does not use the lock can change the file during the copy.
    const bool unchanged = !ok || history_file_unchanged(h, store);
    if (ok && unchanged) {
#ifndef _WIN32
        ok = rename(temporary, h->fname) == 0;
#else
        ok = MoveFileExA(temporary, h->fname, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) !=
             0;
#endif
    }
    if (temporary != NULL && (!ok || !unchanged)) {
        (void)remove(temporary);
    }
    mem_free(h->mem, temporary);
#ifndef _WIN32
    if (source != NULL) {
        bool moved = false;
        if (ok && unchanged) {
            ok = history_move_late_records(h, fileno(source), store->file_status.st_size, &moved);
        }
        (void)fclose(source);
        cache_result = cache_result && !moved;
    }
#endif
    if (!ok || !unchanged) {
        return false;
    }

    // Rename can change ctime. The file must still match the temporary file inode.
    struct stat current;
    if (cache_result && have_written_status && stat(h->fname, &current) == 0 &&
        history_file_same(&written_status, &current, false)) {
        history_store_rebase(store, first_kept, copy.written, first_unsaved);
        store->window_records += unsaved;
        store->loaded_bytes += records.len;
        if (source == NULL) {
            store->file_records = unsaved;
        } else if (store->file_records >= 0) {
            store->file_records += unsaved;
        }
        store->file_limit = history_session_limit(h);
        store->file_status = current;
        store->has_file_status = true;
        store->file_exists = true;
        history_set_disk_store(h, h->disk_store == store ? store : history_store_retain(store));
    } else {
        history_store_release(h->disk_store);
        h->disk_store = NULL;
    }
    return true;
}

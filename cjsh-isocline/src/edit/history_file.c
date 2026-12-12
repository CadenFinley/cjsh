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

    history_list_free(h, &h->disk_entries);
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
    if (c <= 9) {
        return ((char)c + '0');
    }
    if (c >= 10 && c <= 15) {
        return ((char)c - 10 + 'A');
    }
    return '0';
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

// Both the streaming reader and the public buffer decoder use the same escape rules.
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

// A malformed escape skips the entry. A read or allocation failure stops the snapshot.
static bool history_read_entry(history_t* h, FILE* f, stringbuf_t* sbuf, char** command) {
    sbuf_clear(sbuf);
    history_decoder_t decoder = {HISTORY_DECODE_TEXT, 0};
    bool valid = true;
    int c;
    while ((c = fgetc(f)) != EOF && c != '\n') {
        if (!valid) {
            continue;
        }
        char value = 0;
        bool emit = false;
        valid = history_decode_byte(&decoder, (unsigned char)c, &value, &emit);
        if (emit && value != '\0' && !sbuf_append_bytes(sbuf, (const uint8_t*)&value, 1)) {
            return false;
        }
    }
    if (ferror(f)) {
        return false;
    }
    if (!valid || decoder.state != HISTORY_DECODE_TEXT) {
        return true;
    }
    *command = history_entry_dup_trimmed(h->mem, sbuf_string(sbuf));
    return *command != NULL;
}

static void history_write_entry(const char* entry, FILE* f) {
    bool write_newline = (*entry == '\0');
    for (; *entry != '\0'; entry++) {
        const uint8_t c = (uint8_t)*entry;
        if (c == '\r') {
            continue;
        }
        write_newline = true;
        if (c == '\\') {
            (void)fputs("\\\\", f);
        } else if (c == '\n') {
            (void)fputs("\\n", f);
        } else if (c == '\t') {
            (void)fputs("\\t", f);
        } else if (c < ' ' || c > '~' || c == '#') {
            (void)fputs("\\x", f);
            (void)fputc(to_xdigit(c / 16), f);
            (void)fputc(to_xdigit(c % 16), f);
        } else {
            (void)fputc(c, f);
        }
    }
    if (write_newline) {
        (void)fputc('\n', f);
    }
}

static void history_metadata_write_escaped(FILE* f, const char* value) {
    for (const char* p = value; p != NULL && *p != '\0'; ++p) {
        const uint8_t c = (uint8_t)*p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            (void)fputc(c, f);
        } else {
            (void)fputc('%', f);
            (void)fputc(to_xdigit(c / 16), f);
            (void)fputc(to_xdigit(c % 16), f);
        }
    }
}

static char* history_metadata_decode_escaped(history_t* h, const char* encoded, ssize_t len) {
    if (h == NULL || encoded == NULL) {
        return NULL;
    }
    char* out = mem_malloc_tp_n(h->mem, char, len + 1);
    if (out == NULL) {
        return NULL;
    }
    ssize_t o = 0;
    for (ssize_t i = 0; i < len; ++i) {
        char c = encoded[i];
        if (c == '%' && i + 2 < len && ic_isxdigit(encoded[i + 1]) && ic_isxdigit(encoded[i + 2])) {
            uint8_t hi = (uint8_t)from_xdigit(encoded[i + 1]);
            uint8_t lo = (uint8_t)from_xdigit(encoded[i + 2]);
            out[o++] = (char)(hi * 16 + lo);
            i += 2;
        } else {
            out[o++] = c;
        }
    }
    out[o] = '\0';
    return out;
}

// Read one line with its newline into `line`. A header holds the percent-encoded
// working directory, so it can be much longer than PATH_MAX. A longer line is read
// to its end and returned empty, so a damaged file cannot make it grow without limit.
static bool history_read_header_line(FILE* f, stringbuf_t* line) {
    const ssize_t max_header_length = 64 * 1024;
    sbuf_clear(line);
    bool discard_header = false;
    bool read_any = false;
    int c;
    while ((c = fgetc(f)) != EOF) {
        read_any = true;
        discard_header = discard_header || c == 0 || sbuf_len(line) >= max_header_length;
        if (!discard_header) {
            const uint8_t byte = (uint8_t)c;
            if (!sbuf_append_bytes(line, &byte, 1)) {
                return false;
            }
        }
        if (c == '\n') {
            break;
        }
    }
    if (discard_header) {
        sbuf_clear(line);
    }
    return read_any && !ferror(f);
}

typedef enum {
    HISTORY_HEADER_INVALID,
    HISTORY_HEADER_VALID,
    HISTORY_HEADER_ERROR
} history_header_t;

static history_header_t history_parse_metadata_header_line(history_t* h, history_entry_t* entry,
                                                           const char* header_line) {
    if (h == NULL || entry == NULL || header_line == NULL) {
        return HISTORY_HEADER_INVALID;
    }

    const char* cursor = header_line + 1;
    while (*cursor == ' ' || *cursor == '\t') {
        cursor++;
    }
    if (*cursor == '\0' || *cursor == '\n' || *cursor == '\r') {
        return HISTORY_HEADER_INVALID;
    }

    bool has_equals = false;
    for (const char* p = cursor; *p != '\0'; ++p) {
        if (*p == '=') {
            has_equals = true;
            break;
        }
        if (*p == '\n' || *p == '\r') {
            break;
        }
    }

    if (!has_equals) {
        return HISTORY_HEADER_INVALID;
    }

    const char* token = cursor;
    while (*token != '\0' && *token != '\n' && *token != '\r') {
        while (*token == ' ' || *token == '\t') {
            token++;
        }
        if (*token == '\0' || *token == '\n' || *token == '\r') {
            break;
        }

        const char* token_end = token;
        while (*token_end != '\0' && *token_end != '\n' && *token_end != '\r' &&
               *token_end != ' ' && *token_end != '\t') {
            token_end++;
        }

        const char* equals = token;
        while (equals < token_end && *equals != '=') {
            equals++;
        }

        if (equals > token && equals < token_end) {
            char* key = mem_strndup(h->mem, token, (ssize_t)(equals - token));
            if (key == NULL) {
                return HISTORY_HEADER_ERROR;
            }
            if (history_metadata_key_valid(key)) {
                char* value =
                    history_metadata_decode_escaped(h, equals + 1, token_end - equals - 1);
                if (value == NULL) {
                    mem_free(h->mem, key);
                    return HISTORY_HEADER_ERROR;
                }
                if (!history_entry_set_metadata_owned(h, entry, key, value)) {
                    return HISTORY_HEADER_ERROR;
                }
            } else {
                mem_free(h->mem, key);
            }
        }

        token = token_end;
    }
    return HISTORY_HEADER_VALID;
}

static bool history_write_record(const history_entry_t* entry, FILE* f) {
    if (entry == NULL || entry->command == NULL) {
        return true;
    }

    (void)fputc('#', f);
    bool wrote_metadata = false;
    for (ssize_t i = 0; i < entry->metadata_count; ++i) {
        const char* key = entry->metadata[i].key;
        if (!history_metadata_key_valid(key)) {
            continue;
        }
        wrote_metadata = true;
        (void)fprintf(f, " %s=", key);
        history_metadata_write_escaped(f, entry->metadata[i].value);
    }
    if (!wrote_metadata) {
        (void)fprintf(f, " %s=1 %s=%lld", k_history_frequency_key, k_history_timestamp_key,
                      (long long)time(NULL));
    }
    (void)fputc('\n', f);
    history_write_entry(entry->command, f);
    if (ferror(f)) {
        debug_msg("history: stream write failed\n");
        return false;
    }
    return true;
}

static bool history_collect_disk_entries(history_t* h, history_list_t* list) {
    history_list_init(list);
    if (h == NULL) {
        return false;
    }
    if (history_is_disabled(h)) {
        return true;
    }
    if (h->fname == NULL) {
        return true;
    }

    // open without blocking and check the opened file, so a FIFO put in place of
    // the history file cannot hang the reader.
    const int fd = open(h->fname, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return errno == ENOENT;
    }
    struct stat st;
    const int fd_flags = fcntl(fd, F_GETFL);
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || fd_flags == -1 ||
        fcntl(fd, F_SETFL, fd_flags & ~O_NONBLOCK) == -1) {
        (void)close(fd);
        return false;
    }
    FILE* f = fdopen(fd, "r");
    if (f == NULL) {
        (void)close(fd);
        return false;
    }
#ifndef _WIN32
    list->needs_rewrite = (st.st_mode & 07777) != 0600;
#endif

    stringbuf_t* sbuf = sbuf_new(h->mem);
    if (sbuf == NULL) {
        (void)history_close_stream(f);
        return false;
    }

    stringbuf_t* header = sbuf_new(h->mem);
    if (header == NULL) {
        sbuf_free(sbuf);
        (void)history_close_stream(f);
        return false;
    }

    bool success = true;
    while (success) {
        if (feof(f)) {
            clearerr(f);
            break;
        }

        int c = fgetc(f);
        if (c == EOF) {
            if (ferror(f)) {
                success = false;
            } else {
                clearerr(f);
            }
            break;
        }
        if (c == '\n' || c == '\r') {
            list->needs_rewrite = true;
            continue;
        }

        history_entry_t entry = {
            .command = NULL,
            .metadata = NULL,
            .metadata_count = 0,
            .metadata_capacity = 0,
        };

        if (c == '#') {
            if (ungetc(c, f) == EOF) {
                success = false;
                break;
            }
            if (!history_read_header_line(f, header)) {
                success = false;
                break;
            }

            if (sbuf_len(header) == 0) {
                list->needs_rewrite = true;
                continue;
            }
            const history_header_t parsed =
                history_parse_metadata_header_line(h, &entry, sbuf_string(header));
            if (parsed != HISTORY_HEADER_VALID) {
                history_entry_clear(h, &entry);
                success = (parsed != HISTORY_HEADER_ERROR);
                list->needs_rewrite = true;
                continue;
            }
            if (feof(f)) {  // a header at the end of the file has no command
                history_entry_clear(h, &entry);
                list->needs_rewrite = true;
                break;
            }

            int next_char = fgetc(f);
            if (next_char == EOF) {
                history_entry_clear(h, &entry);
                list->needs_rewrite = true;
                if (ferror(f)) {
                    success = false;
                }
                break;
            }
            if (ungetc(next_char, f) == EOF) {
                history_entry_clear(h, &entry);
                clearerr(f);
                success = false;
                break;
            }
            if (next_char == '#') {
                history_entry_clear(h, &entry);
                list->needs_rewrite = true;
                continue;
            }
        } else {
            list->needs_rewrite = true;
            if (ungetc(c, f) == EOF) {
                clearerr(f);
                success = false;
                break;
            }
        }

        clearerr(f);

        success = history_read_entry(h, f, sbuf, &entry.command);
        if (!success || entry.command == NULL) {
            history_entry_clear(h, &entry);
            list->needs_rewrite = true;
            continue;
        }

        if (!history_entry_normalize_metadata(h, &entry, history_entry_frequency(&entry),
                                              &list->needs_rewrite)) {
            history_entry_clear(h, &entry);
            history_list_free(h, list);
            sbuf_free(header);
            sbuf_free(sbuf);
            (void)history_close_stream(f);
            return false;
        }

        if (!history_list_append(h, list, entry)) {
            history_list_free(h, list);
            sbuf_free(header);
            sbuf_free(sbuf);
            (void)history_close_stream(f);
            return false;
        }
    }

    sbuf_free(header);

    sbuf_free(sbuf);
    struct stat final_status;
    list->has_file_status =
        fstat(fd, &final_status) == 0 && history_file_same(&st, &final_status, true);
    list->file_status = st;
    bool close_ok = history_close_stream(f);

    if (!success) {
        history_list_free(h, list);
        return false;
    }

    history_list_prune_to_max(h, list);
    if (!history_list_remove_duplicates(h, list)) {
        history_list_free(h, list);
        return false;
    }

    return close_ok;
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

static bool history_collect_entries(history_t* h, history_list_t* list) {
    if (history_is_disabled(h)) {
        return true;
    }
    if (!history_refresh_disk_entries(h)) {
        return false;
    }
    // Each editor snapshot owns its entries because a write can replace the disk cache.
    for (ssize_t i = 0; i < h->disk_entries.count; ++i) {
        const history_entry_t* source = &h->disk_entries.entries[i];
        if (!history_matches_directory(h, history_entry_directory(source))) {
            continue;
        }
        history_entry_t entry = {0};
        entry.command = mem_strdup(h->mem, source->command);
        if (entry.command == NULL) {
            return false;
        }
        for (ssize_t j = 0; j < source->metadata_count; ++j) {
            const history_metadata_t* metadata = &source->metadata[j];
            if (!history_entry_set_metadata(h, &entry, metadata->key, metadata->value)) {
                history_entry_clear(h, &entry);
                return false;
            }
        }
        if (!history_list_append(h, list, entry)) {
            return false;
        }
    }
    if (h->pending != NULL) {
        history_entry_t entry = {0};
        entry.command = mem_strdup(h->mem, h->pending);
        if (entry.command == NULL || !history_list_append(h, list, entry)) {
            return false;
        }
    }
    return true;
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

static bool history_write_all(history_t* h, history_list_t* list, bool cache_result) {
    if (h == NULL || h->fname == NULL) {
        return false;
    }
    const size_t len = strlen(h->fname) + 12;
    char* temporary = mem_malloc_tp_n(h->mem, char, (ssize_t)len);
    if (temporary == NULL) {
        return false;
    }
    const int written = snprintf(temporary, len, "%s.tmp.XXXXXX", h->fname);
    if (written < 0 || (size_t)written >= len) {
        mem_free(h->mem, temporary);
        return false;
    }
#ifndef _WIN32
    int fd = mkstemp(temporary);
    FILE* f = fd < 0 ? NULL : fdopen(fd, "w");
    if (fd >= 0 && f == NULL) {
        close(fd);
    }
#else
    FILE* f = NULL;
    if (_mktemp_s(temporary, len) == 0) {
        f = fopen(temporary, "w");
    }
#endif
    bool ok = f != NULL;
    for (ssize_t i = 0; ok && i < list->count; i++) {
        const history_entry_t* entry = &list->entries[i];
        // The serializer removes carriage returns from commands.
        if (cache_result && entry->command != NULL && strchr(entry->command, '\r') != NULL) {
            cache_result = false;
        }
        ok = history_write_record(entry, f);
    }
    if (f != NULL) {
        if (fflush(f) != 0) {
            ok = false;
        }
#ifndef _WIN32
        if (ok && fsync(fileno(f)) != 0) {
            ok = false;
        }
#endif
        if (!history_close_stream(f)) {
            ok = false;
        }
    }
    struct stat written_status;
    const bool can_cache = ok && cache_result && stat(temporary, &written_status) == 0;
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
        history_persistence_error(h);
    } else if (can_cache) {
        // Rename can change ctime. The file must still have the identity of the temporary file.
        struct stat current;
        if (stat(h->fname, &current) == 0 && history_file_same(&written_status, &current, false)) {
            list->file_status = current;
            list->has_file_status = true;
            list->needs_rewrite = false;
            history_cache_disk_entries(h, list);
        }
    }
    mem_free(h->mem, temporary);
    return ok;
}

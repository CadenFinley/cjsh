/*
  history.c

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

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include <stdint.h>
#include <sys/types.h>
#include "isocline.h"

#include "history.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/file.h>  // IWYU pragma: keep
#include <unistd.h>    // IWYU pragma: keep
#else
#include <windows.h>
#endif

#include "common.h"
#include "fuzzy_match.h"  // IWYU pragma: keep
#include "stringbuf.h"    // IWYU pragma: keep

#define IC_DEFAULT_HISTORY (200)

typedef struct history_list_s {
    history_entry_t* entries;
    ssize_t count;
    ssize_t capacity;
    struct stat file_status;
    bool has_file_status;
    bool needs_rewrite;
} history_list_t;

struct history_s {
    const char* fname;
    alloc_t* mem;
    bool allow_duplicates;
    bool auto_add;
    bool fuzzy_case_sensitive;
    bool directory_aware;
    bool directory_subdirs;
    bool directory_parents;
    char* directory;
    size_t directory_revision;
    ssize_t max_entries;
    char* scratch;
    ssize_t scratch_cap;
    char* pending;  // This session's unfinished readline entry; never persisted.
    bool persistence_failed;
    history_list_t disk_entries;
    ssize_t disk_max_entries;
    bool disk_allow_duplicates;
};

typedef struct history_query_filter_s {
    char* key;
    char* value;
} history_query_filter_t;

static const char* k_history_timestamp_key = "timestamp";
static const char* k_history_frequency_key = "frequency";

static bool history_metadata_key_valid(const char* key) {
    if (key == NULL || key[0] == '\0') {
        return false;
    }
    for (const char* p = key; *p != '\0'; ++p) {
        unsigned char c = (unsigned char)*p;
        if (isspace(c) || c == '=') {
            return false;
        }
    }
    return true;
}

static void history_entry_clear(history_t* h, history_entry_t* entry) {
    if (h == NULL || entry == NULL) {
        return;
    }
    if (entry->command != NULL) {
        mem_free(h->mem, entry->command);
        entry->command = NULL;
    }
    if (entry->metadata != NULL) {
        for (ssize_t i = 0; i < entry->metadata_count; ++i) {
            mem_free(h->mem, entry->metadata[i].key);
            mem_free(h->mem, entry->metadata[i].value);
        }
        mem_free(h->mem, entry->metadata);
        entry->metadata = NULL;
    }
    entry->metadata_count = 0;
    entry->metadata_capacity = 0;
}

static bool history_entry_reserve_metadata(history_t* h, history_entry_t* entry, ssize_t needed) {
    if (entry == NULL || h == NULL) {
        return false;
    }
    if (needed <= entry->metadata_capacity) {
        return true;
    }
    ssize_t new_capacity = (entry->metadata_capacity == 0 ? 4 : entry->metadata_capacity);
    while (new_capacity < needed) {
        new_capacity *= 2;
    }
    history_metadata_t* resized =
        mem_realloc_tp(h->mem, history_metadata_t, entry->metadata, new_capacity);
    if (resized == NULL) {
        return false;
    }
    entry->metadata = resized;
    entry->metadata_capacity = new_capacity;
    return true;
}

static const char* history_entry_metadata_lookup(const history_entry_t* entry, const char* key,
                                                 ssize_t* idx_out) {
    if (entry == NULL || key == NULL) {
        return NULL;
    }
    for (ssize_t i = 0; i < entry->metadata_count; ++i) {
        const char* existing_key = entry->metadata[i].key;
        if (existing_key != NULL && ic_stricmp(existing_key, key) == 0) {
            if (idx_out != NULL) {
                *idx_out = i;
            }
            return entry->metadata[i].value;
        }
    }
    return NULL;
}

static bool history_entry_set_metadata(history_t* h, history_entry_t* entry, const char* key,
                                       const char* value);

static bool history_metadata_read_frequency(const char* value, long long* frequency_out) {
    if (frequency_out != NULL) {
        *frequency_out = 0;
    }
    if (value == NULL || value[0] == '\0') {
        return false;
    }

    errno = 0;
    char* end = NULL;
    long long parsed = strtoll(value, &end, 10);
    if (errno != 0 || end == value || *end != '\0' || parsed < 1) {
        return false;
    }

    if (frequency_out != NULL) {
        *frequency_out = parsed;
    }
    return true;
}

static long long history_entry_frequency(const history_entry_t* entry) {
    long long frequency = 0;
    if (history_metadata_read_frequency(
            history_entry_metadata_lookup(entry, k_history_frequency_key, NULL), &frequency)) {
        return frequency;
    }
    return 1;
}

static bool history_entry_set_frequency(history_t* h, history_entry_t* entry, long long frequency) {
    if (h == NULL || entry == NULL) {
        return false;
    }
    if (frequency < 1) {
        frequency = 1;
    }

    char freq_buf[32];
    int n = snprintf(freq_buf, sizeof(freq_buf), "%lld", frequency);
    if (n <= 0 || n >= (int)sizeof(freq_buf)) {
        return false;
    }

    return history_entry_set_metadata(h, entry, k_history_frequency_key, freq_buf);
}

static bool history_entry_set_metadata_owned(history_t* h, history_entry_t* entry, char* key,
                                             char* value) {
    if (h == NULL || entry == NULL || key == NULL) {
        return false;
    }
    if (!history_metadata_key_valid(key)) {
        mem_free(h->mem, key);
        mem_free(h->mem, value);
        return false;
    }
    if (value == NULL) {
        value = mem_strdup(h->mem, "");
        if (value == NULL) {
            mem_free(h->mem, key);
            return false;
        }
    }

    ssize_t existing_idx = -1;
    (void)history_entry_metadata_lookup(entry, key, &existing_idx);
    if (existing_idx >= 0 && existing_idx < entry->metadata_count) {
        mem_free(h->mem, entry->metadata[existing_idx].key);
        mem_free(h->mem, entry->metadata[existing_idx].value);
        entry->metadata[existing_idx].key = key;
        entry->metadata[existing_idx].value = value;
        return true;
    }

    if (!history_entry_reserve_metadata(h, entry, entry->metadata_count + 1)) {
        mem_free(h->mem, key);
        mem_free(h->mem, value);
        return false;
    }

    entry->metadata[entry->metadata_count].key = key;
    entry->metadata[entry->metadata_count].value = value;
    entry->metadata_count++;
    return true;
}

static bool history_entry_set_metadata(history_t* h, history_entry_t* entry, const char* key,
                                       const char* value) {
    if (h == NULL || entry == NULL || key == NULL) {
        return false;
    }
    char* key_copy = mem_strdup(h->mem, key);
    char* value_copy = mem_strdup(h->mem, value == NULL ? "" : value);
    if (key_copy == NULL || value_copy == NULL) {
        mem_free(h->mem, key_copy);
        mem_free(h->mem, value_copy);
        return false;
    }
    return history_entry_set_metadata_owned(h, entry, key_copy, value_copy);
}

static bool history_entry_set_current_timestamp(history_t* h, history_entry_t* entry) {
    if (h == NULL || entry == NULL) {
        return false;
    }

    char ts_buf[32];
    int n = snprintf(ts_buf, sizeof(ts_buf), "%lld", (long long)time(NULL));
    if (n <= 0 || n >= (int)sizeof(ts_buf)) {
        return false;
    }
    return history_entry_set_metadata(h, entry, k_history_timestamp_key, ts_buf);
}

ic_private const char* history_entry_get_metadata(const history_entry_t* entry, const char* key) {
    return history_entry_metadata_lookup(entry, key, NULL);
}

static bool history_is_disabled(const history_t* h) {
    return (h == NULL || h->max_entries == 0 || h->persistence_failed);
}

static void history_list_init(history_list_t* list) {
    *list = (history_list_t){0};
}

static void history_list_free(history_t* h, history_list_t* list) {
    if (list->entries == NULL) {
        return;
    }
    for (ssize_t i = 0; i < list->count; i++) {
        history_entry_clear(h, &list->entries[i]);
    }
    mem_free(h->mem, list->entries);
    list->entries = NULL;
    list->count = 0;
    list->capacity = 0;
}

static bool history_list_reserve(history_t* h, history_list_t* list, ssize_t needed) {
    if (needed <= list->capacity) {
        return true;
    }
    ssize_t new_capacity = (list->capacity == 0) ? 16 : list->capacity;
    while (new_capacity < needed) {
        new_capacity *= 2;
    }
    history_entry_t* new_entries =
        mem_realloc_tp(h->mem, history_entry_t, list->entries, new_capacity);
    if (new_entries == NULL) {
        return false;
    }
    list->entries = new_entries;
    list->capacity = new_capacity;
    return true;
}

static bool history_list_append(history_t* h, history_list_t* list, history_entry_t entry) {
    if (entry.command == NULL) {
        return true;
    }
    if (!history_list_reserve(h, list, list->count + 1)) {
        history_entry_clear(h, &entry);
        return false;
    }
    list->entries[list->count] = entry;
    list->count++;
    return true;
}

static void history_list_remove_at(history_t* h, history_list_t* list, ssize_t idx) {
    if (idx < 0 || idx >= list->count) {
        return;
    }
    history_entry_clear(h, &list->entries[idx]);
    if (idx < list->count - 1) {
        memmove(&list->entries[idx], &list->entries[idx + 1],
                (size_t)(list->count - idx - 1) * sizeof(history_entry_t));
    }
    list->count--;
    list->entries[list->count].command = NULL;
    list->entries[list->count].metadata = NULL;
    list->entries[list->count].metadata_count = 0;
    list->entries[list->count].metadata_capacity = 0;
}

static bool history_close_stream(FILE* f) {
    if (f == NULL) {
        return true;
    }
    if (fclose(f) != 0) {
        debug_msg("history: fclose failed\n");
        return false;
    }
    return true;
}

static void history_list_prune_to_max(history_t* h, history_list_t* list) {
    if (h->max_entries < 0 || list->count <= h->max_entries) {
        return;
    }
    const ssize_t discard = list->count - h->max_entries;
    for (ssize_t i = 0; i < discard; ++i) {
        history_entry_clear(h, &list->entries[i]);
    }
    memmove(list->entries, list->entries + discard,
            (size_t)h->max_entries * sizeof(*list->entries));
    list->count = h->max_entries;
    list->needs_rewrite = true;
}

static const char* history_entry_directory(const history_entry_t* entry) {
    const char* directory = history_entry_get_metadata(entry, "cwd");
    return directory == NULL ? "" : directory;
}

static int history_compare_entry_identity(const history_entry_t* lhs, const history_entry_t* rhs) {
    const int order = strcmp(lhs->command, rhs->command);
    return order != 0 ? order : strcmp(history_entry_directory(lhs), history_entry_directory(rhs));
}

static int compare_history_entries_by_command(const void* left, const void* right) {
    const history_entry_t* lhs = *(history_entry_t* const*)left;
    const history_entry_t* rhs = *(history_entry_t* const*)right;
    const int order = history_compare_entry_identity(lhs, rhs);
    if (order != 0) {
        return order;
    }

    // The pointers refer to entries in the same array. Keep the newest entry
    // first within each group of equal commands and directories, with all metadata.
    return (lhs > rhs) ? -1 : (lhs < rhs) ? 1 : 0;
}

static bool history_list_remove_duplicates(history_t* h, history_list_t* list) {
    if (h == NULL || list == NULL || h->allow_duplicates || list->count < 2) {
        return true;
    }

    history_entry_t** sorted = mem_malloc_tp_n(h->mem, history_entry_t*, list->count);
    if (sorted == NULL) {
        return false;
    }
    ssize_t sorted_count = 0;
    for (ssize_t i = 0; i < list->count; i++) {
        if (list->entries[i].command != NULL) {
            sorted[sorted_count++] = &list->entries[i];
        }
    }
    qsort(sorted, (size_t)sorted_count, sizeof(*sorted), compare_history_entries_by_command);

    history_entry_t* newest = NULL;
    for (ssize_t i = 0; i < sorted_count; i++) {
        if (newest != NULL && history_compare_entry_identity(newest, sorted[i]) == 0) {
            history_entry_clear(h, sorted[i]);
        } else {
            newest = sorted[i];
        }
    }
    mem_free(h->mem, sorted);

    // Compact once in original order instead of shifting the tail per duplicate.
    ssize_t kept = 0;
    for (ssize_t i = 0; i < list->count; i++) {
        if (list->entries[i].command != NULL) {
            if (kept != i) {
                list->entries[kept] = list->entries[i];
                list->entries[i] = (history_entry_t){0};
            }
            kept++;
        }
    }
    list->needs_rewrite = list->needs_rewrite || list->count != kept;
    list->count = kept;
    return true;
}

static void history_persistence_error(history_t* h);
static bool history_collect_entries(history_t* h, history_list_t* list);
static bool history_write_all(history_t* h, history_list_t* list, bool cache_result);
static bool history_collect_disk_entries(history_t* h, history_list_t* list);

static bool history_file_same(const struct stat* a, const struct stat* b, bool check_ctime) {
    if (a->st_dev != b->st_dev || a->st_ino != b->st_ino || a->st_mode != b->st_mode ||
        a->st_size != b->st_size || a->st_mtime != b->st_mtime ||
        (check_ctime && a->st_ctime != b->st_ctime)) {
        return false;
    }
#if defined(__APPLE__)
    return a->st_mtimespec.tv_nsec == b->st_mtimespec.tv_nsec &&
           (!check_ctime || a->st_ctimespec.tv_nsec == b->st_ctimespec.tv_nsec);
#elif !defined(_WIN32)
    return a->st_mtim.tv_nsec == b->st_mtim.tv_nsec &&
           (!check_ctime || a->st_ctim.tv_nsec == b->st_ctim.tv_nsec);
#else
    return true;
#endif
}

static void history_cache_disk_entries(history_t* h, history_list_t* list) {
    history_list_free(h, &h->disk_entries);
    h->disk_entries = *list;
    history_list_init(list);
    h->disk_max_entries = h->max_entries;
    h->disk_allow_duplicates = h->allow_duplicates;
}

static bool history_refresh_disk_entries(history_t* h) {
    struct stat current;
    if (h->disk_entries.has_file_status && h->disk_max_entries == h->max_entries &&
        h->disk_allow_duplicates == h->allow_duplicates && h->fname != NULL &&
        stat(h->fname, &current) == 0 &&
        history_file_same(&h->disk_entries.file_status, &current, true)) {
        return true;
    }

    history_list_free(h, &h->disk_entries);
    h->disk_max_entries = h->max_entries;
    h->disk_allow_duplicates = h->allow_duplicates;
    if (history_collect_disk_entries(h, &h->disk_entries)) {
        return true;
    }
    history_list_free(h, &h->disk_entries);
    return false;
}

static bool history_list_remove_value(history_t* h, history_list_t* list,
                                      const history_entry_t* value) {
    if (list == NULL || value == NULL) {
        return false;
    }
    bool removed = false;
    for (ssize_t i = list->count - 1; i >= 0; i--) {
        if (list->entries[i].command != NULL &&
            history_compare_entry_identity(&list->entries[i], value) == 0) {
            history_list_remove_at(h, list, i);
            removed = true;
        }
    }
    return removed;
}

static const history_entry_t* history_list_find_last_value(const history_list_t* list,
                                                           const history_entry_t* value) {
    if (list == NULL || value == NULL) {
        return NULL;
    }
    for (ssize_t i = list->count - 1; i >= 0; --i) {
        if (list->entries[i].command != NULL &&
            history_compare_entry_identity(&list->entries[i], value) == 0) {
            return &list->entries[i];
        }
    }
    return NULL;
}

ic_private bool history_snapshot_load(history_t* h, history_snapshot_t* snap, bool dedup) {
    if (snap == NULL) {
        return false;
    }
    if (h == NULL) {
        return false;
    }
    history_snapshot_free(h, snap);
    snap->dedup = dedup;
    snap->disabled = history_is_disabled(h);
    snap->max_entries = h->max_entries;
    snap->allow_duplicates = h->allow_duplicates;
    snap->directory_revision = h->directory_revision;
    snap->had_pending = !history_is_disabled(h) && h->pending != NULL;
    snap->has_file_status = h->fname != NULL && stat(h->fname, &snap->file_status) == 0;
    if (history_is_disabled(h)) {
        snap->loaded = true;
        snap->entries = NULL;
        snap->count = 0;
        snap->capacity = 0;
        return true;
    }

    history_list_t list;
    history_list_init(&list);
    if (!history_collect_entries(h, &list)) {
        history_list_free(h, &list);
        return false;
    }

    snap->entries = list.entries;
    snap->count = list.count;
    snap->capacity = list.capacity;
    snap->loaded = true;
    return true;
}

ic_private bool history_snapshot_is_current(const history_t* h, const history_snapshot_t* snap) {
    if (h == NULL || snap == NULL || !snap->loaded || snap->max_entries != h->max_entries ||
        snap->disabled != history_is_disabled(h) || snap->allow_duplicates != h->allow_duplicates ||
        snap->directory_revision != h->directory_revision) {
        return false;
    }
    const bool has_pending = !history_is_disabled(h) && h->pending != NULL;
    if (has_pending != snap->had_pending) {
        return false;
    }
    if (has_pending) {
        const history_entry_t* newest = history_snapshot_get(snap, 0);
        if (newest == NULL || newest->command == NULL || strcmp(newest->command, h->pending) != 0) {
            return false;
        }
    }
    struct stat current;
    const bool exists = h->fname != NULL && stat(h->fname, &current) == 0;
    if (!exists) {
        return !snap->has_file_status && (h->fname == NULL || errno == ENOENT);
    }
    return snap->has_file_status && history_file_same(&snap->file_status, &current, true);
}

ic_private bool history_snapshot_refresh(history_t* h, history_snapshot_t* snap, bool dedup) {
    if (snap != NULL && snap->dedup == dedup && history_snapshot_is_current(h, snap)) {
        return true;
    }
    return history_snapshot_load(h, snap, dedup);
}

ic_private void history_snapshot_free(history_t* h, history_snapshot_t* snap) {
    if (snap == NULL) {
        return;
    }
    if (h != NULL && snap->entries != NULL) {
        for (ssize_t i = 0; i < snap->count; ++i) {
            history_entry_clear(h, &snap->entries[i]);
        }
        mem_free(h->mem, snap->entries);
    }
    *snap = (history_snapshot_t){0};
}

ic_private const history_entry_t* history_snapshot_get(const history_snapshot_t* snap, ssize_t n) {
    if (snap == NULL || snap->entries == NULL) {
        return NULL;
    }
    if (n < 0 || n >= snap->count) {
        return NULL;
    }
    ssize_t idx = snap->count - n - 1;
    if (idx < 0 || idx >= snap->count) {
        return NULL;
    }
    return &snap->entries[idx];
}

ic_private ssize_t history_snapshot_count(const history_snapshot_t* snap) {
    if (snap == NULL) {
        return 0;
    }
    return snap->count;
}

static bool history_char_is_blank(char c) {
    return (c == ' ' || c == '\t');
}

static ssize_t history_find_first_content(const char* entry, ssize_t len) {
    bool line_has_content = false;
    ssize_t line_start = 0;

    for (ssize_t i = 0; i < len; i++) {
        char c = entry[i];
        if (c == '\n' || c == '\r') {
            if (line_has_content) {
                return line_start;
            }
            line_start = i + 1;
            line_has_content = false;
        } else if (!history_char_is_blank(c)) {
            line_has_content = true;
        }
    }

    if (line_has_content) {
        return line_start;
    }

    return len;
}

static ssize_t history_find_last_content(const char* entry, ssize_t len) {
    ssize_t last_non_empty_end = 0;
    bool line_has_content = false;

    for (ssize_t i = 0; i < len; i++) {
        char c = entry[i];
        if (c == '\n' || c == '\r') {
            if (line_has_content) {
                last_non_empty_end = i;
            }
            line_has_content = false;
        } else if (!history_char_is_blank(c)) {
            line_has_content = true;
        }
    }

    if (line_has_content) {
        last_non_empty_end = len;
    }

    return last_non_empty_end;
}

static char* history_entry_dup_trimmed(alloc_t* mem, const char* entry) {
    if (entry == NULL) {
        return NULL;
    }

    ssize_t len = ic_strlen(entry);
    ssize_t start = history_find_first_content(entry, len);

    if (start >= len) {
        return mem_strdup(mem, "");
    }

    ssize_t end = history_find_last_content(entry, len);

    if (start == 0 && end == len) {
        return mem_strdup(mem, entry);
    }

    return mem_strndup(mem, entry + start, end - start);
}

static bool history_entry_normalize_metadata(history_t* h, history_entry_t* entry,
                                             long long default_frequency, bool* changed) {
    if (h == NULL || entry == NULL) {
        return false;
    }

    const bool use_defaults = (entry->metadata_count == 0);
    const char* timestamp = history_entry_metadata_lookup(entry, k_history_timestamp_key, NULL);
    const char* frequency = history_entry_metadata_lookup(entry, k_history_frequency_key, NULL);

    const bool set_timestamp = use_defaults || (timestamp != NULL && strcmp(timestamp, "0") == 0);
    const bool set_frequency = use_defaults || (frequency != NULL && strcmp(frequency, "0") == 0);
    if (changed != NULL && (set_timestamp || set_frequency)) {
        *changed = true;
    }
    if (set_timestamp && !history_entry_set_current_timestamp(h, entry)) {
        return false;
    }
    if (set_frequency && !history_entry_set_frequency(h, entry, default_frequency)) {
        return false;
    }
    return true;
}

ic_private history_t* history_new(alloc_t* mem) {
    history_t* h = mem_zalloc_tp(mem, history_t);
    if (h == NULL) {
        return NULL;
    }
    h->mem = mem;
    h->allow_duplicates = false;
    h->auto_add = true;
    h->fuzzy_case_sensitive = true;
    h->max_entries = IC_DEFAULT_HISTORY;
    h->scratch = NULL;
    h->scratch_cap = 0;
    return h;
}

ic_private void history_free(history_t* h) {
    if (h == NULL) {
        return;
    }
    if (h->scratch != NULL) {
        mem_free(h->mem, h->scratch);
        h->scratch = NULL;
        h->scratch_cap = 0;
    }
    mem_free(h->mem, h->pending);
    mem_free(h->mem, h->directory);
    history_list_free(h, &h->disk_entries);
    mem_free(h->mem, h->fname);
    h->fname = NULL;
    mem_free(h->mem, h);
}

ic_private bool history_enable_auto_add(history_t* h, bool enable) {
    if (h == NULL) {
        return false;
    }
    bool previous = h->auto_add;
    h->auto_add = enable;
    return previous;
}

ic_private bool history_enable_duplicates(history_t* h, bool enable) {
    bool prev = h->allow_duplicates;
    h->allow_duplicates = enable;
    return prev;
}

ic_private bool history_set_fuzzy_case_sensitive(history_t* h, bool enable) {
    if (h == NULL) {
        return true;
    }
    bool prev = h->fuzzy_case_sensitive;
    h->fuzzy_case_sensitive = enable;
    return prev;
}

ic_private bool history_is_fuzzy_case_sensitive(const history_t* h) {
    if (h == NULL) {
        return true;
    }
    return h->fuzzy_case_sensitive;
}

ic_private bool history_enable_directory(history_t* h, bool enable) {
    if (h == NULL) {
        return false;
    }
    bool previous = h->directory_aware;
    if (previous != enable) {
        h->directory_aware = enable;
        h->directory_revision++;
    }
    return previous;
}

ic_private bool history_directory_is_enabled(const history_t* h) {
    return h != NULL && h->directory_aware;
}

ic_private bool history_enable_directory_subdirs(history_t* h, bool enable) {
    if (h == NULL) {
        return false;
    }
    bool previous = h->directory_subdirs;
    if (previous != enable) {
        h->directory_subdirs = enable;
        h->directory_revision++;
    }
    return previous;
}

ic_private bool history_directory_subdirs_is_enabled(const history_t* h) {
    return h != NULL && h->directory_subdirs;
}

ic_private bool history_enable_directory_parents(history_t* h, bool enable) {
    if (h == NULL) {
        return false;
    }
    bool previous = h->directory_parents;
    if (previous != enable) {
        h->directory_parents = enable;
        h->directory_revision++;
    }
    return previous;
}

ic_private bool history_directory_parents_is_enabled(const history_t* h) {
    return h != NULL && h->directory_parents;
}

ic_private bool history_set_directory(history_t* h, const char* directory) {
    if (h == NULL) {
        return false;
    }
    if (directory == NULL) {
        directory = "";
    }
    if (h->directory != NULL && strcmp(h->directory, directory) == 0) {
        return true;
    }
    char* copy = mem_strdup(h->mem, directory);
    mem_free(h->mem, h->directory);
    h->directory = copy;
    h->directory_revision++;
    return copy != NULL;
}

static const char* history_set_scratch(history_t* h, const char* entry) {
    if (entry == NULL) {
        return NULL;
    }
    ssize_t needed = ic_strlen(entry) + 1;
    if (needed > h->scratch_cap) {
        char* newscratch = mem_realloc_tp(h->mem, char, h->scratch, needed);
        if (newscratch == NULL) {
            return NULL;
        }
        h->scratch = newscratch;
        h->scratch_cap = needed;
    }
    (void)ic_strncpy(h->scratch, h->scratch_cap, entry, needed - 1);
    return h->scratch;
}

ic_private ssize_t history_count(const history_t* h) {
    if (history_is_disabled(h)) {
        return 0;
    }
    history_list_t list;
    history_list_init(&list);
    history_t* mutable_h = (history_t*)h;
    if (!history_collect_entries(mutable_h, &list)) {
        history_list_free(mutable_h, &list);
        return 0;
    }
    ssize_t count = list.count;
    history_list_free(mutable_h, &list);
    return count;
}

ic_private const char* history_get(const history_t* h, ssize_t n) {
    if (history_is_disabled(h)) {
        return NULL;
    }
    history_list_t list;
    history_list_init(&list);
    history_t* mutable_h = (history_t*)h;
    if (!history_collect_entries(mutable_h, &list)) {
        history_list_free(mutable_h, &list);
        return NULL;
    }
    const char* result = NULL;
    if (n >= 0 && n < list.count) {
        ssize_t idx = list.count - n - 1;
        result = history_set_scratch(mutable_h, list.entries[idx].command);
    }
    history_list_free(mutable_h, &list);
    return result;
}

static bool history_push_with_metadata_unlocked(history_t* h, const char* entry,
                                                const ic_history_metadata_t* metadata,
                                                size_t metadata_count);

static bool history_update_unlocked(history_t* h, const char* entry) {
    if (h == NULL || entry == NULL || history_is_disabled(h)) {
        return false;
    }

    history_list_t list;
    history_list_init(&list);
    if (!history_collect_disk_entries(h, &list)) {
        history_list_free(h, &list);
        return false;
    }

    if (list.count == 0) {
        history_list_free(h, &list);
        return history_push_with_metadata_unlocked(h, entry, NULL, 0);
    }

    char* normalized = history_entry_dup_trimmed(h->mem, entry);
    if (normalized == NULL) {
        history_list_free(h, &list);
        return false;
    }

    history_entry_t* last = &list.entries[list.count - 1];
    mem_free(h->mem, last->command);
    last->command = normalized;

    history_list_prune_to_max(h, &list);

    bool ok = history_write_all(h, &list, false);
    history_list_free(h, &list);
    return ok;
}

ic_private bool history_push(history_t* h, const char* entry) {
    return history_push_with_metadata(h, entry, NULL, 0);
}

static bool history_push_with_metadata_unlocked(history_t* h, const char* entry,
                                                const ic_history_metadata_t* metadata,
                                                size_t metadata_count) {
    if (h == NULL || entry == NULL || history_is_disabled(h)) {
        return false;
    }

    char* normalized = history_entry_dup_trimmed(h->mem, entry);
    if (normalized == NULL) {
        return false;
    }

    if (!history_refresh_disk_entries(h)) {
        mem_free(h->mem, normalized);
        return false;
    }
    history_list_t list = h->disk_entries;
    history_list_init(&h->disk_entries);

    history_entry_t new_entry = {
        .command = normalized,
        .metadata = NULL,
        .metadata_count = 0,
        .metadata_capacity = 0,
    };

    for (size_t i = 0; i < metadata_count; ++i) {
        if (metadata == NULL || metadata[i].key == NULL) {
            continue;
        }
        if (!history_entry_set_metadata(h, &new_entry, metadata[i].key,
                                        metadata[i].value == NULL ? "" : metadata[i].value)) {
            history_entry_clear(h, &new_entry);
            history_list_free(h, &list);
            return false;
        }
    }
    long long next_frequency = 1;
    if (!h->allow_duplicates) {
        const history_entry_t* last_entry = history_list_find_last_value(&list, &new_entry);
        if (last_entry != NULL) {
            long long previous_frequency = history_entry_frequency(last_entry);
            next_frequency = (previous_frequency >= LLONG_MAX ? LLONG_MAX : previous_frequency + 1);
        }
        (void)history_list_remove_value(h, &list, &new_entry);
    }
    if (!history_entry_normalize_metadata(h, &new_entry, next_frequency, NULL)) {
        history_entry_clear(h, &new_entry);
        history_list_free(h, &list);
        return false;
    }

    if (!history_list_append(h, &list, new_entry)) {
        history_list_free(h, &list);
        return false;
    }

    history_list_prune_to_max(h, &list);
    bool ok = history_write_all(h, &list, true);

    history_list_free(h, &list);
    return ok;
}

static void history_remove_last_unlocked(history_t* h) {
    if (history_is_disabled(h)) {
        return;
    }
    history_list_t list;
    history_list_init(&list);
    const bool previous_allow_duplicates = h->allow_duplicates;
    h->allow_duplicates = true;
    // Keep earlier duplicates intact while removing the transient current-line entry;
    // collapsing first would discard the accumulated frequency of older commands.
    const bool collected = history_collect_disk_entries(h, &list);
    h->allow_duplicates = previous_allow_duplicates;
    if (!collected) {
        history_list_free(h, &list);
        return;
    }
    if (list.count > 0) {
        history_list_remove_at(h, &list, list.count - 1);
        (void)history_write_all(h, &list, false);
    }
    history_list_free(h, &list);
}

static void history_clear_unlocked(history_t* h) {
    if (h == NULL) {
        return;
    }
    if (h->scratch != NULL) {
        mem_free(h->mem, h->scratch);
        h->scratch = NULL;
        h->scratch_cap = 0;
    }
    if (h->fname == NULL || history_is_disabled(h)) {
        return;
    }
    history_list_t list;
    history_list_init(&list);
    (void)history_write_all(h, &list, false);
}

//-------------------------------------------------------------
// Search
//-------------------------------------------------------------

#include "history_search.c"

//-------------------------------------------------------------
// History file
//-------------------------------------------------------------

#include "history_file.c"

ic_private void history_begin_edit(history_t* h) {
    if (history_is_disabled(h)) {
        return;
    }
    mem_free(h->mem, h->pending);
    h->pending = mem_strdup(h->mem, "");
}

ic_private void history_end_edit(history_t* h, const char* entry) {
    if (h == NULL) {
        return;
    }
    mem_free(h->mem, h->pending);
    h->pending = NULL;
    if (h->auto_add && entry != NULL && strlen(entry) > 1) {
        (void)history_push(h, entry);
    }
}

ic_private bool history_update(history_t* h, const char* entry) {
    if (history_is_disabled(h) || entry == NULL) {
        return false;
    }
    if (h->pending != NULL) {
        char* copy = history_entry_dup_trimmed(h->mem, entry);
        if (copy == NULL) {
            return false;
        }
        mem_free(h->mem, h->pending);
        h->pending = copy;
        return true;
    }
    int fd = history_lock(h);
    if (fd < 0) {
        return false;
    }
    bool ok = history_update_unlocked(h, entry);
    if (!ok) {
        history_persistence_error(h);
    }
    history_unlock(fd);
    return ok;
}

ic_private bool history_push_with_metadata(history_t* h, const char* entry,
                                           const ic_history_metadata_t* metadata,
                                           size_t metadata_count) {
    if (entry == NULL) {
        return false;
    }
    int fd = history_lock(h);
    if (fd < 0) {
        return false;
    }
    bool ok = history_push_with_metadata_unlocked(h, entry, metadata, metadata_count);
    if (!ok) {
        history_persistence_error(h);
    }
    history_unlock(fd);
    return ok;
}

ic_private void history_remove_last(history_t* h) {
    if (h == NULL) {
        return;
    }
    if (h->pending != NULL) {
        mem_free(h->mem, h->pending);
        h->pending = NULL;
        return;
    }
    int fd = history_lock(h);
    if (fd < 0) {
        return;
    }
    history_remove_last_unlocked(h);
    history_unlock(fd);
}

ic_private void history_clear(history_t* h) {
    if (h == NULL) {
        return;
    }
    mem_free(h->mem, h->pending);
    h->pending = NULL;
    int fd = history_lock(h);
    if (fd < 0) {
        return;
    }
    history_clear_unlocked(h);
    history_unlock(fd);
}

static void history_load(history_t* h) {
    int fd = history_lock(h);
    if (fd < 0) {
        return;
    }
    history_list_t list;
    history_list_init(&list);
    if (history_collect_disk_entries(h, &list)) {
        if (!list.has_file_status || list.needs_rewrite) {
            (void)history_write_all(h, &list, true);
        } else {
            history_cache_disk_entries(h, &list);
        }
    } else {
        history_persistence_error(h);
    }
    history_list_free(h, &list);
    history_unlock(fd);
}

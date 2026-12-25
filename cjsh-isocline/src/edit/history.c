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
#include <stdalign.h>
#include <stddef.h>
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
#define IC_HISTORY_ARENA_CHUNK_SIZE (65536)
#define IC_HISTORY_COMPACT_MUTATIONS (512)

typedef struct history_arena_chunk_s {
    struct history_arena_chunk_s* next;
    size_t used;
    size_t capacity;
    alignas(max_align_t) char data[];
} history_arena_chunk_t;

typedef struct history_arena_s {
    history_arena_chunk_t* head;
    size_t total_allocated;
} history_arena_t;

struct history_store_s {
    alloc_t* mem;
    size_t refcount;
    history_arena_t arena;
    history_entry_t* entries;
    ssize_t count;
    ssize_t capacity;
    char* raw_buf;
    size_t raw_len;
    size_t raw_capacity;
    bool has_raw_slices;
    struct stat file_status;
    bool has_file_status;
    bool needs_rewrite;
    size_t mutations_since_compact;
    ssize_t file_records;  // Records in the file, including records past the limit.
    ssize_t file_limit;    // Limit that the last writer recorded, or -1 when it is unknown.
};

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
    char* pending;  // This session's unfinished readline entry. Never persisted.
    bool persistence_failed;
    history_store_t* disk_store;
    ssize_t disk_max_entries;
    uint64_t disk_lock_gen;
    bool disk_allow_duplicates;
    bool has_disk_lock_gen;
};

typedef struct history_query_filter_s {
    char* key;
    char* value;
} history_query_filter_t;

static const char k_history_timestamp_key[] = "timestamp";
static const char k_history_frequency_key[] = "frequency";
static const char k_history_code_key[] = "code";
static const char k_history_ms_key[] = "ms";
static const char k_history_cwd_key[] = "cwd";
static const char k_history_exit_code_key[] = "exit_code";

static void history_arena_init(history_arena_t* arena) {
    arena->head = NULL;
    arena->total_allocated = 0;
}

static void history_arena_free(alloc_t* mem, history_arena_t* arena) {
    history_arena_chunk_t* chunk = arena->head;
    while (chunk != NULL) {
        history_arena_chunk_t* next = chunk->next;
        mem_free(mem, chunk);
        chunk = next;
    }
    arena->head = NULL;
    arena->total_allocated = 0;
}

static void* history_arena_alloc(alloc_t* mem, history_arena_t* arena, size_t size, size_t align) {
    if (size == 0) {
        size = 1;
    }
    if (align == 0) {
        align = 1;
    }
    history_arena_chunk_t* chunk = arena->head;
    if (chunk != NULL) {
        const size_t mask = align - 1;
        const size_t aligned = (chunk->used + mask) & ~mask;
        if (aligned <= chunk->capacity && size <= chunk->capacity - aligned) {
            void* ptr = chunk->data + aligned;
            chunk->used = aligned + size;
            return ptr;
        }
    }
    size_t chunk_cap = IC_HISTORY_ARENA_CHUNK_SIZE;
    const size_t needed = size + align;
    if (needed > chunk_cap) {
        chunk_cap = needed;
    }
    const size_t total_size = offsetof(history_arena_chunk_t, data) + chunk_cap;
    if (total_size < chunk_cap || total_size > (size_t)SSIZE_MAX) {
        return NULL;
    }
    history_arena_chunk_t* new_chunk = (history_arena_chunk_t*)mem_malloc(mem, (ssize_t)total_size);
    if (new_chunk == NULL) {
        return NULL;
    }
    new_chunk->next = arena->head;
    new_chunk->used = size;
    new_chunk->capacity = chunk_cap;
    arena->head = new_chunk;
    arena->total_allocated += chunk_cap;
    return new_chunk->data;
}

static char* history_arena_strndup(alloc_t* mem, history_arena_t* arena, const char* s,
                                   size_t len) {
    char* dst = (char*)history_arena_alloc(mem, arena, len + 1, 1);
    if (dst == NULL) {
        return NULL;
    }
    if (len > 0) {
        memcpy(dst, s, len);
    }
    dst[len] = '\0';
    return dst;
}

static char* history_arena_strdup(alloc_t* mem, history_arena_t* arena, const char* s) {
    if (s == NULL) {
        return NULL;
    }
    return history_arena_strndup(mem, arena, s, strlen(s));
}

static const char* history_intern_known_key_n(const char* key, size_t len) {
    if (len == 9) {
        if (memcmp(key, k_history_timestamp_key, 9) == 0) {
            return k_history_timestamp_key;
        }
        if (memcmp(key, k_history_frequency_key, 9) == 0) {
            return k_history_frequency_key;
        }
        if (memcmp(key, k_history_exit_code_key, 9) == 0) {
            return k_history_exit_code_key;
        }
    } else if (len == 4 && memcmp(key, k_history_code_key, 4) == 0) {
        return k_history_code_key;
    } else if (len == 3 && memcmp(key, k_history_cwd_key, 3) == 0) {
        return k_history_cwd_key;
    } else if (len == 2 && memcmp(key, k_history_ms_key, 2) == 0) {
        return k_history_ms_key;
    }
    return NULL;
}

static uint64_t history_hash_identity(const char* command, const char* cwd) {
    uint64_t hash = 14695981039346656037ULL;
    if (command != NULL) {
        const size_t command_len = strlen(command);
        for (size_t i = 0; i < command_len; ++i) {
            hash ^= (uint64_t)(unsigned char)command[i];
            hash *= 1099511628211ULL;
        }
    }
    hash ^= 0xFFULL;
    hash *= 1099511628211ULL;
    if (cwd != NULL) {
        const size_t cwd_len = strlen(cwd);
        for (size_t i = 0; i < cwd_len; ++i) {
            hash ^= (uint64_t)(unsigned char)cwd[i];
            hash *= 1099511628211ULL;
        }
    }
    return hash;
}

static bool history_metadata_key_valid_n(const char* key, size_t len) {
    if (key == NULL || len == 0) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        const unsigned char c = (unsigned char)key[i];
        if (isspace(c) || c == '=') {
            return false;
        }
    }
    return true;
}

static bool history_metadata_key_valid(const char* key) {
    if (key == NULL || key[0] == '\0') {
        return false;
    }
    return history_metadata_key_valid_n(key, strlen(key));
}

static const char* history_entry_directory(const history_entry_t* entry) {
    if (entry == NULL) {
        return "";
    }
    return entry->cached_cwd != NULL ? entry->cached_cwd : "";
}

static void history_entry_refresh_identity_hash(history_entry_t* entry) {
    if (entry == NULL) {
        return;
    }
    entry->identity_hash = history_hash_identity(entry->command, history_entry_directory(entry));
}

static void history_entry_update_cached_field(history_entry_t* entry, const char* key,
                                              const char* value) {
    if (key == k_history_cwd_key || ic_stricmp(key, k_history_cwd_key) == 0) {
        entry->cached_cwd = value;
    } else if (key == k_history_timestamp_key || ic_stricmp(key, k_history_timestamp_key) == 0) {
        entry->cached_timestamp = value;
    } else if (key == k_history_frequency_key || ic_stricmp(key, k_history_frequency_key) == 0) {
        entry->cached_frequency = value;
    } else if (key == k_history_code_key || ic_stricmp(key, k_history_code_key) == 0) {
        entry->cached_code = value;
    }
}

static bool history_entry_reserve_metadata_arena(alloc_t* mem, history_arena_t* arena,
                                                 history_entry_t* entry, ssize_t needed) {
    if (entry == NULL || needed <= entry->metadata_capacity) {
        return entry != NULL;
    }
    ssize_t new_capacity = (entry->metadata_capacity == 0 ? 8 : entry->metadata_capacity);
    while (new_capacity < needed) {
        new_capacity *= 2;
    }
    history_metadata_t* resized = (history_metadata_t*)history_arena_alloc(
        mem, arena, (size_t)new_capacity * sizeof(history_metadata_t), alignof(history_metadata_t));
    if (resized == NULL) {
        return false;
    }
    if (entry->metadata != NULL && entry->metadata_count > 0) {
        memcpy(resized, entry->metadata,
               (size_t)entry->metadata_count * sizeof(history_metadata_t));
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
    if (idx_out == NULL) {
        const unsigned char first = (unsigned char)key[0];
        if ((first == 'c' || first == 'C')) {
            if (key == k_history_cwd_key || ic_stricmp(key, k_history_cwd_key) == 0) {
                return entry->cached_cwd;
            }
            if (key == k_history_code_key || ic_stricmp(key, k_history_code_key) == 0) {
                return entry->cached_code;
            }
        } else if ((first == 't' || first == 'T') &&
                   (key == k_history_timestamp_key ||
                    ic_stricmp(key, k_history_timestamp_key) == 0)) {
            return entry->cached_timestamp;
        } else if ((first == 'f' || first == 'F') &&
                   (key == k_history_frequency_key ||
                    ic_stricmp(key, k_history_frequency_key) == 0)) {
            return entry->cached_frequency;
        }
    }
    for (ssize_t i = 0; i < entry->metadata_count; ++i) {
        const char* existing_key = entry->metadata[i].key;
        if (existing_key != NULL && (existing_key == key || ic_stricmp(existing_key, key) == 0)) {
            if (idx_out != NULL) {
                *idx_out = i;
            }
            return entry->metadata[i].value;
        }
    }
    return NULL;
}

static bool history_entry_set_metadata_arena(alloc_t* mem, history_arena_t* arena,
                                             history_entry_t* entry, const char* key,
                                             size_t key_len, const char* value,
                                             bool value_in_arena) {
    if (entry == NULL || key == NULL || !history_metadata_key_valid_n(key, key_len)) {
        return false;
    }

    const char* interned_key = history_intern_known_key_n(key, key_len);
    const char* stored_key = interned_key;
    if (stored_key == NULL) {
        stored_key = history_arena_strndup(mem, arena, key, key_len);
        if (stored_key == NULL) {
            return false;
        }
    }

    const char* stored_value = value;
    if (!value_in_arena) {
        stored_value = history_arena_strdup(mem, arena, value == NULL ? "" : value);
        if (stored_value == NULL) {
            return false;
        }
    } else if (stored_value == NULL) {
        stored_value = "";
    }

    ssize_t existing_idx = -1;
    (void)history_entry_metadata_lookup(entry, stored_key, &existing_idx);
    if (existing_idx >= 0 && existing_idx < entry->metadata_count) {
        entry->metadata[existing_idx].key = stored_key;
        entry->metadata[existing_idx].value = stored_value;
        history_entry_update_cached_field(entry, stored_key, stored_value);
        return true;
    }

    if (!history_entry_reserve_metadata_arena(mem, arena, entry, entry->metadata_count + 1)) {
        return false;
    }
    entry->metadata[entry->metadata_count].key = stored_key;
    entry->metadata[entry->metadata_count].value = stored_value;
    entry->metadata_count++;
    history_entry_update_cached_field(entry, stored_key, stored_value);
    return true;
}

static bool history_entry_set_metadata(alloc_t* mem, history_arena_t* arena, history_entry_t* entry,
                                       const char* key, const char* value) {
    if (key == NULL) {
        return false;
    }
    return history_entry_set_metadata_arena(mem, arena, entry, key, strlen(key), value, false);
}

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
    if (history_metadata_read_frequency(entry != NULL ? entry->cached_frequency : NULL,
                                        &frequency)) {
        return frequency;
    }
    return 1;
}

static bool history_entry_set_frequency(alloc_t* mem, history_arena_t* arena,
                                        history_entry_t* entry, long long frequency) {
    if (entry == NULL) {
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

    return history_entry_set_metadata(mem, arena, entry, k_history_frequency_key, freq_buf);
}

static bool history_entry_set_current_timestamp(alloc_t* mem, history_arena_t* arena,
                                                history_entry_t* entry) {
    if (entry == NULL) {
        return false;
    }

    char ts_buf[32];
    int n = snprintf(ts_buf, sizeof(ts_buf), "%lld", (long long)time(NULL));
    if (n <= 0 || n >= (int)sizeof(ts_buf)) {
        return false;
    }
    return history_entry_set_metadata(mem, arena, entry, k_history_timestamp_key, ts_buf);
}

ic_private const char* history_entry_get_metadata(const history_entry_t* entry, const char* key) {
    return history_entry_metadata_lookup(entry, key, NULL);
}

static bool history_is_disabled(const history_t* h) {
    return (h == NULL || h->max_entries == 0 || h->persistence_failed);
}

static history_store_t* history_store_new(alloc_t* mem) {
    history_store_t* store = mem_zalloc_tp(mem, history_store_t);
    if (store == NULL) {
        return NULL;
    }
    store->mem = mem;
    store->refcount = 1;
    store->file_limit = -1;
    history_arena_init(&store->arena);
    return store;
}

static history_store_t* history_store_retain(history_store_t* store) {
    if (store != NULL) {
        store->refcount++;
    }
    return store;
}

static void history_store_release(history_store_t* store) {
    if (store == NULL) {
        return;
    }
    if (store->refcount > 1) {
        store->refcount--;
        return;
    }
    alloc_t* mem = store->mem;
    mem_free(mem, store->entries);
    mem_free(mem, store->raw_buf);
    history_arena_free(mem, &store->arena);
    mem_free(mem, store);
}

static bool history_store_reserve(history_store_t* store, ssize_t needed) {
    if (needed <= store->capacity) {
        return true;
    }
    ssize_t new_capacity = (store->capacity == 0) ? 16 : store->capacity;
    while (new_capacity < needed) {
        new_capacity *= 2;
    }
    history_entry_t* new_entries =
        mem_realloc_tp(store->mem, history_entry_t, store->entries, new_capacity);
    if (new_entries == NULL) {
        return false;
    }
    store->entries = new_entries;
    store->capacity = new_capacity;
    return true;
}

static bool history_store_append(history_store_t* store, history_entry_t entry) {
    if (entry.command == NULL) {
        return true;
    }
    if (!history_store_reserve(store, store->count + 1)) {
        return false;
    }
    store->entries[store->count] = entry;
    store->count++;
    return true;
}

static void history_store_remove_at(history_store_t* store, ssize_t idx) {
    if (idx < 0 || idx >= store->count) {
        return;
    }
    if (idx < store->count - 1) {
        memmove(&store->entries[idx], &store->entries[idx + 1],
                (size_t)(store->count - idx - 1) * sizeof(history_entry_t));
    }
    store->count--;
    store->entries[store->count] = (history_entry_t){0};
}

static void history_store_prune(history_store_t* store, ssize_t keep) {
    if (keep < 0 || store->count <= keep) {
        return;
    }
    const ssize_t discard = store->count - keep;
    if (keep > 0) {
        memmove(store->entries, store->entries + discard, (size_t)keep * sizeof(*store->entries));
    }
    store->count = keep;
}

static void history_store_prune_to_max(history_t* h, history_store_t* store) {
    history_store_prune(store, h->max_entries);
}

// Appends at the limit leave old records in the file. Readers skip them until a rewrite.
static bool history_file_needs_compaction(const history_t* h, ssize_t file_records, ssize_t kept) {
    const ssize_t limit = (h->max_entries < 0 ? kept : h->max_entries);
    return file_records - kept > limit / 4;
}

static bool history_entries_same_identity(const history_entry_t* lhs, const history_entry_t* rhs) {
    if (lhs->identity_hash != rhs->identity_hash) {
        return false;
    }
    if (strcmp(lhs->command, rhs->command) != 0) {
        return false;
    }
    return strcmp(history_entry_directory(lhs), history_entry_directory(rhs)) == 0;
}

static bool history_store_remove_duplicates(history_t* h, history_store_t* store) {
    if (h == NULL || store == NULL || h->allow_duplicates || store->count < 2) {
        return true;
    }

    // Build an open-addressing hash table in one reverse pass so the newest
    // entry for each (command, cwd) identity stays intact.
    size_t table_size = 16;
    const size_t min_size = (size_t)store->count * 2;
    while (table_size < min_size) {
        table_size *= 2;
    }
    ssize_t* table = mem_malloc_tp_n(h->mem, ssize_t, (ssize_t)table_size);
    if (table == NULL) {
        return false;
    }
    for (size_t i = 0; i < table_size; ++i) {
        table[i] = -1;
    }

    const size_t mask = table_size - 1;
    bool removed_any = false;
    for (ssize_t i = store->count - 1; i >= 0; --i) {
        history_entry_t* entry = &store->entries[i];
        if (entry->command == NULL) {
            continue;
        }
        size_t slot = (size_t)entry->identity_hash & mask;
        while (true) {
            const ssize_t existing = table[slot];
            if (existing < 0) {
                table[slot] = i;
                break;
            }
            if (history_entries_same_identity(&store->entries[existing], entry)) {
                entry->command = NULL;
                removed_any = true;
                break;
            }
            slot = (slot + 1) & mask;
        }
    }
    mem_free(h->mem, table);

    if (!removed_any) {
        return true;
    }

    ssize_t kept = 0;
    for (ssize_t i = 0; i < store->count; ++i) {
        if (store->entries[i].command != NULL) {
            if (kept != i) {
                store->entries[kept] = store->entries[i];
                store->entries[i] = (history_entry_t){0};
            }
            kept++;
        }
    }
    store->needs_rewrite = true;
    store->count = kept;
    return true;
}

static void history_persistence_error(history_t* h);
static bool history_write_store(history_t* h, history_store_t* store, bool cache_result);
static bool history_collect_disk_entries(history_t* h, history_store_t** store_out);
static bool history_append_single_entry(history_t* h, history_store_t* store,
                                        history_entry_t* new_entry, const char* record_buf,
                                        size_t record_len, bool* appended_out);
static bool history_format_record(alloc_t* mem, const history_entry_t* entry, char** buf_out,
                                  size_t* len_out);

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

static void history_set_disk_store(history_t* h, history_store_t* store) {
    if (h->disk_store == store) {
        h->disk_max_entries = h->max_entries;
        h->disk_allow_duplicates = h->allow_duplicates;
        return;
    }
    history_store_release(h->disk_store);
    h->disk_store = store;
    h->disk_max_entries = h->max_entries;
    h->disk_allow_duplicates = h->allow_duplicates;
}

static bool history_refresh_disk_entries(history_t* h) {
    struct stat current;
    if (h->disk_store != NULL && h->disk_store->has_file_status &&
        h->disk_max_entries == h->max_entries && h->disk_allow_duplicates == h->allow_duplicates &&
        h->fname != NULL && stat(h->fname, &current) == 0 &&
        history_file_same(&h->disk_store->file_status, &current, true)) {
        return true;
    }

    history_store_release(h->disk_store);
    h->disk_store = NULL;
    h->disk_max_entries = h->max_entries;
    h->disk_allow_duplicates = h->allow_duplicates;
    history_store_t* loaded = NULL;
    if (history_collect_disk_entries(h, &loaded)) {
        h->disk_store = loaded;
        return true;
    }
    return false;
}

static bool history_store_remove_value(history_store_t* store, const history_entry_t* value,
                                       long long* last_frequency_out) {
    if (store == NULL || value == NULL) {
        return false;
    }
    bool removed = false;
    bool captured_frequency = false;
    for (ssize_t i = store->count - 1; i >= 0; --i) {
        if (store->entries[i].command != NULL &&
            history_entries_same_identity(&store->entries[i], value)) {
            if (!captured_frequency && last_frequency_out != NULL) {
                *last_frequency_out = history_entry_frequency(&store->entries[i]);
                captured_frequency = true;
            }
            history_store_remove_at(store, i);
            removed = true;
        }
    }
    return removed;
}

static bool history_store_clone(history_t* h, const history_store_t* src,
                                history_store_t** dst_out) {
    history_store_t* dst = history_store_new(h->mem);
    if (dst == NULL) {
        return false;
    }
    if (src == NULL) {
        *dst_out = dst;
        return true;
    }
    if (src->count > 0 && !history_store_reserve(dst, src->count)) {
        history_store_release(dst);
        return false;
    }
    for (ssize_t i = 0; i < src->count; ++i) {
        const history_entry_t* se = &src->entries[i];
        history_entry_t de = {0};
        de.command = history_arena_strdup(h->mem, &dst->arena, se->command);
        if (de.command == NULL) {
            history_store_release(dst);
            return false;
        }
        for (ssize_t j = 0; j < se->metadata_count; ++j) {
            if (!history_entry_set_metadata(h->mem, &dst->arena, &de, se->metadata[j].key,
                                            se->metadata[j].value)) {
                history_store_release(dst);
                return false;
            }
        }
        de.identity_hash = se->identity_hash;
        de.raw_offset = se->raw_offset;
        de.raw_end = se->raw_end;
        dst->entries[dst->count++] = de;
    }
    if (src->has_raw_slices && src->raw_buf != NULL && src->raw_len > 0) {
        dst->raw_buf = mem_malloc_tp_n(h->mem, char, (ssize_t)src->raw_len + 1);
        if (dst->raw_buf == NULL) {
            history_store_release(dst);
            return false;
        }
        memcpy(dst->raw_buf, src->raw_buf, src->raw_len);
        dst->raw_buf[src->raw_len] = '\0';
        dst->raw_len = src->raw_len;
        dst->raw_capacity = src->raw_len + 1;
        dst->has_raw_slices = true;
    }
    dst->file_status = src->file_status;
    dst->has_file_status = src->has_file_status;
    dst->needs_rewrite = src->needs_rewrite;
    dst->file_records = src->file_records;
    dst->file_limit = src->file_limit;
    *dst_out = dst;
    return true;
}

ic_private bool history_snapshot_load(history_t* h, history_snapshot_t* snap, bool dedup) {
    if (snap == NULL || h == NULL) {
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
        return true;
    }

    if (!history_refresh_disk_entries(h)) {
        return false;
    }

    history_store_t* store = h->disk_store;
    ssize_t* filtered = NULL;
    ssize_t filtered_count = 0;

    if (h->directory_aware && store != NULL && store->count > 0) {
        filtered = mem_malloc_tp_n(h->mem, ssize_t, store->count);
        if (filtered == NULL) {
            return false;
        }
        for (ssize_t i = 0; i < store->count; ++i) {
            if (history_matches_directory(h, history_entry_directory(&store->entries[i]))) {
                filtered[filtered_count++] = i;
            }
        }
    }

    char* pending_copy = NULL;
    if (snap->had_pending) {
        pending_copy = mem_strdup(h->mem, h->pending);
        if (pending_copy == NULL) {
            mem_free(h->mem, filtered);
            return false;
        }
    }

    snap->store = history_store_retain(store);
    snap->entries = (store != NULL ? store->entries : NULL);
    snap->filtered_indices = filtered;
    snap->filtered_count = filtered_count;
    if (pending_copy != NULL) {
        snap->pending_entry = (history_entry_t){0};
        snap->pending_entry.command = pending_copy;
    }
    const ssize_t base_count =
        h->directory_aware ? filtered_count : (store != NULL ? store->count : 0);
    snap->count = base_count + (snap->had_pending ? 1 : 0);
    snap->capacity = snap->count;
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
    if (h != NULL) {
        mem_free(h->mem, snap->filtered_indices);
        mem_free(h->mem, snap->pending_entry.command);
    }
    history_store_release(snap->store);
    *snap = (history_snapshot_t){0};
}

ic_private const history_entry_t* history_snapshot_get(const history_snapshot_t* snap, ssize_t n) {
    if (snap == NULL || n < 0 || n >= snap->count) {
        return NULL;
    }
    if (snap->had_pending) {
        if (n == 0) {
            return &snap->pending_entry;
        }
        n--;
    }
    if (snap->store == NULL || snap->store->entries == NULL) {
        return NULL;
    }
    if (snap->filtered_indices != NULL) {
        const ssize_t fidx = snap->filtered_count - n - 1;
        if (fidx < 0 || fidx >= snap->filtered_count) {
            return NULL;
        }
        return &snap->store->entries[snap->filtered_indices[fidx]];
    }
    const ssize_t idx = snap->store->count - n - 1;
    if (idx < 0 || idx >= snap->store->count) {
        return NULL;
    }
    return &snap->store->entries[idx];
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

static char* history_entry_dup_trimmed_arena(alloc_t* mem, history_arena_t* arena,
                                             const char* entry, ssize_t len) {
    if (entry == NULL) {
        return NULL;
    }

    ssize_t start = history_find_first_content(entry, len);
    if (start >= len) {
        return history_arena_strndup(mem, arena, "", 0);
    }

    ssize_t end = history_find_last_content(entry, len);
    return history_arena_strndup(mem, arena, entry + start, (size_t)(end - start));
}

static bool history_entry_normalize_metadata(alloc_t* mem, history_arena_t* arena,
                                             history_entry_t* entry, long long default_frequency,
                                             bool* changed) {
    if (entry == NULL) {
        return false;
    }

    const bool use_defaults = (entry->metadata_count == 0);
    const char* timestamp = entry->cached_timestamp;
    const char* frequency = entry->cached_frequency;

    const bool set_timestamp = use_defaults || (timestamp != NULL && strcmp(timestamp, "0") == 0);
    const bool set_frequency = use_defaults || (frequency != NULL && strcmp(frequency, "0") == 0);
    if (changed != NULL && (set_timestamp || set_frequency)) {
        *changed = true;
    }
    if (set_timestamp && !history_entry_set_current_timestamp(mem, arena, entry)) {
        return false;
    }
    if (set_frequency && !history_entry_set_frequency(mem, arena, entry, default_frequency)) {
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
    history_store_release(h->disk_store);
    h->disk_store = NULL;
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

ic_private const char* history_get_filename(const history_t* h) {
    return (h != NULL ? h->fname : NULL);
}

ic_private bool history_visit_entries(history_t* h, ic_history_visit_fun_t* visitor, void* arg,
                                      bool newest_first) {
    if (h == NULL || visitor == NULL || history_is_disabled(h)) {
        return false;
    }
    if (!history_refresh_disk_entries(h)) {
        return false;
    }
    history_store_t* store = history_store_retain(h->disk_store);
    if (store == NULL || store->entries == NULL) {
        history_store_release(store);
        return true;
    }
    if (newest_first) {
        for (ssize_t i = store->count - 1; i >= 0; --i) {
            const history_entry_t* entry = &store->entries[i];
            if (entry->command == NULL) {
                continue;
            }
            const ic_history_record_view_t view = {
                .command = entry->command,
                .cwd = entry->cached_cwd,
                .timestamp = entry->cached_timestamp,
                .frequency = entry->cached_frequency,
                .code = entry->cached_code,
            };
            if (!visitor(&view, arg)) {
                break;
            }
        }
    } else {
        for (ssize_t i = 0; i < store->count; ++i) {
            const history_entry_t* entry = &store->entries[i];
            if (entry->command == NULL) {
                continue;
            }
            const ic_history_record_view_t view = {
                .command = entry->command,
                .cwd = entry->cached_cwd,
                .timestamp = entry->cached_timestamp,
                .frequency = entry->cached_frequency,
                .code = entry->cached_code,
            };
            if (!visitor(&view, arg)) {
                break;
            }
        }
    }
    history_store_release(store);
    return true;
}

ic_private ssize_t history_count(const history_t* h) {
    if (history_is_disabled(h)) {
        return 0;
    }
    history_t* mutable_h = (history_t*)h;
    if (!history_refresh_disk_entries(mutable_h)) {
        return 0;
    }
    ssize_t count = 0;
    if (mutable_h->disk_store != NULL) {
        if (!mutable_h->directory_aware) {
            count = mutable_h->disk_store->count;
        } else {
            for (ssize_t i = 0; i < mutable_h->disk_store->count; ++i) {
                if (history_matches_directory(
                        mutable_h, history_entry_directory(&mutable_h->disk_store->entries[i]))) {
                    count++;
                }
            }
        }
    }
    if (mutable_h->pending != NULL) {
        count++;
    }
    return count;
}

ic_private const char* history_get(const history_t* h, ssize_t n) {
    if (history_is_disabled(h) || n < 0) {
        return NULL;
    }
    history_t* mutable_h = (history_t*)h;
    if (!history_refresh_disk_entries(mutable_h)) {
        return NULL;
    }
    if (mutable_h->pending != NULL) {
        if (n == 0) {
            return history_set_scratch(mutable_h, mutable_h->pending);
        }
        n--;
    }
    history_store_t* store = mutable_h->disk_store;
    if (store == NULL || store->entries == NULL) {
        return NULL;
    }
    if (!mutable_h->directory_aware) {
        if (n >= store->count) {
            return NULL;
        }
        return history_set_scratch(mutable_h, store->entries[store->count - n - 1].command);
    }
    ssize_t seen = 0;
    for (ssize_t i = store->count - 1; i >= 0; --i) {
        if (history_matches_directory(mutable_h, history_entry_directory(&store->entries[i]))) {
            if (seen == n) {
                return history_set_scratch(mutable_h, store->entries[i].command);
            }
            seen++;
        }
    }
    return NULL;
}

static bool history_push_with_metadata_unlocked(history_t* h, const char* entry,
                                                const ic_history_metadata_t* metadata,
                                                size_t metadata_count);

static bool history_update_unlocked(history_t* h, const char* entry) {
    if (h == NULL || entry == NULL || history_is_disabled(h)) {
        return false;
    }

    history_store_t* store = NULL;
    if (!history_collect_disk_entries(h, &store)) {
        return false;
    }

    if (store->count == 0) {
        history_store_release(store);
        return history_push_with_metadata_unlocked(h, entry, NULL, 0);
    }

    char* normalized =
        history_entry_dup_trimmed_arena(h->mem, &store->arena, entry, ic_strlen(entry));
    if (normalized == NULL) {
        history_store_release(store);
        return false;
    }

    history_entry_t* last = &store->entries[store->count - 1];
    last->command = normalized;
    last->raw_offset = 0;
    last->raw_end = 0;
    history_entry_refresh_identity_hash(last);
    store->has_raw_slices = false;

    history_store_prune_to_max(h, store);

    bool ok = history_write_store(h, store, false);
    if (ok) {
        history_store_release(h->disk_store);
        h->disk_store = NULL;
    }
    history_store_release(store);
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

    if (!history_refresh_disk_entries(h)) {
        return false;
    }

    history_store_t* store = NULL;
    const bool needs_compact =
        h->disk_store != NULL &&
        (h->disk_store->mutations_since_compact >= IC_HISTORY_COMPACT_MUTATIONS ||
         h->disk_store->arena.total_allocated > h->disk_store->raw_len * 2 + 131072);
    if (h->disk_store != NULL && h->disk_store->refcount == 1 && !needs_compact) {
        store = h->disk_store;
        h->disk_store = NULL;
    } else if (!history_store_clone(h, h->disk_store, &store)) {
        return false;
    }

    char* normalized =
        history_entry_dup_trimmed_arena(h->mem, &store->arena, entry, ic_strlen(entry));
    if (normalized == NULL) {
        history_store_release(store);
        return false;
    }

    history_entry_t new_entry = {0};
    new_entry.command = normalized;

    for (size_t i = 0; i < metadata_count; ++i) {
        if (metadata == NULL || metadata[i].key == NULL) {
            continue;
        }
        if (!history_entry_set_metadata(h->mem, &store->arena, &new_entry, metadata[i].key,
                                        metadata[i].value == NULL ? "" : metadata[i].value)) {
            history_store_release(store);
            return false;
        }
    }
    history_entry_refresh_identity_hash(&new_entry);

    long long next_frequency = 1;
    bool removed_duplicate = false;
    if (!h->allow_duplicates) {
        long long previous_frequency = 0;
        removed_duplicate = history_store_remove_value(store, &new_entry, &previous_frequency);
        if (removed_duplicate) {
            next_frequency = (previous_frequency >= LLONG_MAX ? LLONG_MAX : previous_frequency + 1);
        }
    }
    if (!history_entry_normalize_metadata(h->mem, &store->arena, &new_entry, next_frequency,
                                          NULL)) {
        history_store_release(store);
        return false;
    }

    // Use O_APPEND to add one clean entry. At the limit, readers skip the oldest records, so
    // a rewrite is necessary only when too many collect. A removed duplicate needs a rewrite:
    // a reader that keeps duplicates cannot tell that the earlier record was removed.
    const ssize_t kept_after_append =
        (h->max_entries >= 0 && store->count >= h->max_entries) ? h->max_entries : store->count + 1;
    // A writer with another limit rewrites, so that the recorded limit stays true for the file.
    const bool can_try_append =
        !removed_duplicate && store->has_file_status && store->has_raw_slices &&
        !store->needs_rewrite && store->file_limit == h->max_entries &&
        !history_file_needs_compaction(h, store->file_records + 1, kept_after_append) &&
        store->raw_buf != NULL && store->raw_len > 0 && store->raw_buf[store->raw_len - 1] == '\n';
    if (can_try_append) {
        char* record_buf = NULL;
        size_t record_len = 0;
        if (!history_format_record(h->mem, &new_entry, &record_buf, &record_len)) {
            history_store_release(store);
            return false;
        }
        bool appended = false;
        if (record_len <= 4096) {
            if (!history_append_single_entry(h, store, &new_entry, record_buf, record_len,
                                             &appended)) {
                mem_free(h->mem, record_buf);
                history_store_release(store);
                return false;
            }
            if (appended) {
                mem_free(h->mem, record_buf);
                store->mutations_since_compact++;
                return true;
            }
        }
        mem_free(h->mem, record_buf);
    }

    if (!history_store_append(store, new_entry)) {
        history_store_release(store);
        return false;
    }

    history_store_prune_to_max(h, store);
    store->mutations_since_compact++;
    bool ok = history_write_store(h, store, true);
    history_store_release(store);
    return ok;
}

static void history_remove_last_unlocked(history_t* h) {
    if (history_is_disabled(h)) {
        return;
    }
    history_store_t* store = NULL;
    const bool previous_allow_duplicates = h->allow_duplicates;
    h->allow_duplicates = true;
    // Keep earlier duplicates intact while removing the transient current-line entry.
    // Collapsing first would discard the accumulated frequency of older commands.
    const bool collected = history_collect_disk_entries(h, &store);
    h->allow_duplicates = previous_allow_duplicates;
    if (!collected) {
        return;
    }
    if (store->count > 0) {
        history_store_remove_at(store, store->count - 1);
        (void)history_write_store(h, store, false);
        history_store_release(h->disk_store);
        h->disk_store = NULL;
    }
    history_store_release(store);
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
    history_store_t* empty = history_store_new(h->mem);
    if (empty == NULL) {
        return;
    }
    (void)history_write_store(h, empty, false);
    history_store_release(h->disk_store);
    h->disk_store = NULL;
    history_store_release(empty);
}

#include "history_search.c"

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
    const uint64_t lock_gen = history_lock_read_gen(fd);
    if (!h->has_disk_lock_gen || lock_gen != h->disk_lock_gen) {
        history_store_release(h->disk_store);
        h->disk_store = NULL;
    }
    bool ok = history_update_unlocked(h, entry);
    if (ok) {
        h->disk_lock_gen = history_lock_bump_gen(fd, h->max_entries);
        h->has_disk_lock_gen = true;
    } else {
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
    // Revalidate against the lock-file generation counter so same-tick, same-size,
    // inode-reusing replacements by concurrent writers never reuse a stale cache.
    const uint64_t lock_gen = history_lock_read_gen(fd);
    if (!h->has_disk_lock_gen || lock_gen != h->disk_lock_gen) {
        history_store_release(h->disk_store);
        h->disk_store = NULL;
    }
    bool ok = history_push_with_metadata_unlocked(h, entry, metadata, metadata_count);
    if (ok) {
        h->disk_lock_gen = history_lock_bump_gen(fd, h->max_entries);
        h->has_disk_lock_gen = true;
    } else {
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
    h->disk_lock_gen = history_lock_bump_gen(fd, h->max_entries);
    h->has_disk_lock_gen = true;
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
    h->disk_lock_gen = history_lock_bump_gen(fd, h->max_entries);
    h->has_disk_lock_gen = true;
    history_unlock(fd);
}

static void history_load(history_t* h) {
    int fd = history_lock(h);
    if (fd < 0) {
        return;
    }
    history_store_t* store = NULL;
    if (history_collect_disk_entries(h, &store)) {
        // A changed limit removes the hidden records first, so a larger limit cannot show them.
        const bool limit_changed = store->file_limit != h->max_entries;
        if (!store->has_file_status || store->needs_rewrite ||
            (limit_changed && store->file_records > store->count)) {
            if (history_write_store(h, store, true)) {
                h->disk_lock_gen = history_lock_bump_gen(fd, h->max_entries);
                h->has_disk_lock_gen = true;
            }
        } else if (limit_changed) {
            history_set_disk_store(h, history_store_retain(store));
            store->file_limit = h->max_entries;
            h->disk_lock_gen = history_lock_bump_gen(fd, h->max_entries);
            h->has_disk_lock_gen = true;
        } else {
            history_set_disk_store(h, history_store_retain(store));
            h->disk_lock_gen = history_lock_read_gen(fd);
            h->has_disk_lock_gen = true;
        }
        history_store_release(store);
    } else {
        history_persistence_error(h);
    }
    history_unlock(fd);
}

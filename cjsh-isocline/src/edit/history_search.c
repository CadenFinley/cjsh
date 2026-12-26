/*
  history_search.c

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

/* Prefix, substring, and fuzzy history search with metadata filters.
   This file is included in history.c. */

ic_private bool history_search(const history_t* h, ssize_t from, const char* search, bool backward,
                               ssize_t* hidx, ssize_t* hpos) {
    if (h == NULL || search == NULL || history_is_disabled(h)) {
        return false;
    }
    history_snapshot_t snap = {0};
    history_t* mutable_h = (history_t*)h;
    if (!history_snapshot_load(mutable_h, &snap, true)) {
        return false;
    }

    const char* p = NULL;
    ssize_t found = -1;
    const ssize_t total = history_snapshot_count(&snap);

    if (backward) {
        for (ssize_t i = from; i < total; i++) {
            const history_entry_t* entry = history_snapshot_get(&snap, i);
            const char* cmd = entry != NULL ? entry->command : NULL;
            if (cmd == NULL) {
                continue;
            }
            p = strstr(cmd, search);
            if (p != NULL) {
                found = i;
                break;
            }
        }
    } else {
        for (ssize_t i = from; i >= 0; i--) {
            if (i >= total) {
                continue;
            }
            const history_entry_t* entry = history_snapshot_get(&snap, i);
            const char* cmd = entry != NULL ? entry->command : NULL;
            if (cmd == NULL) {
                continue;
            }
            p = strstr(cmd, search);
            if (p != NULL) {
                found = i;
                break;
            }
        }
    }

    if (found >= 0 && p != NULL) {
        const history_entry_t* entry = history_snapshot_get(&snap, found);
        if (hidx != NULL) {
            *hidx = found;
        }
        if (hpos != NULL && entry != NULL && entry->command != NULL) {
            *hpos = (ssize_t)(p - entry->command);
        }
        history_snapshot_free(mutable_h, &snap);
        return true;
    }

    history_snapshot_free(mutable_h, &snap);
    return false;
}

ic_private bool history_search_prefix(const history_t* h, ssize_t from, const char* prefix,
                                      bool backward, ssize_t* hidx) {
    if (prefix == NULL || h == NULL || history_is_disabled(h)) {
        return false;
    }

    history_snapshot_t snap = {0};
    history_t* mutable_h = (history_t*)h;
    if (!history_snapshot_load(mutable_h, &snap, true)) {
        return false;
    }

    const ssize_t total = history_snapshot_count(&snap);
    const size_t prefix_len = strlen(prefix);
    if (prefix_len == 0) {
        bool result = false;
        if (backward) {
            if (from < total) {
                if (hidx != NULL) {
                    *hidx = from;
                }
                result = true;
            }
        } else {
            if (from >= 0) {
                if (hidx != NULL) {
                    *hidx = from;
                }
                result = true;
            }
        }
        history_snapshot_free(mutable_h, &snap);
        return result;
    }

    if (backward) {
        for (ssize_t i = from; i < total; i++) {
            const history_entry_t* e = history_snapshot_get(&snap, i);
            const char* entry = e != NULL ? e->command : NULL;
            if (entry != NULL && strncmp(entry, prefix, prefix_len) == 0) {
                if (hidx != NULL) {
                    *hidx = i;
                }
                history_snapshot_free(mutable_h, &snap);
                return true;
            }
        }
    } else {
        for (ssize_t i = from; i >= 0; i--) {
            if (i >= total) {
                continue;
            }
            const history_entry_t* e = history_snapshot_get(&snap, i);
            const char* entry = e != NULL ? e->command : NULL;
            if (entry != NULL && strncmp(entry, prefix, prefix_len) == 0) {
                if (hidx != NULL) {
                    *hidx = i;
                }
                history_snapshot_free(mutable_h, &snap);
                return true;
            }
        }
    }

    history_snapshot_free(mutable_h, &snap);
    return false;
}

static int compare_matches(const void* a, const void* b) {
    const history_match_t* ma = (const history_match_t*)a;
    const history_match_t* mb = (const history_match_t*)b;

    if (mb->score != ma->score) {
        return mb->score - ma->score;
    }

    return (int)(mb->hidx - ma->hidx);
}

// The heap root is the match to drop first: the lowest score, and then the oldest entry.
static bool history_match_is_worse(const history_match_t* a, const history_match_t* b) {
    return a->score < b->score || (a->score == b->score && a->hidx > b->hidx);
}

static void history_match_heap_sift_down(history_match_t* heap, ssize_t count, ssize_t i) {
    while (true) {
        ssize_t worst = i;
        const ssize_t left = 2 * i + 1;
        const ssize_t right = left + 1;
        if (left < count && history_match_is_worse(&heap[left], &heap[worst])) {
            worst = left;
        }
        if (right < count && history_match_is_worse(&heap[right], &heap[worst])) {
            worst = right;
        }
        if (worst == i) {
            return;
        }
        const history_match_t tmp = heap[i];
        heap[i] = heap[worst];
        heap[worst] = tmp;
        i = worst;
    }
}

static void history_query_filters_free(history_t* h, history_query_filter_t* filters,
                                       size_t filter_count) {
    if (h == NULL || filters == NULL) {
        return;
    }
    for (size_t i = 0; i < filter_count; ++i) {
        mem_free(h->mem, filters[i].key);
        mem_free(h->mem, filters[i].value);
    }
    mem_free(h->mem, filters);
}

typedef enum {
    HISTORY_QUERY_TEXT,
    HISTORY_QUERY_METADATA,
    HISTORY_QUERY_ERROR
} history_query_token_t;

static history_query_token_t history_parse_metadata_filter_token(history_t* h, const char* token,
                                                                 size_t len,
                                                                 history_query_filter_t** filters,
                                                                 size_t* count, size_t* capacity) {
    const char* end = token + len;
    const char* delimiter = memchr(token, '=', len);
    size_t separator_length = 1;
    for (size_t i = 0; i + 1 < len; ++i) {
        if (token[i] == ':' && token[i + 1] == ':') {
            delimiter = token + i;
            separator_length = 2;
            break;
        }
    }
    if (delimiter == NULL || delimiter == token) {
        return HISTORY_QUERY_TEXT;
    }
    const char* value = delimiter + separator_length;
    if (value == end) {
        // Ignore an unfinished key:: filter while the user types its value.
        return separator_length == 2 ? HISTORY_QUERY_METADATA : HISTORY_QUERY_TEXT;
    }
    const size_t key_length = (size_t)(delimiter - token);
    if (memchr(token, '=', key_length) != NULL) {
        return HISTORY_QUERY_TEXT;
    }
    if (*count == *capacity) {
        size_t next_capacity = (*capacity == 0 ? 4 : *capacity * 2);
        history_query_filter_t* resized =
            mem_realloc_tp(h->mem, history_query_filter_t, *filters, (ssize_t)next_capacity);
        if (resized == NULL) {
            return HISTORY_QUERY_ERROR;
        }
        *filters = resized;
        *capacity = next_capacity;
    }
    history_query_filter_t* filter = &(*filters)[*count];
    filter->key = mem_strndup(h->mem, token, (ssize_t)key_length);
    filter->value = mem_strndup(h->mem, value, (ssize_t)(end - value));
    if (filter->key == NULL || filter->value == NULL) {
        mem_free(h->mem, filter->key);
        mem_free(h->mem, filter->value);
        return HISTORY_QUERY_ERROR;
    }
    (*count)++;
    return HISTORY_QUERY_METADATA;
}

static bool history_entry_matches_filters(const history_entry_t* entry,
                                          const history_query_filter_t* filters,
                                          size_t filter_count) {
    if (filter_count == 0) {
        return true;
    }
    if (entry == NULL) {
        return false;
    }
    for (size_t i = 0; i < filter_count; ++i) {
        const char* value = history_entry_get_metadata(entry, filters[i].key);
        if (value == NULL || strcmp(value, filters[i].value) != 0) {
            return false;
        }
    }
    return true;
}

ic_private bool history_snapshot_fuzzy_search(const history_t* h, const history_snapshot_t* snap,
                                              const char* query, history_match_t* matches,
                                              ssize_t max_matches, ssize_t* match_count,
                                              bool* metadata_filter_applied, bool case_sensitive) {
    if (metadata_filter_applied) {
        *metadata_filter_applied = false;
    }
    if (match_count) {
        *match_count = 0;
    }
    if (h == NULL || snap == NULL || query == NULL || matches == NULL || max_matches <= 0 ||
        history_is_disabled(h)) {
        return false;
    }

    history_t* mutable_h = (history_t*)h;
    history_query_filter_t* filters = NULL;
    size_t filter_count = 0;
    size_t filter_capacity = 0;
    char* sanitized_query = NULL;
    bool has_metadata_token = false;
    size_t sanitized_len = 0;

    ssize_t original_query_len = ic_strlen(query);
    if (original_query_len < 0) {
        original_query_len = 0;
    }
    sanitized_query = mem_malloc_tp_n(mutable_h->mem, char, (size_t)original_query_len + 1);
    if (sanitized_query != NULL) {
        sanitized_query[0] = '\0';
    }

    const char* cursor = query;
    while (*cursor != '\0') {
        while (*cursor != '\0' && isspace((unsigned char)*cursor)) {
            cursor++;
        }

        const char* token_start = cursor;
        while (*cursor != '\0' && !isspace((unsigned char)*cursor)) {
            cursor++;
        }

        size_t token_len = (size_t)(cursor - token_start);
        if (token_len == 0) {
            break;
        }

        history_query_token_t parsed = history_parse_metadata_filter_token(
            mutable_h, token_start, token_len, &filters, &filter_count, &filter_capacity);
        if (parsed == HISTORY_QUERY_ERROR ||
            (parsed == HISTORY_QUERY_METADATA && sanitized_query == NULL)) {
            history_query_filters_free(mutable_h, filters, filter_count);
            mem_free(mutable_h->mem, sanitized_query);
            return false;
        }
        if (parsed == HISTORY_QUERY_METADATA) {
            has_metadata_token = true;
            continue;
        }

        if (sanitized_query != NULL) {
            if (sanitized_len > 0) {
                sanitized_query[sanitized_len++] = ' ';
            }
            ic_memcpy(sanitized_query + sanitized_len, token_start, (ssize_t)token_len);
            sanitized_len += token_len;
            sanitized_query[sanitized_len] = '\0';
        }
    }

    const char* effective_query = has_metadata_token ? sanitized_query : query;

    if (filter_count > 0 && metadata_filter_applied != NULL) {
        *metadata_filter_applied = true;
    }

    ssize_t count = 0;

    if (effective_query[0] == '\0') {
        for (ssize_t offset = 0; offset < snap->count && count < max_matches; offset++) {
            const history_entry_t* entry = history_snapshot_get(snap, offset);
            if (entry == NULL || entry->command == NULL) {
                continue;
            }
            if (!history_entry_matches_filters(entry, filters, filter_count)) {
                continue;
            }

            matches[count].hidx = offset;
            matches[count].score = (int)(100 - offset);
            matches[count].match_pos = 0;
            matches[count].match_len = 0;
            count++;
        }
    } else {
        for (ssize_t offset = 0; offset < snap->count; offset++) {
            const history_entry_t* entry = history_snapshot_get(snap, offset);
            if (entry == NULL || entry->command == NULL) {
                continue;
            }
            if (!history_entry_matches_filters(entry, filters, filter_count)) {
                continue;
            }

            ssize_t mpos = 0;
            ssize_t mlen = 0;
            int score =
                ic_fuzzy_match_score(entry->command, effective_query, &mpos, &mlen, case_sensitive);

            if (score != IC_FUZZY_NO_MATCH) {
                score += (int)(offset / 10);

                const history_match_t match = {
                    .hidx = offset, .score = score, .match_pos = mpos, .match_len = mlen};
                if (count < max_matches) {
                    matches[count++] = match;
                    if (count == max_matches) {
                        // Full: keep the worst match at the root of a min-heap. Each later
                        // match then costs O(log k) instead of a scan of all k matches.
                        for (ssize_t j = count / 2; j-- > 0;) {
                            history_match_heap_sift_down(matches, count, j);
                        }
                    }
                } else if (score > matches[0].score) {
                    matches[0] = match;
                    history_match_heap_sift_down(matches, count, 0);
                }
            }
        }
    }

    if (count > 1 && effective_query[0] != '\0') {
        qsort(matches, count, sizeof(history_match_t), compare_matches);
    }

    if (match_count) {
        *match_count = count;
    }

    if (sanitized_query != NULL) {
        mem_free(mutable_h->mem, sanitized_query);
    }
    history_query_filters_free(mutable_h, filters, filter_count);

    return count > 0;
}

ic_private bool history_fuzzy_search_with_case(const history_t* h, const char* query,
                                               history_match_t* matches, ssize_t max_matches,
                                               ssize_t* match_count, bool* metadata_filter_applied,
                                               bool case_sensitive) {
    history_snapshot_t snap = {0};
    const bool loaded = h != NULL && query != NULL && matches != NULL && max_matches > 0 &&
                        history_snapshot_load((history_t*)h, &snap, true);
    const bool found =
        history_snapshot_fuzzy_search(h, loaded ? &snap : NULL, query, matches, max_matches,
                                      match_count, metadata_filter_applied, case_sensitive);
    history_snapshot_free((history_t*)h, &snap);
    return found;
}

ic_private bool history_fuzzy_search(const history_t* h, const char* query,
                                     history_match_t* matches, ssize_t max_matches,
                                     ssize_t* match_count, bool* metadata_filter_applied) {
    history_t* mutable_h = (history_t*)h;
    const bool case_sensitive = history_is_fuzzy_case_sensitive(mutable_h);
    return history_fuzzy_search_with_case(h, query, matches, max_matches, match_count,
                                          metadata_filter_applied, case_sensitive);
}

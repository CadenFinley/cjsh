/*
  editline_spell.c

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

/* Spelling correction for the current word.
   This file is included in editline.c. */

static bool edit_complete(ic_env_t* env, editor_t* eb, ssize_t idx);

static ssize_t edit_find_word_start(const char* input, ssize_t pos) {
    ssize_t start = pos;
    while (start > 0) {
        ssize_t prev = str_prev_ofs(input, start, NULL);
        if (prev <= 0) {
            break;
        }
        if (ic_char_is_separator(input + start - prev, (long)prev)) {
            break;
        }
        start -= prev;
    }
    return start;
}

static bool edit_completion_is_current_word_spell(ic_env_t* env, editor_t* eb, ssize_t index,
                                                  const char** replacement_out,
                                                  ssize_t* word_start_out) {
    if (replacement_out != NULL) {
        *replacement_out = NULL;
    }
    if (word_start_out != NULL) {
        *word_start_out = 0;
    }
    if (env == NULL || eb == NULL || eb->input == NULL || env->completions == NULL ||
        eb->pos <= 0) {
        return false;
    }

    const char* source = completions_get_source(env->completions, index);
    if (source == NULL || strcmp(source, "spell") != 0) {
        return false;
    }

    const char* input = sbuf_string(eb->input);
    if (input == NULL) {
        return false;
    }

    ssize_t input_len = ic_strlen(input);
    ssize_t next_len = str_next_ofs(input, input_len, eb->pos, NULL);
    if (next_len > 0 && !ic_char_is_separator(input + eb->pos, (long)next_len)) {
        return false;
    }

    ssize_t word_start = edit_find_word_start(input, eb->pos);
    if (word_start < 0 || word_start >= eb->pos) {
        return false;
    }

    const char* replacement = NULL;
    ssize_t replacement_start = 0;
    if (!completions_get_apply_range(env->completions, index, input, eb->pos, &replacement,
                                     &replacement_start, NULL) ||
        replacement == NULL || replacement[0] == '\0' || replacement_start != word_start) {
        return false;
    }

    if (replacement_out != NULL) {
        *replacement_out = replacement;
    }
    if (word_start_out != NULL) {
        *word_start_out = word_start;
    }
    return true;
}

static inline char ascii_tolower_char(char c) {
    if (c >= 'A' && c <= 'Z') {
        return (char)(c + ('a' - 'A'));
    }
    return c;
}

static size_t levenshtein_casefold(alloc_t* mem, const char* left, const char* right) {
    if (left == NULL || right == NULL) {
        return SIZE_MAX;
    }
    size_t len_left = strlen(left);
    size_t len_right = strlen(right);
    if (len_left == 0) {
        return len_right;
    }
    if (len_right == 0) {
        return len_left;
    }

    size_t* prev = mem_malloc_tp_n(mem, size_t, len_right + 1);
    size_t* curr = mem_malloc_tp_n(mem, size_t, len_right + 1);
    if (prev == NULL || curr == NULL) {
        mem_free(mem, prev);
        mem_free(mem, curr);
        return SIZE_MAX;
    }

    for (size_t j = 0; j <= len_right; ++j) {
        prev[j] = j;
    }

    for (size_t i = 1; i <= len_left; ++i) {
        curr[0] = i;
        char cl = ascii_tolower_char(left[i - 1]);
        for (size_t j = 1; j <= len_right; ++j) {
            char cr = ascii_tolower_char(right[j - 1]);
            size_t cost = (cl == cr ? 0 : 1);
            size_t deletion = prev[j] + 1;
            size_t insertion = curr[j - 1] + 1;
            size_t substitution = prev[j - 1] + cost;
            size_t best = deletion;
            if (insertion < best) {
                best = insertion;
            }
            if (substitution < best) {
                best = substitution;
            }
            curr[j] = best;
        }
        size_t* tmp = prev;
        prev = curr;
        curr = tmp;
    }

    size_t result = prev[len_right];
    mem_free(mem, prev);
    mem_free(mem, curr);
    return result;
}

static size_t edit_spell_threshold(size_t left_len, size_t right_len) {
    size_t max_len = (left_len > right_len ? left_len : right_len);
    if (max_len <= 2) {
        return 1;
    }
    if (max_len <= 4) {
        return 1;
    }
    if (max_len <= 6) {
        return 2;
    }
    return max_len / 2;
}

static ssize_t edit_best_spell_candidate(ic_env_t* env, const char* original_word, ssize_t count,
                                         const char* required_source) {
    ssize_t best_index = -1;
    size_t best_distance = SIZE_MAX;
    long best_length_diff = LONG_MAX;
    const ssize_t original_len = ic_strlen(original_word);
    ssize_t best_length = 0;
    for (ssize_t i = 0; i < count; ++i) {
        if (required_source != NULL) {
            const char* source = completions_get_source(env->completions, i);
            if (source == NULL || strcmp(source, required_source) != 0) {
                continue;
            }
        }
        const char* replacement = completions_get_replacement(env->completions, i);
        if (replacement == NULL || *replacement == '\0') {
            continue;
        }
        const size_t distance = levenshtein_casefold(env->mem, original_word, replacement);
        if (distance == SIZE_MAX) {
            continue;
        }
        const ssize_t length = ic_strlen(replacement);
        const long length_diff = labs((long)length - (long)original_len);
        if (distance < best_distance ||
            (distance == best_distance && length_diff < best_length_diff)) {
            best_index = i;
            best_distance = distance;
            best_length_diff = length_diff;
            best_length = length;
        }
    }
    return best_index >= 0 &&
                   best_distance <= edit_spell_threshold((size_t)original_len, (size_t)best_length)
               ? best_index
               : -1;
}

static bool edit_try_spell_correct(ic_env_t* env, editor_t* eb) {
    if (!env->spell_correct) {
        return false;
    }

    const char* input = sbuf_string(eb->input);
    if (input == NULL) {
        return false;
    }
    ssize_t pos = eb->pos;
    if (pos <= 0) {
        return false;
    }

    ssize_t prev = str_prev_ofs(input, pos, NULL);
    if (prev <= 0) {
        return false;
    }
    if (ic_char_is_separator(input + pos - prev, (long)prev)) {
        return false;
    }

    ssize_t word_start = edit_find_word_start(input, pos);
    if (word_start < 0 || word_start >= pos) {
        return false;
    }

    ssize_t word_len = pos - word_start;
    char* original_word = mem_strndup(env->mem, input + word_start, word_len);
    if (original_word == NULL) {
        return false;
    }

    editor_start_modify(eb);
    sbuf_delete_from_to(eb->input, word_start, pos);
    eb->pos = word_start;

    ssize_t candidate_count = completions_generate(env, env->completions, sbuf_string(eb->input),
                                                   eb->pos, IC_MAX_COMPLETIONS_TO_TRY);
    if (candidate_count <= 0) {
        editor_undo_restore(eb, false);
        completions_clear(env->completions);
        mem_free(env->mem, original_word);
        return false;
    }

    const ssize_t best_index = edit_best_spell_candidate(env, original_word, candidate_count, NULL);
    const bool applied = best_index >= 0 && edit_complete(env, eb, best_index);

    if (!applied) {
        editor_undo_restore(eb, false);
    }
    completions_clear(env->completions);
    mem_free(env->mem, original_word);
    return applied;
}

static bool edit_try_spell_correct_on_enter(ic_env_t* env, editor_t* eb) {
    if (env == NULL || eb == NULL) {
        return false;
    }
    if (!env->spell_correct || !env->spell_correct_on_enter) {
        return false;
    }

    const char* input = sbuf_string(eb->input);
    if (input == NULL || eb->pos <= 0) {
        return false;
    }

    ssize_t prev = str_prev_ofs(input, eb->pos, NULL);
    if (prev <= 0) {
        return false;
    }
    if (ic_char_is_separator(input + eb->pos - prev, (long)prev)) {
        return false;
    }

    ssize_t count =
        completions_generate(env, env->completions, input, eb->pos, IC_MAX_COMPLETIONS_TO_TRY);
    bool applied = false;
    if (count == 1 && completions_all_sources_equal(env->completions, "spell")) {
        applied = edit_complete(env, eb, 0);
    }
    completions_clear(env->completions);
    return applied;
}

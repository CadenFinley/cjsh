/*
  test_isocline_optimizations.c

  This file is part of cjsh, CJ's Shell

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

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <fcntl.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include "common.h"
#include "completions.h"
#include "env.h"
#include "env_internal.h"
#include "fuzzy_match.h"
#include "history.h"
#include "isocline.h"
#include "keybindings.h"
#include "keycodes.h"
#include "stringbuf.h"
#include "undo.h"
#include "unicode.h"

#define CHECK(condition)                                                          \
    do {                                                                          \
        if (!(condition)) {                                                       \
            (void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
            exit(EXIT_FAILURE);                                                   \
        }                                                                         \
    } while (0)

// Track requested memory rather than wall-clock thresholds, so regression checks
// remain deterministic under ASan and on slow/shared CI runners.
typedef union allocation_header_u {
    size_t size;
    max_align_t alignment;
} allocation_header_t;

static struct {
    size_t attempts;
    size_t reallocations;
    size_t requested;
    size_t live_bytes;
    size_t peak_bytes;
    size_t live_blocks;
    size_t fail_at;
    size_t fail_size;
    size_t write_at;     // Append `written_text` to a file, as a program that uses no lock does.
    bool write_at_each;  // Do the same at each allocation.
    const char* written_file;
    const char* written_text;
    bool write_at_rename;
    bool write_at_append;
    const char* replace_at_open;  // Rename this file to `written_file` before an open to change it.
} allocation;

static void write_from_another_program(void) {
    FILE* file = fopen(allocation.written_file, "a");
    CHECK(file != NULL && fputs(allocation.written_text, file) >= 0);
    CHECK(fclose(file) == 0);
}

// A file system can give a new file the inode number of a removed file. Count the renames to
// find out whether the history file was replaced.
static size_t rename_count;

// Replace the library function to count renames and to change the file immediately before one.
// NOLINTNEXTLINE(readability-inconsistent-declaration-parameter-name)
int rename(const char* from, const char* to) {
    if (allocation.write_at_rename) {
        allocation.write_at_rename = false;
        write_from_another_program();
    }
    rename_count++;
    return renameat(AT_FDCWD, from, AT_FDCWD, to);  // NOLINT(misc-include-cleaner)
}

// Replace the library function to change the file immediately before an append.
// NOLINTNEXTLINE(readability-inconsistent-declaration-parameter-name)
ssize_t write(int fd, const void* data, size_t size) {
    if (allocation.write_at_append) {
        allocation.write_at_append = false;
        write_from_another_program();
    }
    const struct iovec part = {.iov_base = (void*)data, .iov_len = size};
    return writev(fd, &part, 1);
}

// Replace the library function to replace the file immediately before it is opened to change it.
// NOLINTNEXTLINE(readability-inconsistent-declaration-parameter-name)
int open(const char* path, int flags, ...) {
    mode_t mode = 0;
    if ((flags & O_CREAT) != 0) {
        va_list args;
        va_start(args, flags);
        mode = (mode_t)va_arg(args, int);
        va_end(args);
    }
    if (allocation.replace_at_open != NULL && (flags & O_ACCMODE) == O_WRONLY &&
        (flags & O_APPEND) == 0) {
        const char* replacement = allocation.replace_at_open;
        allocation.replace_at_open = NULL;
        CHECK(renameat(AT_FDCWD, replacement, AT_FDCWD, allocation.written_file) == 0);
    }
    return openat(AT_FDCWD, path, flags, mode);
}

static bool allocation_fails(size_t size) {
    allocation.attempts++;
    if (allocation.write_at_each || allocation.attempts == allocation.write_at) {
        write_from_another_program();
    }
    return allocation.attempts == allocation.fail_at ||
           (allocation.fail_size != 0 && size == allocation.fail_size);
}

static void record_allocation(size_t old_size, size_t size) {
    allocation.requested += size;
    allocation.live_bytes = allocation.live_bytes - old_size + size;
    if (allocation.live_bytes > allocation.peak_bytes) {
        allocation.peak_bytes = allocation.live_bytes;
    }
}

static void* tracked_malloc(size_t size) {
    if (allocation_fails(size)) {
        return NULL;
    }
    allocation_header_t* header = malloc(sizeof(*header) + size);
    if (header == NULL) {
        return NULL;
    }
    header->size = size;
    allocation.live_blocks++;
    record_allocation(0, size);
    return header + 1;
}

static void* tracked_realloc(void* ptr, size_t size) {
    allocation.reallocations++;
    if (ptr == NULL) {
        return tracked_malloc(size);
    }
    if (allocation_fails(size)) {
        return NULL;
    }
    allocation_header_t* old = (allocation_header_t*)ptr - 1;
    size_t old_size = old->size;
    allocation_header_t* header = realloc(old, sizeof(*header) + size);
    if (header == NULL) {
        return NULL;
    }
    header->size = size;
    record_allocation(old_size, size);
    return header + 1;
}

static void tracked_free(void* ptr) {
    if (ptr != NULL) {
        allocation_header_t* header = (allocation_header_t*)ptr - 1;
        allocation.live_bytes -= header->size;
        allocation.live_blocks--;
        free(header);
    }
}

static alloc_t allocator = {tracked_malloc, tracked_realloc, tracked_free};
static bool track_environment_allocations;

ic_private alloc_t ic_default_allocator(void) {
    return track_environment_allocations ? allocator : (alloc_t){malloc, realloc, free};
}

static void reset_measurements(void) {
    allocation.attempts = 0;
    allocation.reallocations = 0;
    allocation.requested = 0;
    allocation.peak_bytes = allocation.live_bytes;
    allocation.fail_at = 0;
    allocation.fail_size = 0;
}

static bool test_terminal_queries_without_environment(void) {
    size_t cursor_pos = 17;
    CHECK(!ic_get_cursor_pos(&cursor_pos) && cursor_pos == 17);
    CHECK(!ic_current_loop_refresh_status());
    CHECK(ic_term_get_color_bits() == 4);
    CHECK(!ic_queue_notification("editor unavailable"));
    CHECK(!ic_enable_terminal_region_marking(true));

    FILE* output = tmpfile();
    CHECK(output != NULL && fflush(stdout) == 0);
    const int saved = dup(STDOUT_FILENO);
    CHECK(saved >= 0 && dup2(fileno(output), STDOUT_FILENO) >= 0);
    ic_style_def("example", "b");
    ic_style_open("example");
    ic_print("text");
    ic_println("line");
    ic_printf("%d", 42);
    ic_style_close();
    ic_term_style("example");
    ic_term_color_ansi(true, 1);
    ic_term_color_rgb(false, 0xff0000);
    ic_term_underline_color_ansi(2);
    ic_term_underline_color_rgb(0x00ff00);
    ic_term_bold(true);
    ic_term_italic(true);
    ic_term_underline(true);
    ic_term_reverse(true);
    ic_term_write("text");
    ic_term_writeln("line");
    ic_term_writef("%d", 42);
    ic_term_reset();
    ic_term_flush();
    const bool silent = fflush(stdout) == 0 && ftell(output) == 0;
    CHECK(dup2(saved, STDOUT_FILENO) >= 0);
    close(saved);
    CHECK(fclose(output) == 0);
    CHECK(silent);
    return true;
}

static bool test_options_without_environment_memory(void) {
    CHECK(ic_get_env_if_initialized() == NULL);
    track_environment_allocations = true;
    allocation.fail_size = sizeof(alloc_t);
    CHECK(ic_get_env() == NULL && allocation.live_blocks == 0);
    allocation.fail_size = sizeof(ic_env_t);
    CHECK(ic_get_env() == NULL && allocation.live_blocks == 0);

    bool (*const toggles[])(bool) = {
        ic_enable_multiline,
        ic_enable_multiline_continuation_retention,
        ic_enable_multiline_indent,
        ic_enable_beep,
        ic_enable_color,
        ic_enable_history_auto_add,
        ic_enable_history_duplicates,
        ic_enable_history_tag_expansion,
        ic_enable_completion_auto_menu,
        ic_enable_completion_click_accept,
        ic_enable_auto_tab,
        ic_enable_multiline_expand_on_submit,
        ic_enable_scrollbars,
        ic_enable_line_numbers,
        ic_enable_relative_line_numbers,
        ic_enable_line_numbers_with_continuation_prompt,
        ic_enable_line_number_prompt_replacement,
        ic_enable_current_line_number_highlight,
        ic_enable_visible_whitespace,
        ic_enable_word_wrap,
        ic_enable_hint,
        ic_enable_spell_correct,
        ic_enable_spell_correct_on_enter,
        ic_enable_highlight,
        ic_enable_inline_help,
        ic_enable_status_line_under_menu,
        ic_enable_mouse_clicking,
        ic_enable_mouse_reporting_status_line,
        ic_enable_inline_right_prompt_cursor_follow,
        ic_enable_brace_matching,
        ic_enable_brace_insertion,
        ic_enable_typeahead,
    };
    for (size_t i = 0; i < sizeof(toggles) / sizeof(toggles[0]); ++i) {
        CHECK(!toggles[i](true));
    }
    CHECK(!ic_completion_click_accept_is_enabled());
    CHECK(!ic_line_numbers_are_enabled() && !ic_line_numbers_are_relative());
    CHECK(!ic_line_numbers_with_continuation_prompt_are_enabled());
    CHECK(!ic_line_number_prompt_replacement_is_enabled());
    CHECK(!ic_current_line_number_highlight_is_enabled());
    CHECK(!ic_word_wrap_is_enabled());
    CHECK(!ic_inline_right_prompt_follows_cursor());
    CHECK(!ic_hint_is_enabled());
    ic_clear_abbreviations();
    CHECK(!ic_remove_abbreviation("abbr"));
    CHECK(ic_set_completion_menu_max_line_count(4) == 15 &&
          ic_get_completion_menu_max_line_count() == 15);
    CHECK(ic_enable_history_fuzzy_case_sensitive(false));
    CHECK(ic_history_fuzzy_search_is_case_sensitive());
    CHECK(ic_set_history_preview_lines(7) == 0 && ic_get_history_preview_lines() == 0);
    CHECK(ic_set_completion_preview_lines(7) == 0 && ic_get_completion_preview_lines() == 0);
    CHECK(ic_set_multiline_start_line_count(7) == 1 && ic_get_multiline_start_line_count() == 1);
    CHECK(ic_set_multiline_max_line_count(7) == 15 && ic_get_multiline_max_line_count() == 15);
    CHECK(ic_set_multiline_bottom_line_count(7) == 3 && ic_get_multiline_bottom_line_count() == 3);
    CHECK(ic_set_hint_delay(7) == 0 && ic_set_idle_timeout(7) == 0);
    CHECK(ic_set_menu_highlight_mode(IC_MENU_HIGHLIGHT_ALL) == IC_MENU_HIGHLIGHT_NONE);
    CHECK(ic_get_menu_highlight_mode() == IC_MENU_HIGHLIGHT_NONE);
    CHECK(ic_set_status_hint_mode(IC_STATUS_HINT_OFF) == IC_STATUS_HINT_NORMAL);
    CHECK(ic_get_status_hint_mode() == IC_STATUS_HINT_NORMAL);
    CHECK(ic_set_mouse_clicking_mode(IC_MOUSE_CLICKING_SMART) == IC_MOUSE_CLICKING_DISABLED);
    CHECK(ic_get_mouse_clicking_mode() == IC_MOUSE_CLICKING_DISABLED);
    const char* sort_key = "directory";
    CHECK(!ic_set_history_search_sort(IC_HISTORY_SEARCH_SORT_METADATA_ASC, sort_key));
    CHECK(ic_get_history_search_sort(&sort_key) == IC_HISTORY_SEARCH_SORT_RECENT &&
          sort_key == NULL);

    ic_key_action_t action = IC_KEY_ACTION_CURSOR_LEFT;
    CHECK(!ic_bind_key('j', IC_KEY_ACTION_NONE));
    CHECK(!ic_get_key_binding('j', &action) && action == IC_KEY_ACTION_CURSOR_LEFT);
    CHECK(!ic_clear_key_binding('j'));
    ic_reset_key_bindings();
    CHECK(ic_list_key_bindings(NULL, 0) == 0);
    CHECK(!ic_set_key_binding_profile("vim"));
    CHECK(strcmp(ic_get_key_binding_profile(), "emacs") == 0);
    ic_prepare_terminal_for_command();
    ic_recover_terminal();
    ic_set_typeahead_capture_allowed_callback(NULL, NULL);
    ic_typeahead_clear();
    CHECK(!ic_typeahead_is_enabled());
    CHECK(!ic_typeahead_capture_available_input());
    CHECK(!ic_typeahead_discard());

    CHECK(test_terminal_queries_without_environment());
    ic_set_history(NULL, 0);
    ic_history_add("echo hello");
    ic_history_remove_last();
    ic_history_clear();
    ic_set_prompt_refresh(0, NULL, NULL);
    ic_set_tty_esc_delay(10, 10);
    ic_set_default_highlighter(NULL, NULL);
    ic_set_unhandled_key_handler(NULL, NULL);
    ic_set_check_for_continuation_or_return_callback(NULL, NULL);
    ic_set_status_message_callback(NULL, NULL);
    ic_set_command_palette_entry_handler(NULL, NULL);
    CHECK(!ic_set_command_palette_entries(NULL, 0));
    ic_clear_command_palette_entries();
    ic_set_matching_braces("()");
    ic_set_insertion_braces("[]");
    CHECK(ic_strdup("prompt") == NULL);
    ic_free(NULL);
    ic_set_prompt_marker(">", "|");
    ic_set_prompt_eol_mark("!");
    ic_set_history_search_prompt("history");
    ic_set_command_palette_prompt("commands");
    ic_set_whitespace_marker(".");
    CHECK(ic_get_prompt_marker() == NULL && ic_get_continuation_prompt_marker() == NULL);
    CHECK(ic_get_history_search_prompt() == NULL && ic_get_command_palette_prompt() == NULL);
    CHECK(ic_get_whitespace_marker() == NULL && ic_malloc(10) == NULL);
    CHECK(ic_get_env_if_initialized() == NULL && allocation.live_blocks == 0);

    allocation.fail_size = 0;
    track_environment_allocations = false;
    CHECK(ic_get_env() != NULL);
    return true;
}

static bool test_option_updates_survive_allocation_failure(void) {
    ic_env_t* env = ic_get_env();
    CHECK(env != NULL);
    alloc_t* original_allocator = env->mem;
    ic_clear_command_palette_entries();
    ic_clear_abbreviations();
    CHECK(ic_set_history_search_sort(IC_HISTORY_SEARCH_SORT_RECENT, NULL));
    env->mem = &allocator;

    allocation.fail_at = allocation.attempts + 1;
    CHECK(ic_strdup("initial input") == NULL);
    allocation.fail_at = 0;
    const char* copy = ic_strdup("initial input");
    CHECK(copy != NULL && strcmp(copy, "initial input") == 0);
    ic_free((void*)copy);

    const ic_command_palette_entry_t replacement[] = {
        {.id = "new-a", .name = "New A", .description = "first", .keywords = "new"},
        {.name = "New B"},
    };
    const size_t initial_attempts = allocation.attempts;
    CHECK(ic_set_command_palette_entries(replacement, 2));
    const size_t copy_attempts = allocation.attempts - initial_attempts;
    CHECK(!ic_set_command_palette_entries(replacement, SIZE_MAX));
    ic_command_palette_entry_t current[2];
    CHECK(ic_list_command_palette_entries(current, 2) == 2);
    CHECK(strcmp(current[1].id, "New B") == 0 && current[1].description[0] == '\0' &&
          current[1].keywords[0] == '\0');

    const ic_command_palette_entry_t original[] = {{.name = "Original"}};
    CHECK(ic_set_command_palette_entries(original, 1));
    const size_t original_blocks = allocation.live_blocks;
    const size_t original_bytes = allocation.live_bytes;
    for (size_t fail = 1; fail <= copy_attempts; ++fail) {
        allocation.fail_at = allocation.attempts + fail;
        CHECK(!ic_set_command_palette_entries(replacement, 2));
        CHECK(allocation.live_blocks == original_blocks && allocation.live_bytes == original_bytes);
        CHECK(ic_list_command_palette_entries(current, 2) == 1);
        CHECK(strcmp(current[0].name, "Original") == 0);
    }
    allocation.fail_at = 0;
    const ic_command_palette_entry_t invalid[] = {{.name = "Copies first"}, {.name = ""}};
    CHECK(!ic_set_command_palette_entries(invalid, 2));
    CHECK(allocation.live_blocks == original_blocks && allocation.live_bytes == original_bytes);
    CHECK(ic_list_command_palette_entries(current, 2) == 1);
    CHECK(strcmp(current[0].name, "Original") == 0);
    ic_clear_command_palette_entries();

    CHECK(ic_set_history_search_sort(IC_HISTORY_SEARCH_SORT_METADATA_ASC, "rank"));
    // The public setter must reject unknown sort modes.
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const ic_history_search_sort_t unknown_sort = (ic_history_search_sort_t)99;
    CHECK(!ic_set_history_search_sort(unknown_sort, "ignored"));
    allocation.fail_at = allocation.attempts + 1;
    CHECK(!ic_set_history_search_sort(IC_HISTORY_SEARCH_SORT_METADATA_DESC, "branch"));
    const char* sort_key = NULL;
    CHECK(ic_get_history_search_sort(&sort_key) == IC_HISTORY_SEARCH_SORT_METADATA_ASC);
    CHECK(sort_key != NULL && strcmp(sort_key, "rank") == 0);
    allocation.fail_at = 0;
    CHECK(ic_set_history_search_sort(IC_HISTORY_SEARCH_SORT_RECENT, NULL));

    allocation.fail_at = allocation.attempts + 1;
    CHECK(!ic_add_abbreviation("first", "echo first"));
    CHECK(!ic_remove_abbreviation("first"));
    allocation.fail_at = 0;
    CHECK(ic_add_abbreviation("first", "echo first"));
    CHECK(ic_add_abbreviation("second", "echo second"));
    CHECK(!ic_remove_abbreviation(""));
    for (size_t fail = 1; fail <= 2; ++fail) {
        const size_t old_blocks = allocation.live_blocks;
        allocation.fail_at = allocation.attempts + fail;
        CHECK(!ic_add_abbreviation("third", "echo third"));
        CHECK(allocation.live_blocks == old_blocks);
        CHECK(!ic_remove_abbreviation("third"));
    }
    allocation.fail_at = allocation.attempts + 1;
    CHECK(!ic_add_abbreviation("first", "echo replaced"));
    CHECK(env->abbreviation_count == 2);
    CHECK(strcmp(env->abbreviations[0].expansion, "echo first") == 0);
    allocation.fail_at = 0;
    CHECK(ic_remove_abbreviation("first"));
    CHECK(env->abbreviation_count == 1);
    CHECK(strcmp(env->abbreviations[0].trigger, "second") == 0);
    CHECK(ic_add_abbreviation("three", "echo 3"));
    CHECK(ic_add_abbreviation("four", "echo 4"));
    CHECK(ic_add_abbreviation("five", "echo 5"));
    allocation.fail_at = allocation.attempts + 1;
    CHECK(!ic_add_abbreviation("six", "echo 6"));
    allocation.fail_at = 0;
    CHECK(ic_add_abbreviation("six", "echo 6"));
    CHECK(ic_remove_abbreviation("six") && ic_remove_abbreviation("second"));
    ic_clear_abbreviations();
    env->mem = original_allocator;
    CHECK(ic_add_abbreviation("abbr", "abbreviate"));
    CHECK(ic_add_abbreviation("unabbr", "unabbreviate"));
    return true;
}

static bool test_key_binding_profile_allocation_failure(void) {
    ic_env_t* env = ic_get_env();
    CHECK(env != NULL && env->key_bindings == NULL);
    alloc_t* original = env->mem;
    env->mem = &allocator;
    allocation.fail_at = allocation.attempts + 1;
    const bool switched = ic_set_key_binding_profile("vim");
    allocation.fail_at = 0;
    env->mem = original;
    CHECK(!switched && ic_list_key_bindings(NULL, 0) == 0);
    CHECK(strcmp(ic_get_key_binding_profile(), "emacs") == 0);

    const ic_keycode_t key = ic_key_char('q');
    CHECK(ic_bind_key(key, IC_KEY_ACTION_CURSOR_LEFT));
    ic_key_action_t action = IC_KEY_ACTION_NONE;
    CHECK(ic_get_key_binding(key, &action) && action == IC_KEY_ACTION_CURSOR_LEFT);
    env->mem = &allocator;
    allocation.fail_at = allocation.attempts + 1;
    const bool reused_storage = ic_set_key_binding_profile("vim");
    allocation.fail_at = 0;
    env->mem = original;
    CHECK(reused_storage && !ic_get_key_binding(key, &action));
    ic_keycode_t vim_key = 0;
    CHECK(ic_parse_key_spec("alt+h", &vim_key));
    CHECK(ic_get_key_binding(vim_key, &action) && action == IC_KEY_ACTION_CURSOR_LEFT);
    CHECK(ic_set_key_binding_profile(NULL));
    return true;
}

static bool test_line_count_limits(void) {
    const struct {
        size_t (*set)(size_t);
        size_t (*get)(void);
        size_t minimum;
    } options[] = {
        {ic_set_multiline_start_line_count, ic_get_multiline_start_line_count, 1},
        {ic_set_multiline_max_line_count, ic_get_multiline_max_line_count, 1},
        {ic_set_multiline_bottom_line_count, ic_get_multiline_bottom_line_count, 0},
        {ic_set_completion_menu_max_line_count, ic_get_completion_menu_max_line_count, 1},
        {ic_set_history_menu_max_line_count, ic_get_history_menu_max_line_count, 1},
        {ic_set_command_palette_max_line_count, ic_get_command_palette_max_line_count, 1},
        {ic_set_custom_menu_max_line_count, ic_get_custom_menu_max_line_count, 1},
    };
    for (size_t i = 0; i < sizeof(options) / sizeof(options[0]); ++i) {
        const size_t original = options[i].get();
        CHECK(options[i].set(0) == original);
        CHECK(options[i].get() == options[i].minimum);
        CHECK(options[i].set(257) == options[i].minimum);
        CHECK(options[i].get() == 256);
        CHECK(options[i].set(original) == 256);
    }
    return true;
}

typedef struct completion_fixture_s {
    completions_t* cms;
    ssize_t count;
    bool failed;
    bool recover_index;
} completion_fixture_t;

static void large_completer(ic_completion_env_t* cenv, const char* prefix) {
    (void)prefix;
    completion_fixture_t* fixture = cenv->arg;
    for (ssize_t i = 0; i < fixture->count; ++i) {
        if (fixture->recover_index && i == 96) {
            allocation.fail_size = 0;
        }
        char name[64];
        (void)snprintf(name, sizeof(name), "common-prefix-%08zd", i);
        if (!completions_add(fixture->cms, name, NULL, "first", "original", 2, 1)) {
            fixture->failed = true;
        }
        // First-wins metadata and insertion order are part of completion behavior.
        if (!completions_add(fixture->cms, name, "duplicate", "second", "duplicate", 9, 9)) {
            fixture->failed = true;
        }
    }
}

static bool verify_completions(completions_t* cms, ssize_t count) {
    CHECK(completions_count(cms) == count);
    completions_sort(cms);
    for (ssize_t i = 0; i < count; ++i) {
        char name[64];
        (void)snprintf(name, sizeof(name), "common-prefix-%08zd", i);
        CHECK(strcmp(completions_get_replacement(cms, i), name) == 0);
        const char* help = NULL;
        CHECK(strcmp(completions_get_display(cms, i, &help), name) == 0);
        CHECK(strcmp(help, "first") == 0);
        CHECK(strcmp(completions_get_source(cms, i), "original") == 0);
        const char* replacement = NULL;
        ssize_t start = -1;
        ssize_t after = -1;
        CHECK(completions_get_apply_range(cms, i, "abcd", 2, &replacement, &start, &after));
        CHECK(start == 0 && after == 1 && strcmp(replacement, name) == 0);
    }
    return true;
}

static bool test_large_completions(void) {
    completions_t* cms = completions_new(&allocator);
    CHECK(cms != NULL);
    completion_fixture_t fixture = {cms, 10000, false, false};
    completions_set_completer(cms, large_completer, &fixture);
    clock_t start = clock();
    CHECK(completions_generate(NULL, cms, "", 0, fixture.count * 2) == fixture.count);
    (void)printf("BENCH completion_10000_with_duplicates_ms=%.3f\n",
                 1000.0 * (double)(clock() - start) / CLOCKS_PER_SEC);
    CHECK(!fixture.failed && verify_completions(cms, fixture.count));
    // Exercise clearing/reuse after a large generation, and regeneration as hints.
    for (int round = 0; round < 3; ++round) {
        completions_clear(cms);
        fixture.count = (round == 1 ? 2000 : 2);
        CHECK(completions_generate_hint(NULL, cms, "", 0, fixture.count * 2) == fixture.count);
        CHECK(!fixture.failed && verify_completions(cms, fixture.count));
    }
    completions_free(cms);
    return true;
}

static void edge_completer(ic_completion_env_t* cenv, const char* prefix) {
    (void)prefix;
    completion_fixture_t* fixture = cenv->arg;
    const char* names[] = {"", "", NULL, NULL, "Case", "case", "\xCE\xBB", "\xCE\xBB", "[x]\\"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        (void)completions_add(fixture->cms, names[i], NULL, NULL, NULL, 0, 0);
    }
}

static bool test_completion_edge_cases_and_budget(void) {
    completions_t* cms = completions_new(&allocator);
    CHECK(cms != NULL);
    completion_fixture_t fixture = {cms, 0, false, false};
    completions_set_completer(cms, edge_completer, &fixture);
    CHECK(completions_generate(NULL, cms, "", 0, 9) == 7);
    CHECK(strcmp(completions_get_replacement(cms, 0), "") == 0);
    CHECK(completions_get_replacement(cms, 1) == NULL);
    CHECK(completions_get_replacement(cms, 2) == NULL);
    CHECK(strcmp(completions_get_replacement(cms, 3), "Case") == 0);
    CHECK(strcmp(completions_get_replacement(cms, 4), "case") == 0);
    CHECK(strcmp(completions_get_replacement(cms, 5), "\xCE\xBB") == 0);
    CHECK(strcmp(completions_get_display(cms, 6, NULL), "\\[x]\\\\") == 0);
    // Duplicate attempts still consume the caller's completion budget.
    CHECK(completions_generate(NULL, cms, "", 0, 2) == 1);
    CHECK(!completions_add(cms, "extra", NULL, NULL, NULL, 0, 0));
    completions_free(cms);
    return true;
}

static bool test_completion_allocation_failures(void) {
    completions_t* cms = completions_new(&allocator);
    CHECK(cms != NULL);
    completion_fixture_t fixture = {cms, 300, false, true};
    completions_set_completer(cms, large_completer, &fixture);
    // Refuse the initial index repeatedly, then permit it after fallback inserts.
    allocation.fail_size = 128 * sizeof(char*);
    CHECK(completions_generate(NULL, cms, "", 0, fixture.count * 2) == fixture.count);
    CHECK(!fixture.failed && verify_completions(cms, fixture.count));
    completions_free(cms);
    for (size_t fail = 1; fail <= 240; ++fail) {
        reset_measurements();
        cms = completions_new(&allocator);
        CHECK(cms != NULL);
        fixture = (completion_fixture_t){cms, 40, false, false};
        completions_set_completer(cms, large_completer, &fixture);
        allocation.fail_at = allocation.attempts + fail;
        (void)completions_generate(NULL, cms, "", 0, 80);
        allocation.fail_at = 0;
        CHECK(completions_count(cms) <= 40);
        for (ssize_t i = 0; i < completions_count(cms); ++i) {
            const char* name = completions_get_replacement(cms, i);
            CHECK(name != NULL);
            for (ssize_t j = 0; j < i; ++j) {
                CHECK(strcmp(name, completions_get_replacement(cms, j)) != 0);
            }
        }
        // A failed insertion or index allocation must not poison the next generation.
        fixture.failed = false;
        CHECK(completions_generate(NULL, cms, "", 0, 80) == 40);
        CHECK(!fixture.failed && verify_completions(cms, 40));
        completions_free(cms);
        CHECK(allocation.live_blocks == 0);
    }
    return true;
}

static bool test_undo_memory_growth(void) {
    editstate_t* states = NULL;
    char input[10001] = {0};
    clock_t start = clock();
    for (ssize_t i = 0; i < 10000; ++i) {
        CHECK(editstate_capture(&allocator, &states, input, i, i));
        input[i] = 'x';
        input[i + 1] = '\0';
    }
    (void)printf("BENCH undo_10000_ms=%.3f requested_bytes=%zu peak_bytes=%zu\n",
                 1000.0 * (double)(clock() - start) / CLOCKS_PER_SEC, allocation.requested,
                 allocation.peak_bytes);
    CHECK(allocation.peak_bytes < 2 * 1024 * 1024);
    CHECK(allocation.requested < 3 * 1024 * 1024);
    for (ssize_t i = 9999; i >= 0; --i) {
        const char* restored = NULL;
        ssize_t pos = -1;
        CHECK(editstate_restore(&allocator, &states, &restored, &pos));
        input[i] = '\0';
        CHECK(pos == i && strcmp(restored, input) == 0);
        tracked_free((void*)restored);
    }
    CHECK(states == NULL);
    return true;
}

typedef struct model_state_s {
    char* input;
    ssize_t pos;
} model_state_t;

typedef struct model_stack_s {
    editstate_t* actual;
    model_state_t expected[4096];
    size_t count;
} model_stack_t;

static bool model_capture(model_stack_t* stack, const char* input, ssize_t pos) {
    CHECK(stack->count < 4096);
    const size_t len = strlen(input);
    char* copy = malloc(len + 1);
    CHECK(copy != NULL);
    memcpy(copy, input, len + 1);
    CHECK(editstate_capture(&allocator, &stack->actual, input, (ssize_t)len, pos));
    stack->expected[stack->count++] = (model_state_t){copy, pos};
    return true;
}

static bool model_restore(model_stack_t* stack, char* input, ssize_t* pos) {
    CHECK(stack->count > 0);
    model_state_t expected = stack->expected[--stack->count];
    const char* restored = NULL;
    CHECK(editstate_restore(&allocator, &stack->actual, &restored, pos));
    CHECK(*pos == expected.pos && strcmp(restored, expected.input) == 0);
    memcpy(input, restored, strlen(restored) + 1);
    tracked_free((void*)restored);
    free(expected.input);
    return true;
}

static void model_clear(model_stack_t* stack) {
    editstate_done(&allocator, &stack->actual);
    while (stack->count > 0) {
        free(stack->expected[--stack->count].input);
    }
}

static uint32_t next_random(uint32_t* state) {
    *state = *state * UINT32_C(1664525) + UINT32_C(1013904223);
    return *state;
}

static bool test_undo_randomized_roundtrips(void) {
    model_stack_t undo = {0};
    model_stack_t redo = {0};
    char input[1024] = "start \xCE\xBB \xF0\x9F\x8C\x8D\nend";
    ssize_t pos = 0;
    uint32_t rng = UINT32_C(731);
    for (size_t step = 0; step < 12000; ++step) {
        unsigned action = next_random(&rng) % 10;
        if (action < 3 && undo.count > 0) {
            CHECK(model_capture(&redo, input, pos));
            CHECK(model_restore(&undo, input, &pos));
        } else if (action < 5 && redo.count > 0) {
            CHECK(model_capture(&undo, input, pos));
            CHECK(model_restore(&redo, input, &pos));
        } else {
            CHECK(model_capture(&undo, input, pos));
            model_clear(&redo);
            size_t len = strlen(input);
            size_t at = next_random(&rng) % (len + 1);
            size_t removed = next_random(&rng) % (len - at + 1);
            size_t added = next_random(&rng) % 16;
            CHECK(len - removed + added < sizeof(input));
            memmove(input + at + added, input + at + removed, len - at - removed + 1);
            for (size_t i = 0; i < added; ++i) {
                input[at + i] = (i % 7 == 0 ? '\n' : (char)('a' + next_random(&rng) % 26));
            }
            pos = (ssize_t)(at + added);
        }
        if (undo.count > 3000) {
            model_clear(&undo);
        }
    }
    while (undo.count > 0) {
        CHECK(model_restore(&undo, input, &pos));
    }
    while (redo.count > 0) {
        CHECK(model_restore(&redo, input, &pos));
    }
    model_clear(&undo);
    model_clear(&redo);
    return true;
}

static bool test_undo_allocation_failures(void) {
    char large[1024];
    memset(large, 'y', sizeof(large) - 1);
    large[sizeof(large) - 1] = '\0';
    for (size_t fail = 1; fail <= 3; ++fail) {
        editstate_t* states = NULL;
        CHECK(editstate_capture(&allocator, &states, "older", 5, 2));
        CHECK(editstate_capture(&allocator, &states, "abc", 3, 1));
        allocation.fail_at = allocation.attempts + fail;
        CHECK(!editstate_capture(&allocator, &states, large, sizeof(large) - 1, 300));
        allocation.fail_at = 0;
        const char* restored = NULL;
        ssize_t pos = -1;
        CHECK(editstate_restore(&allocator, &states, &restored, &pos));
        CHECK(pos == 1 && strcmp(restored, "abc") == 0);
        tracked_free((void*)restored);
        CHECK(editstate_restore(&allocator, &states, &restored, &pos));
        CHECK(pos == 2 && strcmp(restored, "older") == 0);
        tracked_free((void*)restored);
        CHECK(states == NULL);
    }
    editstate_t* states = NULL;
    CHECK(editstate_capture(&allocator, &states, NULL, 0, 0));
    CHECK(!editstate_capture(&allocator, &states, NULL, 1, 0));
    CHECK(!editstate_capture(&allocator, &states, "", -1, 0));
    CHECK(!editstate_capture(&allocator, &states, "", (ssize_t)(SIZE_MAX / 2), 0));
    const char second[] = "\xCE\xBB\nsecond";
    CHECK(editstate_capture(&allocator, &states, second, sizeof(second) - 1, 2));
    const char* restored = "sentinel";
    ssize_t pos = 42;
    allocation.fail_at = allocation.attempts + 1;
    CHECK(!editstate_restore(&allocator, &states, &restored, &pos));
    CHECK(pos == 42 && strcmp(restored, "sentinel") == 0);
    // Discarding a completion preview/failed redo capture must need no allocation.
    size_t attempts = allocation.attempts;
    editstate_forget(&allocator, &states);
    CHECK(allocation.attempts == attempts);
    allocation.fail_at = 0;
    CHECK(editstate_restore(&allocator, &states, &restored, &pos));
    CHECK(pos == 0 && strcmp(restored, "") == 0);
    tracked_free((void*)restored);
    CHECK(states == NULL);
    CHECK(!editstate_restore(&allocator, &states, &restored, &pos));
    editstate_forget(&allocator, &states);
    return true;
}

static bool test_stringbuf_growth_and_failure(void) {
    stringbuf_t* input = sbuf_new(&allocator);
    CHECK(input != NULL);
    const ssize_t count = 1024 * 1024;
    for (ssize_t i = 0; i < count; ++i) {
        CHECK(sbuf_insert_char_at(input, (char)('a' + i % 26), i) == i + 1);
    }
    (void)printf("BENCH stringbuf_1MiB_reallocations=%zu requested_bytes=%zu\n",
                 allocation.reallocations, allocation.requested);
    CHECK(allocation.reallocations < 40);
    CHECK(allocation.requested < 5 * 1024 * 1024);
    CHECK(sbuf_len(input) == count && sbuf_string(input)[count] == '\0');
    for (ssize_t i = 0; i < count; ++i) {
        CHECK(sbuf_char_at(input, i) == (char)('a' + i % 26));
    }
    CHECK(sbuf_insert_at(input, "\xCE\xBB", count / 2) == count / 2 + 2);
    sbuf_delete_at(input, count / 2, 2);
    CHECK(sbuf_char_at(input, count / 2) == (char)('a' + (count / 2) % 26));
    sbuf_free(input);

    input = sbuf_new(&allocator);
    CHECK(input != NULL);
    CHECK(sbuf_append(input, "unchanged") == 9);
    char large[4096];
    memset(large, 'z', sizeof(large) - 1);
    large[sizeof(large) - 1] = '\0';
    allocation.fail_at = allocation.attempts + 1;
    CHECK(sbuf_insert_at(input, large, 3) == 3);
    CHECK(sbuf_len(input) == 9 && strcmp(sbuf_string(input), "unchanged") == 0);
    allocation.fail_at = 0;
    CHECK(sbuf_insert_at(input, large, 3) == 4098);
    CHECK(sbuf_len(input) == 4104 && strcmp(sbuf_string(input) + 4098, "hanged") == 0);
    sbuf_free(input);
    return true;
}

static bool test_stringbuf_replace_and_conversion_contracts(void) {
    stringbuf_t* input = sbuf_new(&allocator);
    CHECK(input != NULL);
    CHECK(sbuf_append(input, "old") == 3);
    char large[4096];
    memset(large, 'r', sizeof(large) - 1);
    large[sizeof(large) - 1] = '\0';
    allocation.fail_at = allocation.attempts + 1;
    sbuf_replace(input, large);
    allocation.fail_at = 0;
    CHECK(sbuf_len(input) == 0 && strcmp(sbuf_string(input), "") == 0);
    CHECK(sbuf_append(input, "recovered") == 9);

    sbuf_replace(input, "A\x1b[31mB\xE2\x98\x83");
    char* converted = sbuf_strdup_from_utf8(input);
    CHECK(converted != NULL);
    CHECK(strcmp(converted, "AB") == 0);
    tracked_free(converted);

    allocation.fail_at = allocation.attempts + 1;
    CHECK(sbuf_strdup_from_utf8(input) == NULL);
    allocation.fail_at = 0;
    CHECK(strcmp(sbuf_string(input), "A\x1b[31mB\xE2\x98\x83") == 0);

    CHECK(sbuf_insert_unicode_at(input, 0xEE0FF, sbuf_len(input)) > 0);
    converted = sbuf_strdup_from_utf8(input);
    CHECK(converted != NULL);
    CHECK(converted[0] == 'A' && converted[1] == 'B' && (unsigned char)converted[2] == 0xFF &&
          converted[3] == '\0');
    tracked_free(converted);

    sbuf_free(input);
    return true;
}

static bool test_ascii_and_unicode_widths(void) {
    for (int c = 0; c < 128; ++c) {
        CHECK(unicode_codepoint_width((unicode_codepoint_t)c) == (c >= 0x20 && c < 0x7F ? 1 : 0));
    }
    const struct {
        const char* text;
        ssize_t width;
    } examples[] = {
        {"", 0},
        {"plain ASCII 123 ~", 17},
        {"\x1b[31mred\x1b[0m", 3},
        {"\x1b]0;title\x07text", 4},
        {"a\t\nb\r", 2},
        {"e\xCC\x81", 1},
        {"a\xE7\x8C\xAB"
         "b",
         4},
        {"\xCE\xBB\xF0\x9F\x8C\x8D", 3},
        {"x\xE2\x80\x8D"
         "y",
         2},
        {"x\xFF"
         "y",
         3},
    };
    for (size_t i = 0; i < sizeof(examples) / sizeof(examples[0]); ++i) {
        CHECK(str_column_width(examples[i].text) == examples[i].width);
    }
    // A length-limited substring need not be terminated at its end.
    CHECK(str_column_width_n("abc\xE7\x8C\xAB", 3) == 3);
    CHECK(str_column_width_n("abc\xE7\x8C\xAB", 6) == 5);
    return true;
}

static bool test_wrapped_ascii_layout(void) {
    char text[8192];
    memset(text, 'x', sizeof(text));
    stringbuf_t* input = sbuf_new(&allocator);
    CHECK(input != NULL);
    CHECK(sbuf_append_n(input, text, sizeof(text)) == sizeof(text));
    sbuf_set_caret_controls(input, true);

    clock_t start = clock();
    for (ssize_t i = 0; i < 80; ++i) {
        const ssize_t pos = sbuf_len(input) - i % 2;
        rowcol_t rc;
        CHECK(sbuf_get_rc_at_pos(input, 80, 0, 0, 0, pos, &rc) == 103);
        CHECK(rc.row == pos / 80 && rc.col == pos % 80);
    }
    (void)printf("BENCH wrapped_ascii_80_layouts_ms=%.3f\n",
                 1000.0 * (double)(clock() - start) / CLOCKS_PER_SEC);
    sbuf_free(input);
    return true;
}

static bool test_word_wrap_layout_performance(void) {
    stringbuf_t* input = sbuf_new(&allocator);
    CHECK(input != NULL);
    for (int i = 0; i < 160; ++i) {
        CHECK(sbuf_append(input, (i % 5 == 0 ? "word\xE7\x95\x8C " : "segment ")) > 0);
    }
    sbuf_set_caret_controls(input, true);
    const bool previous = ic_enable_word_wrap(true);

    reset_measurements();
    const ssize_t len = sbuf_len(input);
    clock_t start = clock();
    for (ssize_t i = 0; i < 80; ++i) {
        const ssize_t pos = (len * i) / 80;
        const ssize_t aligned = sbuf_next(input, pos > 0 ? pos - 1 : 0, NULL);
        const ssize_t query_pos = (pos == 0 ? 0 : (aligned >= 0 ? aligned : len));
        rowcol_t rc;
        const ssize_t rows = sbuf_get_rc_at_pos(input, 48, 4, 4, 1, query_pos, &rc);
        CHECK(rows > 20);
        CHECK(sbuf_get_pos_at_rc(input, 48, 4, 4, 1, rc.row, rc.col) == query_pos);
    }
    (void)printf("BENCH word_wrap_80_layouts_ms=%.3f allocations=%zu\n",
                 1000.0 * (double)(clock() - start) / CLOCKS_PER_SEC, allocation.attempts);
    CHECK(allocation.attempts == 0);

    (void)ic_enable_word_wrap(previous);
    sbuf_free(input);
    return true;
}

static bool test_history_cache_reuse(void) {
    const char* filename = "./isocline_optimization_history.log";
    FILE* file = fopen(filename, "w");
    CHECK(file != NULL);
    for (int i = 0; i < 5000; ++i) {
        CHECK(fprintf(file, "git checkout branch-%08d\n", i) > 0);
    }
    CHECK(fclose(file) == 0);
    history_t* history = history_new(&allocator);
    CHECK(history != NULL);
    history_load_from(history, filename, 5000);
    history_snapshot_t snap = {0};
    CHECK(history_snapshot_refresh(history, &snap, true));
    CHECK(history_snapshot_count(&snap) == 5000);
    history_entry_t* original = snap.entries;
    reset_measurements();
    clock_t start = clock();
    for (int i = 0; i < 1000; ++i) {
        CHECK(history_snapshot_refresh(history, &snap, true));
        CHECK(snap.entries == original);
    }
    (void)printf("BENCH cached_history_refresh_ms=%.6f allocations=%zu\n",
                 (double)(clock() - start) / CLOCKS_PER_SEC, allocation.attempts);
    CHECK(allocation.attempts == 0);
    history_snapshot_free(history, &snap);
    history_free(history);
    CHECK(remove(filename) == 0);
    return true;
}

// Reference order for kept matches: higher score first, then the newer entry (lower hidx).
static int reference_match_order(const void* a, const void* b) {
    const history_match_t* ma = (const history_match_t*)a;
    const history_match_t* mb = (const history_match_t*)b;
    if (ma->score != mb->score) {
        return mb->score - ma->score;
    }
    return (ma->hidx > mb->hidx) - (ma->hidx < mb->hidx);
}

static bool test_history_fuzzy_top_matches(void) {
    const char* filename = "./isocline_optimization_fuzzy.log";
    FILE* file = fopen(filename, "w");
    CHECK(file != NULL);
    // Varied lengths and separators give many distinct and many equal scores.
    for (int i = 0; i < 400; ++i) {
        CHECK(fprintf(file, "%s %0*d run-%d\n", (i % 3 == 0 ? "git" : "grep -r it"), (i % 7) + 1, i,
                      i % 11) > 0);
    }
    CHECK(fclose(file) == 0);
    history_t* history = history_new(&allocator);
    CHECK(history != NULL);
    history_load_from(history, filename, 400);
    history_snapshot_t snap = {0};
    CHECK(history_snapshot_refresh(history, &snap, true));
    const ssize_t count = history_snapshot_count(&snap);
    CHECK(count == 400);

    history_match_t all[400];
    ssize_t all_count = 0;
    for (ssize_t offset = 0; offset < count; ++offset) {
        const history_entry_t* entry = history_snapshot_get(&snap, offset);
        ssize_t pos = 0;
        ssize_t len = 0;
        int score = ic_fuzzy_match_score(entry->command, "gt", &pos, &len, true);
        if (score != IC_FUZZY_NO_MATCH) {
            all[all_count++] = (history_match_t){offset, score + (int)(offset / 10), pos, len};
        }
    }
    CHECK(all_count > 50);
    qsort(all, (size_t)all_count, sizeof(all[0]), reference_match_order);

    for (ssize_t keep = 1; keep <= 40; keep += 13) {
        history_match_t matches[40];
        ssize_t match_count = 0;
        CHECK(history_snapshot_fuzzy_search(history, &snap, "gt", matches, keep, &match_count, NULL,
                                            true));
        CHECK(match_count == keep);
        // The kept set is the best `keep` references; equal scores keep the newer entries.
        qsort(matches, (size_t)match_count, sizeof(matches[0]), reference_match_order);
        for (ssize_t i = 0; i < keep; ++i) {
            CHECK(matches[i].hidx == all[i].hidx && matches[i].score == all[i].score);
        }
    }
    history_snapshot_free(history, &snap);
    history_free(history);
    CHECK(remove(filename) == 0);
    return true;
}

static bool test_history_snapshot_allocation_failures(void) {
    const char* filename = "./isocline_optimization_history_failures.log";
    (void)remove(filename);
    (void)remove("./isocline_optimization_history_failures.log.lock");
    FILE* file = fopen(filename, "w");
    CHECK(file != NULL);
    CHECK(fputs("# tag=one\nfirst command\n# tag=two\nsecond command\n", file) >= 0);
    CHECK(fclose(file) == 0);

    history_t* history = history_new(&allocator);
    CHECK(history != NULL);
    history_load_from(history, filename, 16);
    const size_t history_blocks = allocation.live_blocks;

    history_snapshot_t baseline = {0};
    reset_measurements();
    CHECK(history_snapshot_load(history, &baseline, false));
    CHECK(history_snapshot_count(&baseline) == 2 && allocation.attempts == 0);
    history_snapshot_free(history, &baseline);
    CHECK(allocation.live_blocks == history_blocks);

    // Directory filtering allocates an index array, exercising snapshot load OOM paths.
    (void)history_set_directory(history, "/");
    (void)history_enable_directory(history, true);
    const size_t filtered_history_blocks = allocation.live_blocks;
    reset_measurements();
    CHECK(history_snapshot_load(history, &baseline, false));
    const size_t load_allocations = allocation.attempts;
    CHECK(load_allocations > 0);
    history_snapshot_free(history, &baseline);
    CHECK(allocation.live_blocks == filtered_history_blocks);
    for (size_t fail = 1; fail <= load_allocations; ++fail) {
        history_snapshot_t snap = {0};
        allocation.fail_at = allocation.attempts + fail;
        const bool loaded_after_failure = history_snapshot_load(history, &snap, false);
        allocation.fail_at = 0;
        CHECK(!loaded_after_failure);
        CHECK(history_snapshot_count(&snap) == 0);
        history_snapshot_free(history, &snap);
        CHECK(allocation.live_blocks == filtered_history_blocks);
    }
    (void)history_enable_directory(history, false);

    history_snapshot_t search_snapshot = {0};
    CHECK(history_snapshot_load(history, &search_snapshot, false));
    history_match_t search_matches[2];
    ssize_t search_count = 0;
    bool metadata_filter_applied = false;
    CHECK(history_snapshot_fuzzy_search(history, &search_snapshot, "first tag::one", search_matches,
                                        2, &search_count, &metadata_filter_applied, false));
    CHECK(search_count == 1 && metadata_filter_applied);
    CHECK(strcmp(history_snapshot_get(&search_snapshot, search_matches[0].hidx)->command,
                 "first command") == 0);
    CHECK(!history_snapshot_fuzzy_search(history, &search_snapshot, "second tag::one",
                                         search_matches, 2, &search_count, &metadata_filter_applied,
                                         false));
    CHECK(search_count == 0 && metadata_filter_applied);
    CHECK(history_snapshot_fuzzy_search(history, &search_snapshot, "first tag::", search_matches, 2,
                                        &search_count, &metadata_filter_applied, false));
    CHECK(search_count == 1 && !metadata_filter_applied);
    history_snapshot_free(history, &search_snapshot);
    CHECK(allocation.live_blocks == filtered_history_blocks);

    // Cold reload from disk also allocates. Test every allocation failure point cleanly.
    history_snapshot_t reload_snap = {0};
    history_begin_edit(history);
    const size_t pending_history_blocks = allocation.live_blocks;
    reset_measurements();
    CHECK(history_snapshot_load(history, &reload_snap, false));
    const size_t pending_load_allocs = allocation.attempts;
    CHECK(pending_load_allocs > 0 && history_snapshot_count(&reload_snap) == 3);
    history_snapshot_free(history, &reload_snap);
    CHECK(allocation.live_blocks == pending_history_blocks);
    for (size_t fail = 1; fail <= pending_load_allocs; ++fail) {
        history_snapshot_t snap = {0};
        allocation.fail_at = allocation.attempts + fail;
        const bool loaded_after_failure = history_snapshot_load(history, &snap, false);
        allocation.fail_at = 0;
        CHECK(!loaded_after_failure);
        CHECK(history_snapshot_count(&snap) == 0);
        history_snapshot_free(history, &snap);
        CHECK(allocation.live_blocks == pending_history_blocks);
    }
    history_end_edit(history, NULL);
    {
        history_snapshot_t snap = {0};
        CHECK(history_snapshot_load(history, &snap, false));
        CHECK(history_snapshot_count(&snap) == 2);
        const history_entry_t* second = history_snapshot_get(&snap, 0);
        const history_entry_t* first = history_snapshot_get(&snap, 1);
        CHECK(strcmp(second->command, "second command") == 0);
        CHECK(strcmp(first->command, "first command") == 0);
        CHECK(strcmp(history_entry_get_metadata(second, "tag"), "two") == 0);
        CHECK(strcmp(history_entry_get_metadata(first, "tag"), "one") == 0);
        history_snapshot_free(history, &snap);
        CHECK(allocation.live_blocks == filtered_history_blocks);
    }

    const ic_history_metadata_t matching_tag[] = {{"tag", "one"}};
    const ic_history_metadata_t other_tag[] = {{"tag", "two"}};
    CHECK(history_push_with_metadata(history, "another command", matching_tag, 1));
    CHECK(history_push_with_metadata(history, "first tag::one", other_tag, 1));
    history_snapshot_t query_snapshot = {0};
    CHECK(history_snapshot_load(history, &query_snapshot, false));
    const size_t query_blocks = allocation.live_blocks;

    history_match_t matches[4];
    ssize_t count = 0;
    bool filtered = false;
    size_t query_allocations = 0;
    for (size_t fail = 0; fail <= query_allocations; ++fail) {
        reset_measurements();
        allocation.fail_at = fail;
        const bool found = history_snapshot_fuzzy_search(history, &query_snapshot, "first tag::one",
                                                         matches, 4, &count, &filtered, false);
        allocation.fail_at = 0;
        if (fail == 0) {
            query_allocations = allocation.attempts;
            CHECK(query_allocations > 0 && found && filtered && count == 1);
            CHECK(strcmp(history_snapshot_get(&query_snapshot, matches[0].hidx)->command,
                         "first command") == 0);
        } else {
            CHECK(!found && !filtered && count == 0);
        }
        CHECK(allocation.live_blocks == query_blocks);
    }
    history_snapshot_free(history, &query_snapshot);
    history_free(history);
    CHECK(remove(filename) == 0);
    CHECK(remove("./isocline_optimization_history_failures.log.lock") == 0);
    return true;
}

static bool test_history_write_allocation_failures(void) {
    const char* filename = "./isocline_optimization_history_write_failures.log";
    const char original[] =
        "# note=old%20one%2F%25\nfirst command\n"
        "# note=old%20two%2F%25\nsecond command\n";
    const char appended[] = "# note=new%20value%2F%25\nthird\\ncommand \\x233\n";
    const ic_history_metadata_t metadata[] = {{"note", "new value/%"}};
    size_t attempts = 0;
    for (size_t fail = 0; fail <= attempts; ++fail) {
        FILE* file = fopen(filename, "w");
        CHECK(file != NULL && fputs(original, file) >= 0);
        CHECK(fclose(file) == 0);
        history_t* history = history_new(&allocator);
        CHECK(history != NULL);
        history_load_from(history, filename, 16);

        reset_measurements();
        allocation.fail_at = fail;
        const bool pushed = history_push_with_metadata(history, "third\ncommand #3", metadata, 1);
        allocation.fail_at = 0;
        if (fail == 0) {
            attempts = allocation.attempts;
            CHECK(attempts > 0);
        }
        history_free(history);
        CHECK(pushed == (fail == 0) && allocation.live_blocks == 0);

        char contents[sizeof(original) + sizeof(appended)] = {0};
        file = fopen(filename, "r");
        CHECK(file != NULL);
        const size_t size = fread(contents, 1, sizeof(contents), file);
        CHECK(feof(file) && !ferror(file));
        CHECK(fclose(file) == 0);
        CHECK(size == strlen(original) + (pushed ? strlen(appended) : 0));
        CHECK(memcmp(contents, original, strlen(original)) == 0);
        CHECK(strcmp(contents + strlen(original), pushed ? appended : "") == 0);
    }

    // Also inject allocation failures when cloning a shared store (refcount > 1) and rewriting.
    size_t clone_attempts = 0;
    for (size_t fail = 0; fail <= clone_attempts; ++fail) {
        FILE* file = fopen(filename, "w");
        CHECK(file != NULL && fputs(original, file) >= 0);
        CHECK(fclose(file) == 0);
        history_t* history = history_new(&allocator);
        CHECK(history != NULL);
        history_load_from(history, filename, 16);
        history_snapshot_t retained = {0};
        CHECK(history_snapshot_load(history, &retained, true));

        reset_measurements();
        allocation.fail_at = fail;
        const bool pushed = history_push_with_metadata(history, "first command", metadata, 1);
        allocation.fail_at = 0;
        if (fail == 0) {
            clone_attempts = allocation.attempts;
            CHECK(clone_attempts > 0);
        }
        history_snapshot_free(history, &retained);
        history_free(history);
        CHECK(pushed == (fail == 0) && allocation.live_blocks == 0);
    }
    CHECK(remove(filename) == 0);
    CHECK(remove("./isocline_optimization_history_write_failures.log.lock") == 0);
    return true;
}

static char* read_text(const char* filename) {
    FILE* file = fopen(filename, "rb");
    CHECK(file != NULL && fseek(file, 0, SEEK_END) == 0);
    const long size = ftell(file);
    CHECK(size >= 0 && fseek(file, 0, SEEK_SET) == 0);
    char* text = calloc((size_t)size + 1, 1);
    CHECK(text != NULL && fread(text, 1, (size_t)size, file) == (size_t)size);
    CHECK(fclose(file) == 0);
    return text;
}

static bool file_matches_text(const char* filename, const char* text) {
    char* content = read_text(filename);
    const bool matches = strcmp(content, text) == 0;
    free(content);
    return matches;
}

static bool test_history_update_allocation_failures(void) {
    const char* filename = "./isocline_optimization_history_update_failures.log";
    const char original[] =
        "# tag=first frequency=1 timestamp=100\nfirst command\n"
        "# tag=last%20value frequency=2 timestamp=200\nlast command\n";
    const char updated[] =
        "# tag=first frequency=1 timestamp=100\nfirst command\n"
        "# tag=last%20value frequency=2 timestamp=200\nupdated\\ncommand\n";
    size_t update_allocations = 0;
    for (size_t fail = 0; fail <= update_allocations; ++fail) {
        FILE* file = fopen(filename, "w");
        CHECK(file != NULL && fputs(original, file) >= 0);
        CHECK(fclose(file) == 0);
        history_t* history = history_new(&allocator);
        CHECK(history != NULL);
        history_load_from(history, filename, 16);

        reset_measurements();
        allocation.fail_at = fail;
        const bool changed = history_update(history, "updated\ncommand");
        allocation.fail_at = 0;
        if (fail == 0) {
            update_allocations = allocation.attempts;
            CHECK(update_allocations > 0 && changed);
            history_free(history);
            CHECK(allocation.live_blocks == 0);
            CHECK(file_matches_text(filename, updated));
            continue;
        }

        CHECK(!changed);
        history_free(history);
        CHECK(allocation.live_blocks == 0);

        CHECK(file_matches_text(filename, original));

        history = history_new(&allocator);
        CHECK(history != NULL);
        history_load_from(history, filename, 16);
        CHECK(history_update(history, "updated\ncommand"));
        history_free(history);
        CHECK(allocation.live_blocks == 0);
        CHECK(file_matches_text(filename, updated));
    }
    CHECK(remove(filename) == 0);
    CHECK(remove("./isocline_optimization_history_update_failures.log.lock") == 0);
    return true;
}

static bool test_history_cache_invalidation(void) {
    const char* filename = "./isocline_optimization_invalidation.log";
    (void)remove(filename);
    history_t* reader = history_new(&allocator);
    history_t* writer = history_new(&allocator);
    CHECK(reader != NULL && writer != NULL);
    history_load_from(reader, filename, 32);
    history_load_from(writer, filename, 32);
    (void)history_enable_duplicates(reader, true);
    (void)history_enable_duplicates(writer, true);
    const ic_history_metadata_t first_dir[] = {{"cwd", "/work"}};
    const ic_history_metadata_t nested_dir[] = {{"cwd", "/work/sub"}};
    CHECK(history_push_with_metadata(writer, "first", first_dir, 1));
    CHECK(history_push_with_metadata(writer, "first", first_dir, 1));
    CHECK(history_push_with_metadata(writer, "second", nested_dir, 1));
    history_snapshot_t snap = {0};
    CHECK(history_snapshot_refresh(reader, &snap, false));
    CHECK(snap.count == 3);
    CHECK(history_snapshot_refresh(reader, &snap, true));
    CHECK(snap.count == 3 && snap.dedup);  // explicit duplicate allowance takes precedence
    (void)history_enable_duplicates(reader, false);
    CHECK(history_snapshot_refresh(reader, &snap, true));
    CHECK(snap.count == 2);
    CHECK(history_set_directory(reader, "/work"));
    (void)history_enable_directory(reader, true);
    CHECK(history_snapshot_refresh(reader, &snap, true));
    CHECK(snap.count == 1 && strcmp(history_snapshot_get(&snap, 0)->command, "first") == 0);
    (void)history_enable_directory_subdirs(reader, true);
    CHECK(history_snapshot_refresh(reader, &snap, true));
    CHECK(snap.count == 2);
    CHECK(history_push_with_metadata(writer, "third", first_dir, 1));
    CHECK(!history_snapshot_is_current(reader, &snap));
    CHECK(history_snapshot_refresh(reader, &snap, true));
    CHECK(snap.count == 3 && strcmp(history_snapshot_get(&snap, 0)->command, "third") == 0);
    history_begin_edit(reader);
    CHECK(history_update(reader, "draft"));
    CHECK(history_snapshot_refresh(reader, &snap, true));
    CHECK(snap.had_pending && strcmp(history_snapshot_get(&snap, 0)->command, "draft") == 0);
    CHECK(history_update(reader, "changed draft"));
    CHECK(history_snapshot_refresh(reader, &snap, true));
    CHECK(strcmp(history_snapshot_get(&snap, 0)->command, "changed draft") == 0);
    history_end_edit(reader, NULL);
    CHECK(history_snapshot_refresh(reader, &snap, true));
    CHECK(!snap.had_pending && snap.count == 3);
    (void)history_enable_directory(reader, false);
    (void)history_enable_duplicates(reader, false);
    CHECK(history_snapshot_refresh(reader, &snap, false));
    CHECK(snap.count == 3);
    (void)history_enable_duplicates(reader, true);
    CHECK(!history_snapshot_is_current(reader, &snap));
    CHECK(history_snapshot_refresh(reader, &snap, false));
    CHECK(snap.count == 4);
    history_load_from(reader, filename, 1);
    CHECK(history_snapshot_refresh(reader, &snap, true));
    CHECK(snap.count == 1);
    history_load_from(reader, NULL, 0);
    CHECK(history_snapshot_refresh(reader, &snap, true));
    CHECK(snap.count == 0 && snap.disabled);
    history_load_from(reader, filename, 32);
    CHECK(history_snapshot_refresh(reader, &snap, true));
    CHECK(snap.count == 1 && !snap.disabled);
    CHECK(remove(filename) == 0);
    CHECK(history_snapshot_refresh(reader, &snap, true));
    CHECK(snap.count == 0);
    CHECK(history_push(writer, "recreated"));
    CHECK(history_snapshot_refresh(reader, &snap, true));
    CHECK(snap.count == 1 && strcmp(history_snapshot_get(&snap, 0)->command, "recreated") == 0);
    history_snapshot_free(reader, &snap);
    history_free(reader);
    history_free(writer);
    CHECK(remove(filename) == 0);
    return true;
}

static size_t history_file_records(const char* filename) {
    FILE* file = fopen(filename, "r");
    CHECK(file != NULL);
    size_t records = 0;
    int previous = '\n';
    int c = 0;
    while ((c = fgetc(file)) != EOF) {
        if (previous == '\n' && c == '#') {
            records++;
        }
        previous = c;
    }
    CHECK(fclose(file) == 0);
    return records;
}

static ino_t history_file_inode(const char* filename) {
    struct stat status;
    CHECK(stat(filename, &status) == 0);
    return status.st_ino;
}

// Compare the newest-first view of a handle with the expected commands.
static bool history_shows(history_t* h, const char* const* expected, ssize_t count) {
    history_snapshot_t snap = {0};
    bool matches = history_snapshot_refresh(h, &snap, true) && snap.count == count;
    for (ssize_t i = 0; matches && i < count; ++i) {
        matches = strcmp(history_snapshot_get(&snap, i)->command, expected[i]) == 0;
    }
    history_snapshot_free(h, &snap);
    return matches;
}

static bool test_history_append_past_limit(void) {
    const char* filename = "./isocline_optimization_append_limit.log";
    const char* lockname = "./isocline_optimization_append_limit.log.lock";
    (void)remove(filename);
    (void)remove(lockname);
    char names[25][16];
    for (int i = 0; i < 25; ++i) {
        CHECK(snprintf(names[i], sizeof(names[i]), "cmd %d", i) > 0);
    }
    history_t* writer = history_new(&allocator);
    history_t* reader = history_new(&allocator);
    CHECK(writer != NULL && reader != NULL);
    history_load_from(writer, filename, 16);
    for (int i = 0; i < 16; ++i) {
        CHECK(history_push(writer, names[i]));
    }
    history_load_from(reader, filename, 16);
    const ino_t inode = history_file_inode(filename);

    // At the limit, each new entry appends one record and does not replace the file.
    for (int i = 16; i < 20; ++i) {
        CHECK(history_push(writer, names[i]));
        CHECK(history_file_inode(filename) == inode);
        CHECK(history_file_records(filename) == (size_t)i + 1);
    }
    const char* appended[] = {names[19], names[18], names[17], names[16], names[15], names[14],
                              names[13], names[12], names[11], names[10], names[9],  names[8],
                              names[7],  names[6],  names[5],  names[4]};
    CHECK(history_shows(writer, appended, 16));
    CHECK(history_shows(reader, appended, 16));
    CHECK(history_count(reader) == 16 && strcmp(history_get(reader, 15), names[4]) == 0);

    // A repeated entry still rewrites the file without the earlier record.
    CHECK(history_push(writer, names[10]));
    const ino_t repeated_inode = history_file_inode(filename);
    CHECK(repeated_inode != inode && history_file_records(filename) == 16);
    const char* repeated[] = {names[10], names[19], names[18], names[17], names[16], names[15],
                              names[14], names[13], names[12], names[11], names[9],  names[8],
                              names[7],  names[6],  names[5],  names[4]};
    CHECK(history_shows(reader, repeated, 16));
    history_snapshot_t snap = {0};
    CHECK(history_snapshot_refresh(reader, &snap, true));
    CHECK(strcmp(history_entry_get_metadata(history_snapshot_get(&snap, 0), "frequency"), "2") ==
          0);
    history_snapshot_free(reader, &snap);

    // When the old records pass a quarter of the limit, the next entry rewrites the file.
    for (int i = 20; i < 24; ++i) {
        CHECK(history_push(writer, names[i]));
    }
    CHECK(history_file_inode(filename) == repeated_inode && history_file_records(filename) == 20);
    CHECK(history_push(writer, names[24]));
    CHECK(history_file_inode(filename) != repeated_inode && history_file_records(filename) == 16);
    const char* compacted[] = {names[24], names[23], names[22], names[21], names[20], names[10],
                               names[19], names[18], names[17], names[16], names[15], names[14],
                               names[13], names[12], names[11], names[9]};
    CHECK(history_shows(reader, compacted, 16));
    CHECK(history_shows(writer, compacted, 16));

    history_free(reader);
    history_free(writer);
    CHECK(remove(filename) == 0);
    CHECK(remove(lockname) == 0);
    return true;
}

static bool test_history_shared_file_past_limit(void) {
    const char* filename = "./isocline_optimization_shared_limit.log";
    const char* lockname = "./isocline_optimization_shared_limit.log.lock";
    (void)remove(filename);
    (void)remove(lockname);
    history_t* first = history_new(&allocator);
    history_t* second = history_new(&allocator);
    CHECK(first != NULL && second != NULL);
    history_load_from(first, filename, 8);
    history_load_from(second, filename, 8);

    // Two shells take turns past the limit. Neither loses the entries of the other.
    char names[2][12][16];
    for (int round = 0; round < 12; ++round) {
        CHECK(snprintf(names[0][round], sizeof(names[0][round]), "first %d", round) > 0);
        CHECK(snprintf(names[1][round], sizeof(names[1][round]), "second %d", round) > 0);
        CHECK(history_push(first, names[0][round]));
        CHECK(history_push(second, names[1][round]));
        CHECK(history_file_records(filename) <= 10);
    }
    const char* newest[] = {names[1][11], names[0][11], names[1][10], names[0][10],
                            names[1][9],  names[0][9],  names[1][8],  names[0][8]};
    CHECK(history_shows(first, newest, 8));
    CHECK(history_shows(second, newest, 8));
    history_t* late = history_new(&allocator);
    CHECK(late != NULL);
    history_load_from(late, filename, 8);
    CHECK(history_shows(late, newest, 8));
    history_free(late);

    // A lower limit hides old entries, and the load removes them from the file.
    history_load_from(second, filename, 2);
    CHECK(history_file_records(filename) == 2);
    history_load_from(second, filename, 8);
    CHECK(history_shows(second, newest, 2));

    // A disabled history neither shows nor changes the file.
    history_load_from(second, filename, 0);
    CHECK(history_count(second) == 0 && !history_push(second, "ignored"));
    CHECK(history_file_records(filename) == 2);

    history_free(first);
    history_free(second);
    CHECK(remove(filename) == 0);
    CHECK(remove(lockname) == 0);
    return true;
}

static void history_append_plain_records(const char* filename, const char* prefix, int count) {
    FILE* file = fopen(filename, "a");
    CHECK(file != NULL);
    for (int i = 0; i < count; ++i) {
        CHECK(fprintf(file, "# frequency=1\n%s %d\n", prefix, i) > 0);
    }
    CHECK(fclose(file) == 0);
}

static bool test_history_limit_change_keeps_hidden_records_hidden(void) {
    const char* filename = "./isocline_optimization_limit_change.log";
    const char* lockname = "./isocline_optimization_limit_change.log.lock";
    (void)remove(filename);
    (void)remove(lockname);
    char names[20][16];
    for (int i = 0; i < 20; ++i) {
        CHECK(snprintf(names[i], sizeof(names[i]), "cmd %d", i) > 0);
    }
    history_t* small = history_new(&allocator);
    history_t* large = history_new(&allocator);
    CHECK(small != NULL && large != NULL);
    history_load_from(small, filename, 16);
    for (int i = 0; i < 20; ++i) {
        CHECK(history_push(small, names[i]));
    }
    CHECK(history_file_records(filename) == 20);

    // A larger limit does not show the records that the smaller limit hid.
    history_load_from(large, filename, 32);
    CHECK(history_count(large) == 16 && strcmp(history_get(large, 15), names[4]) == 0);
    CHECK(history_file_records(filename) == 16);
    CHECK(history_count(small) == 16 && strcmp(history_get(small, 15), names[4]) == 0);

    // Lowering and then raising the limit keeps only the entries of the lower limit.
    history_load_from(small, filename, 12);
    CHECK(history_file_records(filename) == 12);
    history_load_from(small, filename, 16);
    CHECK(history_count(small) == 12 && strcmp(history_get(small, 11), names[8]) == 0);
    CHECK(history_count(large) == 12);

    // An older writer changes only the first generation, so its records are not hidden.
    const int lock = open(lockname, O_RDWR);
    CHECK(lock >= 0);
    uint64_t generation = 0;
    CHECK(pread(lock, &generation, sizeof(generation), 0) == (ssize_t)sizeof(generation));
    generation++;
    CHECK(pwrite(lock, &generation, sizeof(generation), 0) == (ssize_t)sizeof(generation));
    CHECK(close(lock) == 0);
    history_append_plain_records(filename, "older", 6);
    CHECK(ic_history_file_limit(filename) == -1);
    history_load_from(large, filename, 32);
    CHECK(history_count(large) == 18 && strcmp(history_get(large, 0), "older 5") == 0);
    CHECK(ic_history_file_limit(filename) == 32);

    history_free(small);
    history_free(large);
    CHECK(remove(filename) == 0);
    CHECK(remove(lockname) == 0);
    return true;
}

static size_t count_text(const char* text, const char* wanted) {
    size_t count = 0;
    while ((text = strstr(text, wanted)) != NULL) {
        text += strlen(wanted);
        count++;
    }
    return count;
}

// Check that the file holds `prefix`, then `added` other records, and return its other text.
static bool file_keeps_prefix(const char* filename, const char* prefix, size_t added) {
    char* text = read_text(filename);
    const bool kept = strncmp(text, prefix, strlen(prefix)) == 0 &&
                      count_text(text + strlen(prefix), "\nadded ") == added;
    free(text);
    return kept;
}

// Write bash history: most records have a time line, and some repeat or do not decode.
static char* write_shared_history(const char* filename, const char* lockname, int count) {
    (void)remove(filename);
    (void)remove(lockname);
    FILE* file = fopen(filename, "w");
    CHECK(file != NULL && fchmod(fileno(file), 0600) == 0);
    for (int i = 0; i < count; ++i) {
        if (i % 5 != 0) {
            CHECK(fprintf(file, "#%d\n", 1700000000 + i) > 0);
        }
        if (i % 7 == 0) {
            CHECK(fputs("# a comment that the user typed\n", file) >= 0);
        }
        CHECK(fprintf(file, i % 11 == 0 ? "ls -l\n" : "grep '\\d' old-%05d.txt\n", i) > 0);
        CHECK(fprintf(file, "echo old command with a long argument %05d\n", i) > 0);
    }
    CHECK(fclose(file) == 0);
    return read_text(filename);
}

static bool test_history_file_limit_keeps_unloaded_records(void) {
    const char* filename = "./isocline_optimization_file_limit.log";
    const char* lockname = "./isocline_optimization_file_limit.log.lock";
    // The editor loads 16 entries from the end of a file with 4000 records.
    char* original = write_shared_history(filename, lockname, 2000);
    const size_t renames = rename_count;
    history_t* first = history_new(&allocator);
    history_t* second = history_new(&allocator);
    CHECK(first != NULL && second != NULL);
    history_set_file_limit(first, -1);
    history_set_file_limit(second, -1);
    reset_measurements();
    history_load_from(first, filename, 16);
    CHECK(allocation.peak_bytes < strlen(original));
    history_load_from(second, filename, 16);
    CHECK(file_matches_text(filename, original) && rename_count == renames);
    CHECK(strcmp(history_get(first, 0), "echo old command with a long argument 01999") == 0);
    history_snapshot_t snap = {0};
    CHECK(history_snapshot_refresh(first, &snap, true));
    CHECK(history_entry_get_metadata(history_snapshot_get(&snap, 0), "timestamp") == NULL);
    history_snapshot_free(first, &snap);

    // An append, a repeated command, an update, and a removal keep all other records.
    CHECK(history_push(first, "added 1") && history_push(second, "added 2"));
    CHECK(rename_count == renames && file_keeps_prefix(filename, original, 2));
    CHECK(history_push(first, "added 1") && history_push(second, "added 1"));
    CHECK(rename_count == renames && file_keeps_prefix(filename, original, 2));
    CHECK(strcmp(history_get(first, 0), "added 1") == 0);
    CHECK(strcmp(history_get(first, 1), "added 2") == 0);
    CHECK(history_update(first, "added 3") && file_keeps_prefix(filename, original, 2));
    history_remove_last(second);
    CHECK(strcmp(history_get(second, 0), "added 2") == 0);
    CHECK(file_keeps_prefix(filename, original, 1));
    CHECK(history_remove_at(first, 0, 1) && file_keeps_prefix(filename, original, 0));
    // The user can also remove a record of another shell.
    CHECK(history_remove_at(second, 0, 1));
    char* text = read_text(filename);
    const size_t kept =
        (size_t)(strstr(original, "echo old command with a long argument 01999") - original);
    CHECK(strncmp(text, original, kept) == 0 && strstr(text, "argument 01999") == NULL);
    free(text);
    CHECK(history_remove_from_file(&allocator, filename, 0, 1));
    text = read_text(filename);
    CHECK(strstr(text, "argument 01998") == NULL && strstr(text, "argument 01997") != NULL);
    CHECK(strstr(text, "old-01999.txt") != NULL);
    free(text);
    CHECK(!history_remove_from_file(&allocator, filename, 100000, 1));
    // A range goes in one change, and a range past the oldest entry removes nothing.
    CHECK(history_remove_from_file(&allocator, filename, 1, 3));
    text = read_text(filename);
    CHECK(strstr(text, "argument 01997") != NULL && strstr(text, "argument 01993") != NULL);
    CHECK(strstr(text, "argument 01996") == NULL && strstr(text, "argument 01995") == NULL);
    CHECK(strstr(text, "argument 01994") == NULL);
    CHECK(!history_remove_from_file(&allocator, filename, 0, 100000));
    CHECK(file_matches_text(filename, text));
    free(text);

    history_clear(first);
    CHECK(file_matches_text(filename, "") && history_count(second) == 0);
    history_free(first);
    history_free(second);
    free(original);
    CHECK(remove(filename) == 0 && remove(lockname) == 0);
    return true;
}

static size_t count_shared_records(const char* filename) {
    char* text = read_text(filename);
    size_t records = 0;
    for (const char* line = text; *line != '\0'; line = strchr(line, '\n') + 1) {
        records += *line != '#' ? 1 : 0;
    }
    free(text);
    return records;
}

static bool test_history_file_limit_values(void) {
    const char* filename = "./isocline_optimization_file_limit_values.log";
    const char* lockname = "./isocline_optimization_file_limit_values.log.lock";
    char* original = write_shared_history(filename, lockname, 2000);
    history_t* history = history_new(&allocator);
    CHECK(history != NULL);

    // The file keeps exactly the newest records, byte for byte.
    history_set_file_limit(history, 3001);
    history_load_from(history, filename, 16);
    CHECK(count_shared_records(filename) == 3001);
    char* text = read_text(filename);
    CHECK(strcmp(original + strlen(original) - strlen(text), text) == 0);
    free(text);

    // Appends past the limit rewrite the file only after a quarter of the limit.
    const size_t renames = rename_count;
    CHECK(history_push(history, "added 1") && history_push(history, "added 2"));
    CHECK(rename_count == renames && count_shared_records(filename) == 3003);
    CHECK(history_push(history, "added 1") && count_shared_records(filename) == 3003);
    CHECK(history_push(history, "added 3") && count_shared_records(filename) == 3004);
    CHECK(rename_count == renames);
    history_apply_file_limit(history);
    CHECK(count_shared_records(filename) == 3001 &&
          strcmp(history_get(history, 2), "added 2") == 0);

    // A limit below the entries of the editor applies when the session starts and ends.
    history_set_file_limit(history, 5);
    history_load_from(history, filename, 16);
    // One of the five records does not decode, so the editor does not show it.
    CHECK(count_shared_records(filename) == 5 && history_count(history) == 4);
    char name[16];
    for (int i = 0; i < 8; ++i) {
        CHECK(snprintf(name, sizeof(name), "added %d", 10 + i) > 0);
        CHECK(history_push(history, name));
    }
    CHECK(history_count(history) == 12);
    history_apply_file_limit(history);
    CHECK(count_shared_records(filename) == 5 && strcmp(history_get(history, 4), "added 13") == 0);

    history_set_file_limit(history, 0);
    history_load_from(history, filename, 16);
    CHECK(file_matches_text(filename, "") && history_count(history) == 0);
    CHECK(history_push(history, "added 1") && strcmp(history_get(history, 0), "added 1") == 0);
    history_apply_file_limit(history);
    CHECK(file_matches_text(filename, ""));

    // Records that another shell adds are not hidden by an earlier, lower limit.
    history_set_file_limit(history, 20);
    history_load_from(history, filename, 16);
    for (int i = 0; i < 23; ++i) {
        CHECK(snprintf(name, sizeof(name), "added %d", i) > 0);
        CHECK(history_push(history, name));
    }
    CHECK(count_shared_records(filename) == 23 && ic_history_file_limit(filename) == 20);
    FILE* file = fopen(filename, "a");
    CHECK(file != NULL && fputs("echo bash\n", file) >= 0 && fclose(file) == 0);
    CHECK(ic_history_file_limit(filename) == -1);
    history_set_file_limit(history, -1);
    history_load_from(history, filename, 16);
    CHECK(count_shared_records(filename) == 24);

    history_free(history);
    free(original);
    CHECK(remove(filename) == 0 && remove(lockname) == 0);
    return true;
}

static bool test_history_large_file(void) {
    const char* filename = "./isocline_optimization_large_file.log";
    const char* lockname = "./isocline_optimization_large_file.log.lock";
    char* original = write_shared_history(filename, lockname, 20000);
    CHECK(strlen(original) > (size_t)1024 * 1024);
    const size_t renames = rename_count;
    history_t* writer = history_new(&allocator);
    history_t* reader = history_new(&allocator);
    CHECK(writer != NULL && reader != NULL);
    (void)history_enable_duplicates(reader, true);
    history_set_file_limit(writer, -1);
    history_set_file_limit(reader, -1);
    history_load_from(writer, filename, 100);

    // A repeated command does not copy a large file, and each reader sees one record.
    reset_measurements();
    for (int i = 0; i < 50; ++i) {
        CHECK(history_push(writer, "added 1") && history_push(writer, "added 2"));
    }
    CHECK(allocation.peak_bytes < (size_t)1024 * 1024);
    CHECK(rename_count == renames && file_keeps_prefix(filename, original, 2));
    history_load_from(reader, filename, 100);
    // Half of the old records do not decode, and the editor still gets 100 entries.
    CHECK(history_count(reader) == 100 && strcmp(history_get(reader, 0), "added 2") == 0);
    CHECK(strcmp(history_get(reader, 1), "added 1") == 0);
    CHECK(strcmp(history_get(reader, 2), "echo old command with a long argument 19999") == 0);
    history_snapshot_t snap = {0};
    CHECK(history_snapshot_refresh(reader, &snap, true));
    CHECK(strcmp(history_entry_get_metadata(history_snapshot_get(&snap, 0), "frequency"), "50") ==
          0);
    history_snapshot_free(reader, &snap);
    CHECK(history_remove_at(reader, 0, 1) && rename_count == renames);
    CHECK(file_keeps_prefix(filename, original, 1));

    // A rewrite also removes the comment lines that replaced the removed records.
    history_set_file_limit(writer, 40001);
    history_load_from(writer, filename, 100);
    CHECK(rename_count == renames && count_shared_records(filename) == 40001);
    history_set_file_limit(writer, 40000);
    history_load_from(writer, filename, 100);
    CHECK(count_shared_records(filename) == 40000);
    char* text = read_text(filename);
    CHECK(strstr(text, "#     ") == NULL && count_text(text, "\nadded ") == 1);
    free(text);

    history_free(writer);
    history_free(reader);
    free(original);
    CHECK(remove(filename) == 0 && remove(lockname) == 0);
    return true;
}

static bool test_history_write_from_another_program(void) {
    const char* filename = "./isocline_optimization_other_program.log";
    const char* lockname = "./isocline_optimization_other_program.log.lock";
    char* original = write_shared_history(filename, lockname, 1000);
    // The mode is wrong, so the second push of "added 1" rewrites the file. Change the file at the
    // rename and at each allocation.
    size_t attempts = 0;
    for (size_t at = 0; at <= attempts; ++at) {
        free(write_shared_history(filename, lockname, 1000));
        history_t* history = history_new(&allocator);
        CHECK(history != NULL);
        history_set_file_limit(history, -1);
        history_load_from(history, filename, 16);
        CHECK(history_push(history, "added 1") && history_push(history, "added 2"));
        CHECK(chmod(filename, 0644) == 0);
        reset_measurements();
        allocation.written_file = filename;
        allocation.written_text = "echo other program\n";
        allocation.write_at = at;
        allocation.write_at_rename = at == 0;
        CHECK(history_push(history, "added 1"));
        CHECK(!allocation.write_at_rename);
        allocation.write_at = 0;
        if (at == 0) {
            attempts = allocation.attempts;
            CHECK(attempts > 0);
        }
        CHECK(at != 0 || strcmp(history_get(history, 0), "echo other program") == 0);
        CHECK(file_keeps_prefix(filename, original, 2));
        char* text = read_text(filename);
        CHECK(count_text(text, "\necho other program\n") == 1);
        free(text);
        history_free(history);
    }
    free(original);
    CHECK(remove(filename) == 0 && remove(lockname) == 0);
    return true;
}

// An append and the removal of the earlier record do not replace the file. Another program can
// write before each step.
static bool test_history_write_during_append(void) {
    const char* filename = "./isocline_optimization_append_race.log";
    const char* lockname = "./isocline_optimization_append_race.log.lock";
    // The first run counts the allocations. The next runs write at each allocation, and the last
    // run writes immediately before the append.
    size_t attempts = 0;
    for (size_t at = 0; at <= attempts + 1; ++at) {
        const bool other = at > 0;
        char* original = write_shared_history(filename, lockname, 100);
        history_t* history = history_new(&allocator);
        CHECK(history != NULL);
        history_set_file_limit(history, -1);
        history_load_from(history, filename, 16);
        CHECK(history_push(history, "added 1") && history_push(history, "added 2"));
        const size_t renames = rename_count;
        reset_measurements();
        allocation.written_file = filename;
        allocation.written_text = "echo other program\n";
        allocation.write_at = at;
        allocation.write_at_append = other && at > attempts;
        CHECK(history_push(history, "added 1"));
        CHECK(!allocation.write_at_append);
        allocation.write_at = 0;
        if (!other) {
            attempts = allocation.attempts;
            CHECK(attempts > 0);
        }
        CHECK(!other || strcmp(history_get(history, 0), "echo other program") == 0 ||
              strcmp(history_get(history, 1), "echo other program") == 0);
        // The removal of the earlier record must not change the record of the other program.
        CHECK(history_push(history, "added 1"));
        CHECK(strcmp(history_get(history, 0), "added 1") == 0);
        CHECK(!other || strcmp(history_get(history, 1), "echo other program") == 0);
        CHECK(strcmp(history_get(history, other ? 2 : 1), "added 2") == 0);
        CHECK(rename_count == renames && file_keeps_prefix(filename, original, 2));
        char* text = read_text(filename);
        CHECK(count_text(text, "\necho other program\n") == (other ? 1 : 0));
        CHECK(count_text(text, "\nadded 1\n") == 1);
        free(text);
        free(original);
        history_free(history);
    }
    CHECK(remove(filename) == 0 && remove(lockname) == 0);
    return true;
}

// A program that writes all the time must not stop the history of the session.
static bool test_history_busy_file(void) {
    const char* filename = "./isocline_optimization_busy.log";
    const char* lockname = "./isocline_optimization_busy.log.lock";
    for (int limited = 0; limited < 2; ++limited) {
        char* original = write_shared_history(filename, lockname, 100);
        history_t* history = history_new(&allocator);
        CHECK(history != NULL);
        history_set_file_limit(history, limited != 0 ? 200 : -1);
        history_load_from(history, filename, 16);
        CHECK(history_push(history, "added 1"));
        // With a limit, the additional records make a rewrite necessary.
        allocation.written_file = filename;
        allocation.written_text = "echo other program\n";
        for (int i = 0; i < 100; ++i) {
            write_from_another_program();
        }
        const size_t renames = rename_count;
        allocation.write_at_each = true;
        CHECK(history_push(history, "added 2") && history_push(history, "added 1"));
        CHECK(rename_count == renames);

        // A wrong mode needs a rewrite, which fails while the file changes. The next push succeeds.
        CHECK(chmod(filename, 0644) == 0);
        CHECK(!history_push(history, "added 3"));
        allocation.write_at_each = false;
        CHECK(history_push(history, "added 4") && rename_count > renames);
        CHECK(strcmp(history_get(history, 0), "added 4") == 0);
        char* text = read_text(filename);
        CHECK(count_text(text, "\nadded 3\n") == 0 && count_text(text, "\nadded 4\n") == 1);
        CHECK(limited != 0 ||
              (count_text(text, "\nadded 1\n") >= 1 && count_text(text, "\nadded 2\n") == 1 &&
               strncmp(text, original, strlen(original)) == 0));
        CHECK(limited == 0 || count_shared_records(filename) == 200);
        free(text);
        history_free(history);
        free(original);
    }
    CHECK(remove(filename) == 0 && remove(lockname) == 0);
    return true;
}

// Bash replaces the file when it applies its own limit. The removal of a record must not write to a
// file that replaced the checked one.
static bool test_history_replaced_during_removal(void) {
    const char* filename = "./isocline_optimization_replaced.log";
    const char* lockname = "./isocline_optimization_replaced.log.lock";
    const char* replacement = "./isocline_optimization_replacement.log";
    for (int push = 0; push < 2; ++push) {
        char* original = write_shared_history(replacement, lockname, 200);
        free(write_shared_history(filename, lockname, 100));
        history_t* history = history_new(&allocator);
        CHECK(history != NULL);
        history_set_file_limit(history, -1);
        history_load_from(history, filename, 16);
        CHECK(history_push(history, "added 1") && history_push(history, "added 2"));
        allocation.written_file = filename;
        allocation.replace_at_open = replacement;
        CHECK(push != 0 ? history_push(history, "added 1") : history_remove_at(history, 1, 1));
        CHECK(allocation.replace_at_open == NULL);
        // The removal starts again in the new file, and it removes one record there.
        CHECK(push == 0 || file_matches_text(filename, original));
        CHECK(count_shared_records(filename) == (push != 0 ? 400 : 399));
        history_free(history);
        free(original);
    }
    CHECK(remove(filename) == 0 && remove(lockname) == 0);
    return true;
}

// Bash opens the file, then writes to it, and does not use the lock. A replaced file loses a record
// that bash writes between these steps.
static bool test_history_shared_file_is_not_replaced(void) {
    const char* filename = "./isocline_optimization_shared_file.log";
    const char* lockname = "./isocline_optimization_shared_file.log.lock";
    char* original = write_shared_history(filename, lockname, 100);
    history_t* history = history_new(&allocator);
    CHECK(history != NULL);
    history_set_file_limit(history, -1);
    history_load_from(history, filename, 16);
    CHECK(history_push(history, "added 1") && history_push(history, "added 2"));
    const size_t renames = rename_count;
    FILE* other = fopen(filename, "a");
    CHECK(other != NULL && history_push(history, "added 1"));
    CHECK(fputs("echo other program\n", other) >= 0 && fclose(other) == 0);
    char* text = read_text(filename);
    CHECK(count_text(text, "\necho other program\n") == 1);
    free(text);
    CHECK(rename_count == renames && file_keeps_prefix(filename, original, 2));
    CHECK(strcmp(history_get(history, 0), "echo other program") == 0);
    CHECK(strcmp(history_get(history, 1), "added 1") == 0);
    CHECK(strcmp(history_get(history, 2), "added 2") == 0);
    history_free(history);
    free(original);
    CHECK(remove(filename) == 0 && remove(lockname) == 0);
    return true;
}

int main(void) {
    const struct {
        const char* name;
        bool (*run)(void);
    } tests[] = {
        {"options_without_environment_memory", test_options_without_environment_memory},
        {"key_binding_profile_allocation_failure", test_key_binding_profile_allocation_failure},
        {"large_completions", test_large_completions},
        {"completion_edge_cases_and_budget", test_completion_edge_cases_and_budget},
        {"completion_allocation_failures", test_completion_allocation_failures},
        {"undo_memory_growth", test_undo_memory_growth},
        {"undo_randomized_roundtrips", test_undo_randomized_roundtrips},
        {"undo_allocation_failures", test_undo_allocation_failures},
        {"stringbuf_growth_and_failure", test_stringbuf_growth_and_failure},
        {"stringbuf_replace_and_conversion_contracts",
         test_stringbuf_replace_and_conversion_contracts},
        {"ascii_and_unicode_widths", test_ascii_and_unicode_widths},
        {"wrapped_ascii_layout", test_wrapped_ascii_layout},
        {"word_wrap_layout_performance", test_word_wrap_layout_performance},
        {"history_cache_reuse", test_history_cache_reuse},
        {"history_fuzzy_top_matches", test_history_fuzzy_top_matches},
        {"history_snapshot_allocation_failures", test_history_snapshot_allocation_failures},
        {"history_write_allocation_failures", test_history_write_allocation_failures},
        {"history_update_allocation_failures", test_history_update_allocation_failures},
        {"history_cache_invalidation", test_history_cache_invalidation},
        {"history_append_past_limit", test_history_append_past_limit},
        {"history_shared_file_past_limit", test_history_shared_file_past_limit},
        {"history_limit_change_keeps_hidden_records_hidden",
         test_history_limit_change_keeps_hidden_records_hidden},
        {"history_file_limit_keeps_unloaded_records",
         test_history_file_limit_keeps_unloaded_records},
        {"history_file_limit_values", test_history_file_limit_values},
        {"history_large_file", test_history_large_file},
        {"history_write_from_another_program", test_history_write_from_another_program},
        {"history_write_during_append", test_history_write_during_append},
        {"history_busy_file", test_history_busy_file},
        {"history_replaced_during_removal", test_history_replaced_during_removal},
        {"history_shared_file_is_not_replaced", test_history_shared_file_is_not_replaced},
        {"option_updates_survive_allocation_failure",
         test_option_updates_survive_allocation_failure},
        {"line_count_limits", test_line_count_limits},
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); ++i) {
        reset_measurements();
        if (!tests[i].run() || allocation.live_blocks != 0 || allocation.live_bytes != 0) {
            (void)fprintf(stderr, "FAIL %s (live blocks: %zu, bytes: %zu)\n", tests[i].name,
                          allocation.live_blocks, allocation.live_bytes);
            return 1;
        }
        (void)printf("PASS %s\n", tests[i].name);
    }
    (void)printf("All %zu isocline optimization tests passed\n", sizeof(tests) / sizeof(tests[0]));
    return 0;
}

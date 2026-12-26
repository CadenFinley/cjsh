/*
  history_test_helpers.h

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

#ifndef CJSH_TESTS_ISOCLINE_HISTORY_TEST_HELPERS_H
#define CJSH_TESTS_ISOCLINE_HISTORY_TEST_HELPERS_H

#include <string.h>
#include <sys/types.h>

#include "history.h"

// The tests read history through a snapshot, as the editor does.
static ssize_t test_history_count(history_t* history) {
    history_snapshot_t snapshot = {0};
    const ssize_t count =
        history_snapshot_load(history, &snapshot, false) ? history_snapshot_count(&snapshot) : 0;
    history_snapshot_free(history, &snapshot);
    return count;
}

// Return a copy of entry `n` (0 is the newest). The next call overwrites the copy.
static const char* test_history_get(history_t* history, ssize_t n) {
    static char copy[8192];
    history_snapshot_t snapshot = {0};
    const history_entry_t* entry = NULL;
    if (history_snapshot_load(history, &snapshot, false)) {
        entry = history_snapshot_get(&snapshot, n);
    }
    const char* result = NULL;
    if (entry != NULL && entry->command != NULL && strlen(entry->command) < sizeof(copy)) {
        memcpy(copy, entry->command, strlen(entry->command) + 1);
        result = copy;
    }
    history_snapshot_free(history, &snapshot);
    return result;
}

#endif  // CJSH_TESTS_ISOCLINE_HISTORY_TEST_HELPERS_H

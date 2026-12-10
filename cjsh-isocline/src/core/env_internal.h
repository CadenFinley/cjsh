/*
  env_internal.h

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

#ifndef IC_INTERNAL_ENV_H
#define IC_INTERNAL_ENV_H

#include "common.h"

struct ic_env_s;

typedef struct ic_env_s ic_env_t;

ic_private alloc_t ic_default_allocator(void);

// Shared helper used by the environment initializer and public setters
// to update the prompt and continuation prompt markers consistently.
ic_private void ic_env_apply_prompt_markers(ic_env_t* env, const char* prompt_marker,
                                            const char* continuation_prompt_marker);
ic_private void ic_env_apply_history_search_prompt(ic_env_t* env, const char* prompt_text);
ic_private void ic_env_apply_command_palette_prompt(ic_env_t* env, const char* prompt_text);
ic_private const char* ic_env_get_history_search_prompt(ic_env_t* env);
ic_private const char* ic_env_get_command_palette_prompt(ic_env_t* env);
ic_private bool ic_env_apply_line_wrap_marker(ic_env_t* env, const char* marker);

// Shared prompt rendering helpers
ic_private void ic_emit_continuation_indent(ic_env_t* env, const char* prompt_text);

// OSC 133 semantic terminal region helpers. These are no-ops unless the public
// terminal-region-marking option is enabled for an interactive terminal.
ic_private void ic_term_mark_prompt_start(ic_env_t* env, bool continuation_line);
ic_private void ic_term_mark_inline_prompt(ic_env_t* env, bool continuation_line);
ic_private void ic_term_mark_input_start(ic_env_t* env);
ic_private void ic_term_abort_input_region(ic_env_t* env);

#endif  // IC_INTERNAL_ENV_H

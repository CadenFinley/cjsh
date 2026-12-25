/*
  prompt.h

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

#ifndef CJSH_CORE_SRC_INTERACTIVE_PROMPT_H
#define CJSH_CORE_SRC_INTERACTIVE_PROMPT_H

#include <string>
#include <string_view>

namespace prompt {

std::string decode_bash_prompt(const std::string& text);

std::string render_primary_prompt();

std::string render_right_prompt();

std::string render_secondary_prompt();

std::string render_history_search_prompt();

std::string render_command_palette_prompt();

std::string render_prompt_eol_mark();

std::string render_trace_prompt();

// Write PS4, the text, and a newline to standard error in one write.
void write_trace_line(std::string_view text);

std::string default_primary_prompt_template();

std::string default_secondary_prompt_template();

void execute_prompt_command();

bool apply_transient_final_prompt_if_configured();

bool advance_with_transient_final_prompt(const std::string& new_buffer);

void initialize_colors();

void apply_terminal_window_title();

bool handle_async_prompt_refresh();

void set_prompt_refresh_allowed(bool allowed);

// Record the prompt that the next readline call shows, for live refresh comparisons.
void set_live_prompt_baseline(const std::string& prompt_text, const std::string& right_text);

// Prompt refresh callback for isocline. See `cjshopt prompt-refresh`.
void refresh_live_prompt(void* arg);

// Show C0 controls and DEL in caret notation, such as "^[" for ESC, and C1 controls
// as their hexadecimal code, such as "<9b>", as the command line shows them.
// When keep_line_breaks is true, newline and tab stay unchanged.
std::string caret_notation(std::string_view text, bool keep_line_breaks);

}  // namespace prompt

#endif  // CJSH_CORE_SRC_INTERACTIVE_PROMPT_H

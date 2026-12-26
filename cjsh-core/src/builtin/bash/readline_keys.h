/*
  readline_keys.h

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

#ifndef CJSH_CORE_SRC_BUILTIN_BASH_READLINE_KEYS_H
#define CJSH_CORE_SRC_BUILTIN_BASH_READLINE_KEYS_H

#include <array>
#include <string>
#include <string_view>
#include <vector>

extern "C" {
#include "keycodes.h"  // IWYU pragma: export
}

class Shell;

bool bash_handle_readline_key(ic_keycode_t key, Shell* shell);

namespace bash_readline {

inline constexpr std::array<const char*, 34> kReadlineFunctions = {
    "abort",
    "accept-line",
    "backward-char",
    "backward-delete-char",
    "backward-kill-line",
    "backward-kill-word",
    "backward-word",
    "beginning-of-history",
    "beginning-of-line",
    "clear-screen",
    "complete",
    "delete-char",
    "emacs-editing-mode",
    "end-of-history",
    "end-of-line",
    "forward-char",
    "forward-search-history",
    "forward-word",
    "kill-line",
    "kill-word",
    "next-history",
    "possible-completions",
    "previous-history",
    "redraw-current-line",
    "reverse-search-history",
    "self-insert",
    "shell-expand-line",
    "transpose-chars",
    "undo",
    "unix-line-discard",
    "unix-word-rubout",
    "vi-editing-mode",
    "vi-movement-mode",
    "yank-last-arg",
};

std::string to_lower_ascii(std::string_view text);
std::string trim_ascii(std::string_view text);
bool has_outer_quotes(std::string_view text);
std::string strip_matching_quotes(std::string_view text);
std::string decode_readline_macro_bytes(std::string_view raw_macro);
std::vector<ic_keycode_t> decode_readline_keyseq(std::string_view raw_keyseq);

}  // namespace bash_readline

#endif  // CJSH_CORE_SRC_BUILTIN_BASH_READLINE_KEYS_H

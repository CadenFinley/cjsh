/*
  editline_help.c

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

// Help: this is included into editline.c

typedef enum help_line_type_e {
    HELP_LINE_BLANK,
    HELP_LINE_HEADING,
    HELP_LINE_BINDING,
    HELP_LINE_STATIC
} help_line_type_t;

typedef struct help_line_s {
    help_line_type_t type;
    ic_key_action_t action;
    const char* text;
    const char* description;
} help_line_t;

static const help_line_t help_lines[] = {
    {HELP_LINE_BLANK, IC_KEY_ACTION__MAX, NULL, NULL},
    {HELP_LINE_HEADING, IC_KEY_ACTION__MAX, "Navigation:", NULL},
    {HELP_LINE_BINDING, IC_KEY_ACTION_CURSOR_LEFT, NULL, "go one character to the left"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_CURSOR_RIGHT_OR_COMPLETE, NULL,
     "go one character to the right"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_CURSOR_UP, NULL, "go one row up, or back in the history"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_CURSOR_DOWN, NULL,
     "go one row down, or forward in the history"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_CURSOR_WORD_PREV, NULL,
     "go to the start of the previous word"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_CURSOR_WORD_NEXT_OR_COMPLETE, NULL,
     "go to the end of the current word"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_CURSOR_LINE_START, NULL,
     "go to the start of the current line"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_CURSOR_LINE_END, NULL, "go to the end of the current line"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_CURSOR_INPUT_START, NULL,
     "go to the start of the current input"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_CURSOR_INPUT_END, NULL, "go to the end of the current input"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_CURSOR_MATCH_BRACE, NULL, "jump to matching brace"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_HISTORY_PREV, NULL, "go back in the history"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_HISTORY_NEXT, NULL, "go forward in the history"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_HISTORY_SEARCH, NULL,
     "search the history starting with the current word"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_COMMAND_PALETTE, NULL,
     "open the command palette for actions"},
    {HELP_LINE_BLANK, IC_KEY_ACTION__MAX, NULL, NULL},
    {HELP_LINE_HEADING, IC_KEY_ACTION__MAX, "Deletion:", NULL},
    {HELP_LINE_BINDING, IC_KEY_ACTION_DELETE_FORWARD, NULL, "delete the current character"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_DELETE_BACKWARD, NULL, "delete the previous character"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_DELETE_WORD_START_WS, NULL,
     "delete to preceding white space"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_DELETE_WORD_START, NULL,
     "delete to the start of the current word"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_DELETE_WORD_END, NULL,
     "delete to the end of the current word"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_DELETE_LINE_START, NULL,
     "delete to the start of the current line"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_DELETE_LINE_END, NULL,
     "delete to the end of the current line"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "esc",
     "delete the current input, or done with empty input"},
    {HELP_LINE_BLANK, IC_KEY_ACTION__MAX, NULL, NULL},
    {HELP_LINE_HEADING, IC_KEY_ACTION__MAX, "Editing:", NULL},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "enter", "accept current input"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_INSERT_NEWLINE, NULL,
     "create a new line for multi-line input"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_CLEAR_SCREEN, NULL, "clear screen"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_TRANSPOSE_CHARS, NULL,
     "swap with previous character (move character backward)"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_YANK_LAST_ARG, NULL,
     "insert the last argument from the previous command"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_UNDO, NULL, "undo"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_REDO, NULL, "redo"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_COMPLETE, NULL, "try to complete the current input"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_TOGGLE_MOUSE_REPORTING, NULL,
     "toggle mouse reporting for this prompt"},
    {HELP_LINE_BINDING, IC_KEY_ACTION_SHOW_HELP, NULL, "show help or toggle controls in a menu"},
    {HELP_LINE_BLANK, IC_KEY_ACTION__MAX, NULL, NULL},
    {HELP_LINE_HEADING, IC_KEY_ACTION__MAX, "In the completion menu:", NULL},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "enter,right", "use the currently selected completion"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "1 - 9", "use completion N from the menu"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "tab,down", "select the next completion"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "shift-tab,up", "select the previous completion"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "esc", "exit menu without completing"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "pgup,pgdn",
     "page through completions (pgdn loads more)"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "shift-up,shift-down", "page through completions"},
    {HELP_LINE_BLANK, IC_KEY_ACTION__MAX, NULL, NULL},
    {HELP_LINE_HEADING, IC_KEY_ACTION__MAX, "In the history search menu:", NULL},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "enter", "run the selected history entry"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "tab", "edit the selected history entry"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "up,down", "move selection"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "shift-up,shift-down", "page through history"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "alt-c", "toggle case-sensitive matching"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "alt-d", "toggle current-directory scope"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "alt-n", "toggle nested directories"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "alt-p", "toggle parent directories"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "alt-s", "cycle history sorting"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "esc", "exit search"},
    {HELP_LINE_BLANK, IC_KEY_ACTION__MAX, NULL, NULL},
    {HELP_LINE_HEADING, IC_KEY_ACTION__MAX, "In the command palette:", NULL},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "enter,tab", "run the selected action"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "up,down", "move selection"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "shift-up,shift-down", "page through actions"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "alt-c", "toggle case-sensitive matching"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, "esc", "exit palette"},
    {HELP_LINE_STATIC, IC_KEY_ACTION__MAX, " ", ""},
};

static const char* help_initial =
    "[ic-info]"
    "Isocline for CJ's Shell, copyright (c) 2026 Caden Finley.\n"
    "Original Isocline, copyright (c) 2021 Daan Leijen.\n"
    "This distribution of isocline is a fork of <[url]https://github.com/daanx/isocline[/url]>\n"
    "This is free software; you can redistribute it and/or\n"
    "modify it under the terms of the MIT License.\n"
    "See <[url]https://github.com/cjshell/isocline[/url]> for further "
    "information.\n"
    "We use ^<key> as a shorthand for ctrl-<key>.\n"
    "\n"
    "Overview:\n"
    "\n[ansi-lightgray]"
    "       home,ctrl-a      cursor     end,ctrl-e\n"
    "         ┌────────────────┼───────────────┐    (navigate)\n"
#ifndef __APPLE__
    "         │    ctrl-left   │  ctrl-right   │\n"
#else
    "         │     alt-left   │   alt-right   │\n"
#endif
    "         │        ┌───────┼──────┐        │    ctrl-r   : search history\n"
    "         ▼        ▼       ▼      ▼        ▼    tab      : complete word\n"
    "  prompt> [ansi-darkgray]it's the quintessential language[/]     "
    "shift-tab: insert new line\n"
    "         ▲        ▲              ▲        ▲    esc      : delete input, "
    "done\n"
    "         │        └──────────────┘        │    ctrl-z   : undo\n"
    "         │   alt-backsp        alt-d      │\n"
    "         └────────────────────────────────┘    (delete)\n"
    "       ctrl-u                          ctrl-k\n"
    "[/ansi-lightgray][/ic-info]\n";

static bool key_triggers_action(ic_keycode_t key, ic_key_action_t action) {
    ic_key_action_t configured;
    if (ic_get_key_binding(key, &configured)) {
        return configured == action;
    }
    return true;
}

static void beautify_key_label(char* label) {
    if (label == NULL) {
        return;
    }
    size_t len = strlen(label);
    if (len >= 6 && ic_strnicmp(label, "ctrl+", 5) == 0 && strchr(label + 5, '+') == NULL &&
        strlen(label + 5) == 1) {
        label[0] = '^';
        label[1] = label[5];
        label[2] = '\0';
        return;
    }
    for (size_t i = 0; i < len; ++i) {
        if (label[i] == '+') {
            label[i] = '-';
        }
    }
}

#define HELP_MAX_KEYS 64

// Collect the keys that trigger `action`: the profile defaults, or the custom bindings.
static size_t help_action_keys(ic_env_t* env, ic_key_action_t action, bool custom,
                               ic_keycode_t* keys) {
    size_t count = 0;
    if (custom) {
        for (ssize_t i = 0; env != NULL && env->key_bindings != NULL &&
                            i < env->key_binding_count && count < HELP_MAX_KEYS;
             ++i) {
            if (env->key_bindings[i].action == action) {
                keys[count++] = env->key_bindings[i].key;
            }
        }
        return count;
    }
    const char* specs = (action > IC_KEY_ACTION_NONE && action < IC_KEY_ACTION__MAX
                             ? ic_key_binding_profile_default_specs(action)
                             : NULL);
    for (const char* start = specs; start != NULL && count < HELP_MAX_KEYS;) {
        const char* end = strchr(start, '|');
        const size_t tok_len = (end != NULL ? (size_t)(end - start) : strlen(start));
        if (tok_len > 0 && tok_len < 64) {
            char token[64];
            memcpy(token, start, tok_len);
            token[tok_len] = '\0';
            size_t left = 0;
            while (token[left] == ' ') {
                left++;
            }
            size_t right = tok_len;
            while (right > left && token[right - 1] == ' ') {
                right--;
            }
            token[right] = '\0';
            ic_keycode_t key;
            if (right > left && ic_parse_key_spec(token + left, &key) &&
                key_triggers_action(key, action)) {
                keys[count++] = key;
            }
        }
        start = (end != NULL ? end + 1 : NULL);
    }
    return count;
}

static bool format_first_binding(ic_env_t* env, ic_key_action_t action, bool custom, char* buffer,
                                 size_t buflen) {
    ic_keycode_t keys[HELP_MAX_KEYS];
    const size_t count = help_action_keys(env, action, custom, keys);
    for (size_t i = 0; i < count; ++i) {
        if (ic_format_key_spec(keys[i], buffer, buflen)) {
            beautify_key_label(buffer);
            return true;
        }
    }
    return false;
}

#define HELP_MAX_LABELS 16
#define HELP_LABEL_LEN 64

static bool help_label_exists(char labels[][HELP_LABEL_LEN], size_t count, const char* label) {
    for (size_t i = 0; i < count; ++i) {
        if (ic_stricmp(labels[i], label) == 0) {
            return true;
        }
    }
    return false;
}

static void help_label_add(char labels[][HELP_LABEL_LEN], size_t* count, const char* label) {
    if (label == NULL || labels == NULL || count == NULL) {
        return;
    }
    if (*count >= HELP_MAX_LABELS) {
        return;
    }
    if (help_label_exists(labels, *count, label)) {
        return;
    }
    (void)ic_strncpy(labels[*count], HELP_LABEL_LEN, label, HELP_LABEL_LEN - 1);
    beautify_key_label(labels[*count]);
    (*count)++;
}

static void format_binding_keys(ic_env_t* env, ic_key_action_t action, char* buffer, size_t buflen,
                                bool status_hint_mode) {
    if (buffer == NULL || buflen == 0) {
        return;
    }

    if (status_hint_mode) {
        if (format_first_binding(env, action, true, buffer, buflen) ||
            format_first_binding(env, action, false, buffer, buflen)) {
            return;
        }
        (void)ic_strncpy(buffer, (ssize_t)buflen, "(unbound)", (ssize_t)buflen - 1);
        return;
    }
    char labels[HELP_MAX_LABELS][HELP_LABEL_LEN];
    size_t label_count = 0;
    for (int custom = 0; custom <= 1; ++custom) {
        ic_keycode_t keys[HELP_MAX_KEYS];
        const size_t count = help_action_keys(env, action, custom != 0, keys);
        for (size_t i = 0; i < count; ++i) {
            char formatted[64];
            if (ic_format_key_spec(keys[i], formatted, sizeof(formatted))) {
                help_label_add(labels, &label_count, formatted);
            }
        }
    }

    if (label_count == 0) {
        (void)ic_strncpy(buffer, (ssize_t)buflen, "(unbound)", (ssize_t)buflen - 1);
        return;
    }

    buffer[0] = '\0';
    size_t pos = 0;
    for (size_t i = 0; i < label_count; ++i) {
        int written = snprintf(buffer + pos, buflen - pos, "%s%s", (i == 0 ? "" : ", "), labels[i]);
        if (written < 0) {
            break;
        }
        pos += (size_t)written;
        if (pos >= buflen) {
            break;
        }
    }
}

static void edit_show_help(ic_env_t* env, editor_t* eb) {
    edit_clear(env, eb);
    bbcode_println(env->bbcode, help_initial);

    const size_t line_count = sizeof(help_lines) / sizeof(help_lines[0]);
    for (size_t i = 0; i < line_count; ++i) {
        const help_line_t* line = &help_lines[i];
        switch (line->type) {
            case HELP_LINE_BLANK:
                bbcode_println(env->bbcode, "");
                break;
            case HELP_LINE_HEADING:
                bbcode_printf(env->bbcode, "[ic-info]%s[/]\n", line->text);
                break;
            case HELP_LINE_STATIC:
                bbcode_printf(env->bbcode, "  [ic-emphasis]%-13s[/][ansi-lightgray]%s%s[/]\n",
                              line->text, (line->description[0] == 0 ? "" : ": "),
                              line->description);
                break;
            case HELP_LINE_BINDING: {
                char key_buffer[256];
                char mouse_suffix[320];
                format_binding_keys(env, line->action, key_buffer, sizeof(key_buffer), false);
                bool mouse_toggle_enabled = (line->action == IC_KEY_ACTION_TOGGLE_MOUSE_REPORTING &&
                                             eb != NULL && eb->mouse_reporting_enabled);
                mouse_suffix[0] = '\0';
                if (mouse_toggle_enabled) {
                    if (strcmp(key_buffer, "(unbound)") != 0) {
                        (void)snprintf(mouse_suffix, sizeof(mouse_suffix),
                                       " (Mouse clicking is enabled; press %s to disable)",
                                       key_buffer);
                    } else {
                        (void)ic_strncpy(mouse_suffix, (ssize_t)sizeof(mouse_suffix),
                                         " (Mouse clicking is enabled)",
                                         (ssize_t)sizeof(mouse_suffix) - 1);
                    }
                }
                bbcode_printf(env->bbcode, "  [ic-emphasis]%-13s[/][ansi-lightgray]%s%s%s[/]\n",
                              key_buffer, (line->description[0] == 0 ? "" : ": "),
                              line->description, mouse_suffix);
                break;
            }
        }
    }

    if (eb->prompt_prefix_lines > 0) {
        redraw_prompt_prefix_lines(env, eb);
    }
    eb->cur_rows = 0;
    eb->input_rows = 0;
    eb->cur_row = 0;
    eb->view_first_row = 0;
    eb->view_rows = 0;
    eb->view_input_rows = 0;
    edit_refresh(env, eb);
}

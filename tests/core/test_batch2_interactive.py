#!/usr/bin/env python3

# test_batch2_interactive.py
#
# This file is part of cjsh, CJ's Shell
#
# MIT License
#
# Copyright (c) 2026 Caden Finley
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all
# copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.

"""External terminal modes, nested suspension and session-private history drafts."""
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import termios
import unittest
from unittest import mock

from test_idle_hook_interactive import IdleHookSession, PROMPT_INPUT_START, normalize_terminal_output


class InteractiveTests(unittest.TestCase):
    binary: str

    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="cjsh-batch2-pty-")
        self.addCleanup(directory.cleanup)
        self.home = Path(directory.name)

    def session(self, history=False, *, terminal_size=None, syntax_highlighting=False,
                completions=False):
        args = [self.binary, "--no-config", "--no-titleline", "--no-prompt-vars"]
        if not completions:
            args.append("--no-completions")
        if not syntax_highlighting:
            args.append("--no-syntax-highlighting")
        if not history:
            args.append("--no-history")
        with mock.patch.dict(os.environ):
            os.environ.pop("NO_COLOR", None)
            s = IdleHookSession(self.binary, str(self.home), argv=args, terminal_size=terminal_size)
        self.addCleanup(s.close)
        s.wait_for_prompt(0)
        return s

    def test_command_path_hint_tracks_cursor(self):
        for name in ("pathprobe", "pathother"):
            executable = self.home / name
            executable.write_text("#!/bin/sh\nexit 0\n")
            executable.chmod(0o755)
        session = self.session(terminal_size=(24, 160))
        session.run_command(f"export PATH={shlex.quote(str(self.home))}:$PATH".encode())
        session.write(b"\x1b[200~pathprobe | pathother arg\x1b[201~")
        session.pump(0.2)

        start = len(session.output)
        session.write(b"\x01")  # Home: touch the first command without changing input.
        session.wait_for_normalized(f"({self.home}/pathprobe)".encode(), start)

        start = len(session.output)
        session.write(b"\x05")  # End: arguments should not show a command path.
        session.pump(0.2)
        # Cursor movement can redraw once with the old status before the status refresh.
        # Check the final frame, not the accumulated terminal output.
        final_frame = bytes(session.output[start:]).rsplit(PROMPT_INPUT_START, 1)[-1]
        self.assertNotIn(f"({self.home}/pathprobe)".encode(), final_frame)
        self.assertNotIn(f"({self.home}/pathother)".encode(), final_frame)

        start = len(session.output)
        session.write(b"\x1b[D" * 4)  # Immediately after the second command name.
        session.wait_for_normalized(f"({self.home}/pathother)".encode(), start)

    def test_shell_command_hints_use_completion_source_style(self):
        session = self.session(terminal_size=(24, 160), syntax_highlighting=True)
        session.run_command(b'cjshopt style_def builtin "ansi-red"')
        session.run_command(b"hintfunction() { :; }")
        session.run_command(b"alias hintalias='echo [value]'")
        session.run_command(b"abbr hintabbr='echo [value]'")
        for command, expected in (
            (b"echo", b"(echo) - Write arguments to standard output"),
            (b"hintfunction", b"(function) - hintfunction"),
            (b"hintalias", b"(alias) - echo [value]"),
            (b"hintabbr", b"(abbreviation) - echo [value]"),
        ):
            start = len(session.output)
            session.write(b"\x1b[200~" + command + b"\x1b[201~")
            session.wait_for_normalized(expected, start)
            source = expected.split(b" - ", 1)[0]
            self.assertIn(b"\x1b[37m" + source, bytes(session.output[start:]))
            session.write(b"\x03")
            session.pump(0.1)

        # Command syntax colors do not override the completion-style source tag.
        session.run_command(b'cjshopt style_def builtin "ansi-blue"')
        start = len(session.output)
        session.write(b"echo")
        session.wait_for_normalized(b"(echo) - Write arguments to standard output", start)
        self.assertIn(b"\x1b[37m(echo)", bytes(session.output[start:]))

    def test_function_validation_preserves_following_commands(self):
        session = self.session()
        session.run_command(b"cjshopt status-line off")
        result = self.home / "function-result"
        for definition in (
            b"cacheprobe() { :; }",
            b"cacheprobe() { nestedprobe() { :; }; nestedprobe; }",
            b"cacheprobe() ( : )",
        ):
            session.run_command(
                definition + b'\ncacheprobe\nprintf "%s\\n" complete > "$HOME/function-result"'
            )
            self.assertEqual(result.read_text(), "complete\n")
            result.unlink()

    def test_widget_edits_and_submits_the_input_buffer(self):
        session = self.session()
        insert = shlex.quote(r"'%s\n' widget-")
        append = shlex.quote(' > "$HOME/widget-result"')
        widget = (
            "cjsh-widget clear && "
            'cjsh-widget get-buffer > "$HOME/widget-cleared" && '
            "cjsh-widget set-buffer printf tail && "
            "cjsh-widget set-cursor 7 && "
            'cjsh-widget get-cursor > "$HOME/widget-cursor" && '
            f"cjsh-widget insert {insert} && "
            f"cjsh-widget append {append} && "
            "cjsh-widget accept"
        )
        binding = ["cjshopt", "keybind", "ext", "set", "alt+o", widget]
        session.run_command(shlex.join(binding).encode())

        start = len(session.output)
        session.write(b"discard this line\x1bo")
        session.wait_for_prompt(start, command_completed=True)
        self.assertEqual((self.home / "widget-cleared").read_bytes(), b"")
        self.assertEqual((self.home / "widget-cursor").read_text(), "7")
        self.assertEqual((self.home / "widget-result").read_text(), "widget-tail\n")

    def test_visible_whitespace_changes_the_display_only(self):
        for highlighting in (False, True):
            with self.subTest(syntax_highlighting=highlighting):
                session = self.session(terminal_size=(24, 120), syntax_highlighting=highlighting)
                session.run_command(b"cjshopt visible-whitespace on")
                command = "printf '%s\\n' 'café  words'".encode()
                start = len(session.output)
                session.write(b"\x1b[200~" + command + b"\x1b[201~")
                session.wait_for_normalized("café··words".encode(), start)
                session.write(b"\r")
                session.wait_for_prompt(start, command_completed=True)
                executed = session.output.index(b"\x1b]133;C", start)
                output = normalize_terminal_output(bytes(session.output[executed:]))
                self.assertTrue(output.startswith("café  words\n".encode()), output)

    def test_relative_line_numbers_follow_the_cursor(self):
        session = self.session(terminal_size=(24, 120))
        session.run_command(
            b"cjshopt line-numbers relative; cjshopt line-numbers-continuation on; "
            b"cjshopt multiline-start-lines 3"
        )
        start = len(session.output)
        session.write(b"\x1b[200~echo FIRST\necho SECOND\necho THIRD\x1b[201~")
        session.wait_for_normalized(b"1| echo SECOND\n   3| echo THIRD", start)

        start = len(session.output)
        session.write(b"\x1b[A")
        session.wait_for_normalized(b"2| echo SECOND\n   1| echo THIRD", start)
        session.write(b"\r")
        session.wait_for_prompt(start, command_completed=True)
        executed = session.output.index(b"\x1b]133;C", start)
        output = normalize_terminal_output(bytes(session.output[executed:]))
        self.assertTrue(output.startswith(b"FIRST\nSECOND\nTHIRD\n"), output)

    def test_completion_menu_highlights_the_configured_rows(self):
        fixture = self.home / "echo-fixture"
        fixture.write_text("#!/bin/sh\nprintf 'fixture ran\\n'\n")
        fixture.chmod(0o755)
        session = self.session(terminal_size=(24, 112), syntax_highlighting=True, completions=True)
        session.run_command(
            b'export PATH="$HOME"; cjshopt completion-learning off; '
            b"cjshopt completion-auto-menu off; cjshopt status-line off; "
            b"cjshopt style_def builtin ansi-red; cjshopt style_def system ansi-blue"
        )
        for mode, selected, other in (
            (b"none", False, False),
            (b"single", True, False),
            (b"all", True, True),
            (b"reverse", False, True),
        ):
            with self.subTest(mode=mode):
                session.run_command(b"cjshopt menu-highlighting " + mode)
                start = len(session.output)
                session.write(b"\x1b[200~echo\x1b[201~\t")
                session.wait_for_normalized(b"echo-fixture", start)
                frame = bytes(session.output[start:]).rsplit(b"Completions", 1)[1]
                self.assertEqual(b"\x1b[91mecho\x1b" in frame, selected, frame)
                self.assertEqual(b"\x1b[94mecho-fixture\x1b" in frame, other, frame)
                if mode != b"reverse":
                    start = len(session.output)
                    session.write(b"\x03")
                    session.wait_for_prompt(start)

        start = len(session.output)
        session.write(b"\x1b[B\r")
        session.wait_for_normalized(b"cjsh> echo-fixture", start)
        self.assertNotIn(b"\x1b]133;C", session.output[start:])
        session.write(b"\r")
        session.wait_for_prompt(start, command_completed=True)
        executed = session.output.index(b"\x1b]133;C", start)
        output = normalize_terminal_output(bytes(session.output[executed:]))
        self.assertTrue(output.startswith(b"fixture ran\n"), output)

    def test_editor_help_shows_current_bindings_without_changing_input(self):
        session = self.session(terminal_size=(45, 160))
        session.run_command(b"cjshopt keybind set history-search F8 ctrl-g")
        start = len(session.output)
        session.write(b"\x1b[200~echo HELP_INPUT\x1b[201~\x1bOP")
        session.wait_for_normalized(b"In the command palette:", start)
        output = normalize_terminal_output(bytes(session.output[start:]))
        self.assertRegex(output, rb"f8, \^g +: search the history")

        start = len(session.output)
        session.write(b"\r")
        session.wait_for_prompt(start, command_completed=True)
        executed = session.output.index(b"\x1b]133;C", start)
        output = normalize_terminal_output(bytes(session.output[executed:]))
        self.assertTrue(output.startswith(b"HELP_INPUT\n"), output)

    def test_validation_status_renders_colored_underline(self):
        session = self.session(terminal_size=(24, 160))
        session.run_command(b"unset BROWSER; cjshopt status-reporting on")
        start = len(session.output)
        session.write(b'\x1b[200~echo "$BROWSER"\x1b[201~')
        warning = (
            b"[warning] line 1 - Variable 'BROWSER' used but not defined in this script"
            b" | Define the variable before use: BROWSER=value"
        )
        session.wait_for_normalized(warning, start)
        output = bytes(session.output[start:])
        self.assertRegex(output, rb"\x1b\[4m\x1b\[58;(?:5;214|2;255;175;0)m\[warning\]")
        visible = normalize_terminal_output(output)
        for literal in (b"[4m", b"[58;5;214m", b"[0m"):
            self.assertNotIn(literal, visible)

    def test_large_buffer_status_waits_for_idle_but_short_status_does_not(self):
        session = self.session(terminal_size=(24, 160))
        session.run_command(b"cjshopt status-reporting on")

        start = len(session.output)
        session.write(b"\x1b[200~cjsh_short_missing \x1b[201~")
        session.wait_for_normalized(b"Unknown command: cjsh_short_missing", start)

        session.write(b"\x15")
        session.write(b"\x1b[200~" + (b" " * 300) + b"cjsh_debounce_missing \x1b[201~")
        start = len(session.output)
        session.pump(0.02)
        early = normalize_terminal_output(bytes(session.output[start:]))
        self.assertNotIn(b"Unknown command: cjsh_debounce_missing", early)
        session.wait_for_normalized(b"Unknown command: cjsh_debounce_missing", start)

    def test_status_callback_limits_output_and_preserves_shell_state(self):
        session = self.session(terminal_size=(26, 150))
        session.run_command(b"CJSH_STATUS_INPUT=original-in; CJSH_STATUS_OUTPUT=original-out")
        session.run_command(
            rb"""status_callback() {
                if [ "$1" = 'echo probe' ]; then
                    CJSH_STATUS_OUTPUT=$'  STATUS\t DATA  \r\n   \nSECOND\nTHIRD\nFOURTH\nFIFTH\nSIXTH\nHIDDEN';
                fi;
                return 7;
            }
            cjshopt status-line-callback status_callback"""
        )
        start = len(session.output)
        session.write(b"\x1b[200~echo probe\x1b[201~")
        session.wait_for_normalized(b"STATUS DATA\nSECOND\nTHIRD\nFOURTH\nFIFTH\nSIXTH", start)
        self.assertNotIn(b"HIDDEN", session.output[start:])

        start = len(session.output)
        session.write(b"\x03")
        session.wait_for_prompt(start)
        session.run_command(b"false")
        start = session.run_command(
            b"printf '%s|%s|%s\\n' " b'"$?" "$CJSH_STATUS_INPUT" "$CJSH_STATUS_OUTPUT"'
        )
        executed = session.output.index(b"\x1b]133;C", start)
        output = normalize_terminal_output(bytes(session.output[executed:]))
        self.assertTrue(output.startswith(b"1|original-in|original-out\n"), output)

    def test_abbreviation_expands_at_space_and_on_submission(self):
        session = self.session()
        session.run_command(b"abbr \"zzfixture=printf '%s\\n' START\"")
        start = len(session.output)
        session.write(b"zzfixture ")
        session.wait_for_normalized(rb"printf '%s\n' START ", start)
        session.write(b"SPACE\r")
        session.wait_for_prompt(start, command_completed=True)
        executed = session.output.index(b"\x1b]133;C", start)
        output = normalize_terminal_output(bytes(session.output[executed:]))
        self.assertTrue(output.startswith(b"START\nSPACE\n"), output)

        start = len(session.output)
        session.write(b"\x1b[200~zzfixture CURSOR\x1b[201~" + b"\x1b[D" * len(b"CURSOR") + b"\r")
        session.wait_for_prompt(start, command_completed=True)
        executed = session.output.index(b"\x1b]133;C", start)
        output = normalize_terminal_output(bytes(session.output[executed:]))
        self.assertTrue(output.startswith(b"START\nCURSOR\n"), output)

    def test_spelling_correction_on_history_recall_and_submission(self):
        fixture = self.home / "zzeditorprobe"
        fixture.write_text("#!/bin/sh\nprintf 'spell fixture ran\\n'\n")
        fixture.chmod(0o755)
        session = self.session(history=True, terminal_size=(25, 155), completions=True)
        session.run_command(
            b'export PATH="$HOME:/usr/bin:/bin"; cjshopt completion-learning off; '
            b"cjshopt completion-auto-menu off; cjshopt completion-spell on; "
            b"cjshopt completion-spell-enter off"
        )
        start = session.run_command(b"zzeditorprobf")
        executed = session.output.index(b"\x1b]133;C", start)
        output = normalize_terminal_output(bytes(session.output[executed:]))
        self.assertIn(b"zzeditorprobf: command not found", output)

        start = len(session.output)
        session.write(b"\x1b[1;2A")
        session.wait_for_normalized(b"cjsh> zzeditorprobe", start)
        session.write(b"\r")
        session.wait_for_prompt(start, command_completed=True)
        executed = session.output.index(b"\x1b]133;C", start)
        output = normalize_terminal_output(bytes(session.output[executed:]))
        self.assertTrue(output.startswith(b"spell fixture ran\n"), output)

        session.run_command(b"cjshopt completion-spell-enter on")
        start = session.run_command(b"zzeditorprobf")
        executed = session.output.index(b"\x1b]133;C", start)
        output = normalize_terminal_output(bytes(session.output[executed:]))
        self.assertTrue(output.startswith(b"spell fixture ran\n"), output)

    def test_completion_menu_updates_when_editing_at_the_cursor(self):
        for suffix in ("ascii", "éclair"):
            fixture = self.home / f"zzmenu{suffix}"
            fixture.write_text(f"#!/bin/sh\nprintf '{suffix}\\n'\n")
            fixture.chmod(0o755)
        session = self.session(terminal_size=(26, 120), completions=True)
        session.run_command(
            b'export PATH="$HOME:/usr/bin:/bin"; cjshopt completion-learning off; '
            b"cjshopt completion-auto-menu off; cjshopt completion-spell off; "
            b"cjshopt auto-tab off; cjshopt status-line off"
        )
        start = len(session.output)
        session.write(b"\x1b[200~zzmenuX\x1b[201~\x1b[D\t")
        session.wait_for_normalized(b"Completions", start)

        start = len(session.output)
        session.write(b"\x1b[3~")
        session.wait_for_normalized(b"cjsh> zzmenu\nCompletions", start)
        start = len(session.output)
        session.write("é".encode())
        session.wait_for_normalized("zzmenuéclair".encode(), start)
        output = normalize_terminal_output(bytes(session.output[start:]))
        self.assertNotIn(b"zzmenuascii", output.rsplit(b"Completions", 1)[-1])

        start = len(session.output)
        session.write(b"\t")
        session.wait_for_normalized("cjsh> zzmenuéclair ".encode(), start)
        session.write(b"\r")
        session.wait_for_prompt(start, command_completed=True)
        executed = session.output.index(b"\x1b]133;C", start)
        output = normalize_terminal_output(bytes(session.output[executed:]))
        self.assertTrue(output.startswith("éclair\n".encode()), output)

    def test_multiline_loop_closes_after_body_command(self):
        session = self.session(terminal_size=(24, 120))
        session.run_command(b"cjshopt status-line off")
        start = len(session.output)
        session.write(b"for i in {1..100}; do\r")
        session.wait_for_normalized(b"\n    >", start)
        self.assertNotIn(b"\x1b]133;C", session.output[start:])

        start = len(session.output)
        session.write(b"echo $i; done\r")
        output_start = session.wait_for(b"\x1b]133;C", start)
        session.wait_for_prompt(output_start, command_completed=True)
        output = normalize_terminal_output(bytes(session.output[output_start:]))
        expected = b"".join(f"{i}\n".encode() for i in range(1, 101))
        self.assertIn(expected, output)
        self.assertNotIn(b"[critical]", output)

        start = session.run_command(b"if false; then\n echo wrong; else echo branch-ok; fi")
        output_start = session.output.index(b"\x1b]133;C", start)
        output = normalize_terminal_output(bytes(session.output[output_start:]))
        self.assertIn(b"branch-ok\n", output)
        self.assertNotIn(b"wrong\n", output)

    def test_syntax_tree_decides_where_a_command_ends(self):
        # A $( ) that spans lines is one command, from the continuation prompt.
        result = self.home / "tree-result"
        for dialect in ([], ["--posix"]):
            with self.subTest(dialect=dialect):
                args = [self.binary, *dialect, "--no-config", "--no-titleline",
                        "--no-prompt-vars", "--no-completions", "--no-syntax-highlighting",
                        "--no-history"]
                session = IdleHookSession(self.binary, str(self.home), argv=args,
                                          terminal_size=(24, 120))
                self.addCleanup(session.close)
                session.wait_for_prompt(0)
                session.run_command(b"cjshopt status-line off" if not dialect else b":")
                start = len(session.output)
                # Delete removes the ) that the editor inserts after "(".
                session.write(b"x=$(\x1b[3~\r")
                session.wait_for_normalized(b"\n    >", start)
                self.assertNotIn(b"\x1b]133;C", session.output[start:])
                for line in (b"echo a", b"echo b", b")"):
                    session.write(line + b"\r")
                session.wait_for_prompt(start, command_completed=True)
                session.run_command(b'printf "%s\\n" "[$x]" > "$HOME/tree-result"')
                self.assertEqual(result.read_text(), "[a\nb]\n")
                result.unlink()

    def test_piped_and_interactive_continuations(self):
        script = b"printf '%s\\n' one |\ncat\ncat <<EOF\nbody\nEOF\nprintf 'recovered\\n'\n"
        env = dict(os.environ, HOME=str(self.home), XDG_CONFIG_HOME=str(self.home / ".config"),
                   XDG_CACHE_HOME=str(self.home), LC_ALL="C")
        result = subprocess.run(
            [self.binary, "--no-config", "--no-history"], input=script,
            cwd=self.home, env=env, capture_output=True, timeout=10,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, b"")
        self.assertEqual(result.stdout, b"one\nbody\nrecovered\n")

        session = self.session()
        start = len(session.output)
        session.write(b"printf '%s\\n' one |\r")
        session.wait_for_normalized(b"\n    >", start)
        self.assertNotIn(b"\x1b]133;C", session.output[start:])
        session.write(b"cat\r")
        output_start = session.wait_for(b"\x1b]133;C", start)
        session.wait_for_prompt(output_start, command_completed=True)
        self.assertIn(b"one\n", normalize_terminal_output(bytes(session.output[output_start:])))

        start = len(session.output)
        session.write(b"cat <<EOF\r")
        session.wait_for_normalized(b"\n    >", start)
        session.write(b"body\rEOF\r")
        output_start = session.wait_for(b"\x1b]133;C", start)
        session.wait_for_prompt(output_start, command_completed=True)
        self.assertIn(b"body\n", normalize_terminal_output(bytes(session.output[output_start:])))

        start = len(session.output)
        session.write(b"echo interrupted |\x03")
        session.wait_for_prompt(start)
        start = session.run_command(b"echo recovered")
        self.assertIn(b"recovered\n", normalize_terminal_output(bytes(session.output[start:])))

    def test_palette_tracks_binding_changes_between_prompts(self):
        # Keep the custom entry below the initial viewport so the search must find it.
        session = self.session(terminal_size=(24, 80))

        def search(expected):
            start = len(session.output)
            session.write(b"\x1bpzzpalettefixture")
            # Underlining the search match inserts ANSI codes inside the title.
            session.wait_for_normalized(expected, start)
            end = len(session.output)
            session.write(b"\x03")
            session.wait_for_prompt(end)

        for title in ("zzpalettefixture First", "zzpalettefixture Changed"):
            session.run_command(shlex.join([
                "cjshopt", "keybind", "ext", "set", "palette:fixture",
                "--title", title, ":",
            ]).encode())
            search(title.encode())
            # Unrelated commands preserve the installed palette.
            session.run_command(b":")
            search(title.encode())
        session.run_command(b"cjshopt keybind ext clear palette:fixture")
        search(b"No matches - showing all actions")

    def test_external_modes_persist_while_editor_remains_usable(self):
        session = self.session()
        probe = self.home / "term.py"
        result = self.home / "modes"
        probe.write_text('import termios,sys,json\na=termios.tcgetattr(0)\n'
                         'json.dump([*a[:4], [v if isinstance(v,int) else v[0] for v in a[6]]], open(sys.argv[1],"w"))\n')
        def modes():
            session.run_command(shlex.join([sys.executable, str(probe), str(result)]).encode())
            return json.loads(result.read_text())
        initial = modes()
        editor = termios.tcgetattr(session.fd)
        for command, field, flag in (("stty -isig", 3, termios.ISIG),
                                      ("stty -icrnl", 0, termios.ICRNL),
                                      ("stty -opost", 1, termios.OPOST)):
            session.run_command(command.encode())
            self.assertFalse(modes()[field] & flag)
            self.assertEqual(termios.tcgetattr(session.fd), editor)
        session.run_command(b"stty intr '^]' erase '^H' eof '^F'")
        observed = modes()
        self.assertEqual(observed[4][termios.VINTR], 29)
        self.assertEqual(observed[4][termios.VERASE], 8)
        self.assertEqual(observed[4][termios.VEOF], 6)
        session.run_command(b"sh -c 'stty raw -echo; kill -KILL $$'")
        self.assertEqual(modes(), observed)
        session.run_command(b"stty sane")
        self.assertTrue(modes()[3] & termios.ICANON)
        self.assertTrue(initial[3] & termios.ICANON)

    def test_nested_suspend_login_override_and_resume(self):
        for login in (False, True):
            with self.subTest(login=login):
                session = self.session()
                nested = [self.binary, "--no-config", "--no-titleline", "--no-prompt-vars", "--no-history"]
                if login:
                    nested += ["-l"]
                start = len(session.output)
                session.write(shlex.join(nested).encode() + b"\r")
                command_start = session.wait_for(b"\x1b]133;C", start)
                session.wait_for_prompt(command_start)
                child = os.tcgetpgrp(session.fd)
                self.assertNotEqual(child, session.pid)
                if login:
                    start = session.run_command(b"suspend")
                    self.assertIn(b"cannot suspend a login shell", session.output[start:])
                start = len(session.output)
                session.write(b"suspend -f\r" if login else b"suspend\r")
                session.wait_for_prompt(start, command_completed=True)
                self.assertEqual(os.tcgetpgrp(session.fd), session.pid)
                start = session.run_command(b"echo parent-usable")
                self.assertIn(b"parent-usable", session.output[start:])
                start = len(session.output)
                session.write(b"fg\r")
                session.wait_for_prompt(start, command_completed=True)
                self.assertEqual(os.tcgetpgrp(session.fd), child)
                session.run_command(b"echo child-usable")
                start = len(session.output)
                session.write(b"exit\r")
                session.wait_for_prompt(start, command_completed=True)
                self.assertEqual(os.tcgetpgrp(session.fd), session.pid)
                session.write(b"exit\r")
                self.assertEqual(session.wait_for_exit(), 0)

    def test_history_drafts_never_overwrite_other_sessions(self):
        first = self.session(history=True)
        second = self.session(history=True)
        path = self.home / ".cache/cjsh/history.txt"
        first.write(b"unfinished-secret-draft")
        first.pump(.1)
        self.assertNotIn("unfinished", path.read_text())
        second.run_command(b"echo second-committed")
        first.write(b"\x03")
        first.wait_for_prompt(len(first.output))
        first.run_command(b"echo first-committed")
        text = path.read_text()
        self.assertIn("echo second-committed", text)
        self.assertIn("echo first-committed", text)
        self.assertNotIn("unfinished", text)
        first.write(b"exit\r")
        second.write(b"exit\r")
        self.assertEqual(first.wait_for_exit(), 0)
        self.assertEqual(second.wait_for_exit(), 0)
        text = path.read_text()
        self.assertIn("echo second-committed", text)
        self.assertIn("echo first-committed", text)

    def test_highlighter_survives_paths_it_cannot_inspect(self):
        locked = self.home / "locked"
        locked.mkdir()
        locked.chmod(0)
        self.addCleanup(locked.chmod, 0o700)
        session = self.session(syntax_highlighting=True)
        session.run_command(f"cd {shlex.quote(str(self.home))}".encode())
        for word in (b"./locked/x", b"./" + b"a" * 300):
            with self.subTest(word=word[:12]):
                session.write(b"sudo " + word)
                session.pump(0.3)
                session.write(b"\x03")
                start = session.run_command(b"echo alive")
                session.wait_for_normalized(b"\nalive\n", start)

    def test_ignoreeof_counts_only_consecutive_eofs(self):
        session = self.session()
        session.run_command(b"set -o ignoreeof; IGNOREEOF=1")
        for _ in range(2):
            start = len(session.output)
            session.write(b"\x04")
            session.wait_for(b"Use 'exit'", start)
            session.run_command(b"true")
        # Blank and comment lines run no command, so the count continues.
        start = len(session.output)
        session.write(b"\x04")
        session.wait_for(b"Use 'exit'", start)
        session.run_command(b"# comment")
        session.write(b"\x04")
        self.assertEqual(session.wait_for_exit(), 0)

    def test_file_completion_follows_the_effective_command(self):
        (self.home / "file.txt").write_text("")
        (self.home / "fidir").mkdir()
        session = self.session(terminal_size=(24, 160), completions=True)
        session.run_command(
            f"cd {shlex.quote(str(self.home))}; ".encode() +
            b"cjshopt completion-learning off; cjshopt completion-auto-menu off; "
            b"cjshopt completion-spell off; cjshopt auto-tab off; "
            b"ls() { printf '<%s>\\n' \"$@\"; }"
        )
        start = len(session.output)
        session.write(b"ls file\t\r")
        session.wait_for_prompt(start, command_completed=True)
        self.assertIn(b"<file.txt>", normalize_terminal_output(bytes(session.output[start:])))

        # cd completes only directories after a subshell "(" and prefix assignments.
        for typed in (b"(cd fi", b"FOO+=x cd fi", b"arr[0]=x cd fi"):
            with self.subTest(typed=typed):
                start = len(session.output)
                session.write(typed + b"\t")
                session.wait_for_normalized(typed[:-2] + b"fidir/", start)
                session.write(b"\x03")
                session.run_command(b":")

        start = len(session.output)
        session.write(b"(cd fi\t")
        session.wait_for_normalized(b"(cd fidir/", start)
        session.write(b" && pwd)\r")
        session.wait_for_prompt(start, command_completed=True)
        output = normalize_terminal_output(bytes(session.output[start:]))
        self.assertIn(f"{self.home}/fidir\n".encode(), output)
        self.assertNotIn(b"Unknown command", output)

    def test_no_config_keeps_history_enabled(self):
        session = self.session(history=True)
        session.run_command(b"echo persisted-without-config")
        path = self.home / ".cache/cjsh/history.txt"
        self.assertIn("echo persisted-without-config", path.read_text())
        original = path.read_bytes()
        session.run_command(b"cjshopt set-history-max 0")
        session.run_command(b"echo not-recorded")
        self.assertEqual(path.read_bytes(), original)
        session.run_command(b"cjshopt set-history-max 3")
        for number in range(5):
            session.run_command(f"echo retained-{number}".encode())
        commands = [line for line in path.read_text().splitlines() if not line.startswith("#")]
        self.assertEqual(commands, ["echo retained-2", "echo retained-3", "echo retained-4"])

    def test_standard_history_variables_control_persistence(self):
        history_file = self.home / "bash-history"
        environment = {
            "HISTFILE": str(history_file),
            "HISTSIZE": "2",
            "HISTCONTROL": "ignoreboth",
            "HISTIGNORE": "echo ignored*",
        }
        with mock.patch.dict(os.environ, environment):
            os.environ.pop("CJSH_HISTORY_FILE", None)
            session = self.session(history=True)
        self.addCleanup(session.close)
        session.run_command(b"echo retained")
        session.run_command(b" echo ignored-space")
        session.run_command(b"echo duplicate")
        session.run_command(b"echo duplicate")
        session.run_command(b"echo ignored-pattern")
        session.run_command(b"echo retained-two")
        start = len(session.output)
        session.write(b"\x1b[A\x1b[A\x1b[A\r")
        session.wait_for_prompt(start, command_completed=True)
        recalled = normalize_terminal_output(bytes(session.output[start:]))
        self.assertIn(b"echo duplicate", recalled)
        self.assertIn(b"duplicate\n", recalled)
        commands = [line for line in history_file.read_text().splitlines()
                    if line and not line.startswith("#")]
        self.assertEqual(commands, ["echo retained-two", "echo duplicate"])
        session.write(b"exit\r")
        self.assertEqual(session.wait_for_exit(), 0)
        self.assertTrue(history_file.is_file())
        self.assertFalse((self.home / ".cache/cjsh/history.txt").exists())


if __name__ == "__main__":
    InteractiveTests.binary = str(Path(sys.argv[1]).resolve())
    unittest.main(argv=[sys.argv[0]], verbosity=2)

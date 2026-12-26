#!/usr/bin/env python3

# tools.py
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

"""Give the Oils specs the tools that their expected output needs.

The suite expects GNU formats and Python 2. A clean macOS has BSD tools and no Python 2.
Every machine gets the same tools. The harness installs this file under each name in TOOLS,
and the name selects the tool. Each tool supports only the options that the specs use.
"""
import io
import os
import re
import shutil
import stat
import sys

ESCAPES = {0: '\\0', 7: '\\a', 8: '\\b', 9: '\\t', 10: '\\n', 11: '\\v', 12: '\\f', 13: '\\r'}


def read_input(names):
    return sys.stdin.buffer.read() if not names else b''.join(open(name, 'rb').read() for name in names)


def od(args):
    """Support -A n with -c, -t c, and -t x1."""
    formats = []
    while args:
        option = args.pop(0)
        if option == '-A' and args.pop(0) == 'n':
            continue
        if option == '-c':
            formats.append('c')
        elif option == '-t' and args[0] in ('c', 'x1'):
            formats.append(args.pop(0))
        else:
            sys.exit('od: unsupported option ' + option)
    data = read_input([])
    width = 4 if 'c' in formats else 3
    for start in range(0, len(data), 16):
        for kind in formats:
            fields = [('%02x' % byte if kind == 'x1' else ESCAPES.get(byte) or
                       (chr(byte) if 32 <= byte < 127 else '%03o' % byte)) for byte in data[start:start + 16]]
            print(''.join(field.rjust(width) for field in fields))


def wc(args):
    """Support -l, -w, -c, and --bytes. GNU wc writes one count of one input without padding."""
    options = {'--bytes' if arg == '-c' else arg for arg in args if arg.startswith('-')} or {'-l', '-w', '--bytes'}
    if not options <= {'-l', '-w', '--bytes'}:
        sys.exit('wc: unsupported option')
    names = [arg for arg in args if not arg.startswith('-')]
    status, rows, size = 0, [], 0
    for name in names or [None]:
        try:
            data = read_input([name] if name else [])
        except OSError as error:
            print('wc: %s: %s' % (name, error.strerror), file=sys.stderr)
            status = 1
            continue
        size += len(data)
        rows.append(([count for option, count in (('-l', data.count(b'\n')), ('-w', len(data.split())),
                                                  ('--bytes', len(data))) if option in options], name))
    if len(names) > 1:
        rows.append(([sum(column) for column in zip(*(counts for counts, _ in rows))], 'total'))
    # GNU wc aligns its columns to the size of its files. It does not know the size of a pipe.
    sized = names or stat.S_ISREG(os.fstat(0).st_mode)
    width = 1 if len(options) == 1 and len(names) <= 1 else len(str(size)) if sized else 7
    for counts, name in rows:
        print(' '.join([str(count).rjust(width) for count in counts] + ([name] if name else [])))
    return status


def octal_permissions(args):
    """Support -c %a, the octal permissions of each file."""
    if args[:2] != ['-c', '%a']:
        sys.exit('stat: unsupported option')
    for name in args[2:]:
        print('%o' % (os.stat(name).st_mode & 0o7777))


def sed(args):
    """Run sed with the GNU forms \\+, \\t, and --regexp-extended."""
    extended = not {'-E', '-r', '--regexp-extended'}.isdisjoint(args)
    forms = {'\\t': '\t'} if extended else {'\\t': '\t', '\\+': '\\{1,\\}'}
    args = ['-E' if arg == '--regexp-extended' else
            re.sub(r'\\.', lambda form: forms.get(form[0], form[0]), arg) for arg in args]
    path = shutil.which('sed', path='/usr/bin:/bin')
    os.execv(path, [path] + args)


def tac(args):
    for name in args or [None]:
        lines = read_input([name] if name else []).splitlines(keepends=True)
        sys.stdout.buffer.write(b''.join(reversed(lines)))


def python2(args):
    """Run a short Python 2 program. Each string holds bytes, as a Python 2 str does."""
    if args[0] != '-c':
        sys.exit('python2: unsupported option')
    program = re.sub(r'\bprint (?=[^(\s])(.*)', r'print(\1)', args[1])
    sys.argv = ['-c'] + [os.fsencode(arg).decode('latin-1') for arg in args[2:]]
    sys.stdout.flush()
    sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='latin-1', newline='')
    exec(program, {'__name__': '__main__', 'repr': ascii})


TOOLS = {'od': od, 'python2': python2, 'sed': sed, 'stat': octal_permissions, 'tac': tac, 'wc': wc}

if __name__ == '__main__':
    sys.exit(TOOLS[os.path.basename(sys.argv[0])](sys.argv[1:]))

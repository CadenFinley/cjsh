#!/usr/bin/env python3

# corpus_check.py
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

"""Run `cjsh -n` on real and generated scripts. Each script on the pass list must pass in 2 seconds.

Usage: corpus_check.py CJSH OILS_DIR WORK_DIR [--update]

Real scripts come from the pinned Oils checkout (baseline/corpus-oils.txt, paths relative to
OILS_DIR). Generated scripts need no external files. baseline/corpus-pass.txt lists the scripts
that pass today. A script on that list that fails or runs longer than 2 seconds is a REGRESSION
(exit status 1). A script that passes but is not on the list prints NEW_PASS.
With --update, and without a regression, the command adds the new passes to the list.
"""
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
LIMIT = 2.0


def autoconf_script(lines=25000):
    """Autoconf-style blocks: if/fi, case/esac, { ... || ... } and here-documents."""
    out, count, i = [], 0, 0
    while count < lines:
        kind = i % 4
        if kind == 0:
            block = 'if test "x$a%d" = xyes; then\n  b=1\nelse\n  b=2\nfi\n' % i
        elif kind == 1:
            block = 'case $host%d in\n  *linux*) c=1 ;;\n  *) c=2 ;;\nesac\n' % i
        elif kind == 2:
            block = 'test -n "$d%d" && {\n  test -z "$e" ||\n    d%d=1\n}\n' % (i, i)
        else:
            block = 'cat >conftest%d.c <<_ACEOF\nint main(void) { return %d; }\n_ACEOF\n' % (i, i)
        out.append(block)
        count += block.count('\n')
        i += 1
    return ''.join(out)


def function_script(lines=2000):
    return 'f() {\n' + ''.join('  x=%d; echo "$x" >/dev/null\n' % i for i in range(lines - 2)) + '}\n'


def candidates(oils_dir, work):
    """Yield (name, script path or None, stdin text or None)."""
    for line in open(os.path.join(HERE, 'baseline', 'corpus-oils.txt')):
        if line.strip():
            yield 'oils:' + line.strip(), os.path.join(oils_dir, line.strip()), None
    path = os.path.join(work, 'autoconf-25000.sh')
    open(path, 'w').write(autoconf_script())
    yield 'gen:autoconf-25000', path, None
    yield 'gen:function-2000-stdin', None, function_script()


def run(cjsh, script, stdin, home):
    argv = [cjsh, '-n'] + ([script] if script else [])
    start = time.perf_counter()
    try:
        p = subprocess.run(argv, input=(stdin or '').encode(), capture_output=True, timeout=LIMIT,
                           env={'HOME': home, 'PATH': '/usr/bin:/bin'})
        ok = p.returncode == 0
    except subprocess.TimeoutExpired:
        ok = False
    return ok, time.perf_counter() - start


def main():
    cjsh, oils_dir, work = sys.argv[1:4]
    os.makedirs(work, exist_ok=True)
    home = os.path.join(work, 'home')
    os.makedirs(home, exist_ok=True)
    listed = {l.strip() for l in open(os.path.join(HERE, 'baseline', 'corpus-pass.txt')) if l.strip() and not l.startswith('#')}
    passing, bad = [], 0
    failed = skipped = 0
    for name, script, stdin in candidates(oils_dir, work):
        if script and not os.path.exists(script):
            print('REGRESSION\tmissing file\t' + name if name in listed else 'MISSING\t' + name)
            bad += name in listed
            if name in listed:
                failed += 1
            else:
                skipped += 1
            continue
        ok, secs = run(cjsh, script, stdin, home)
        if ok:
            passing.append(name)
        else:
            failed += 1
        if name in listed and not ok:
            print('REGRESSION\tfails or takes more than %.0f s\t%s' % (LIMIT, name))
            bad += 1
        elif ok and name not in listed:
            print('NEW_PASS\t%s\t%.2f s' % (name, secs))
    print('passing=%d listed=%d regressions=%d' % (len(passing), len(listed), bad))
    if '--update' in sys.argv:
        if bad:
            sys.exit('refusing to update the pass list while regressions exist')
        path = os.path.join(HERE, 'baseline', 'corpus-pass.txt')
        comments = [l for l in open(path) if l.startswith('#')]
        open(path, 'w').write(''.join(comments) + '\n'.join(sorted(listed | set(passing))) + '\n')
    print(f'CJSH_TEST_COUNTS passed={len(passing)} failed={failed} skipped={skipped} regressions={bad}')
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()

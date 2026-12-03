#!/usr/bin/env python3

# crash_matrix.py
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

"""Run cjsh on redirection prefix x compound command x ending, in three input modes.

Usage: crash_matrix.py CJSH KNOWN_CRASH_LIST WORK_DIR [--print-cases]

A case passes when cjsh exits by exit() within 5 seconds. A signal or a time-out is a crash.
The exit status is not checked. KNOWN_CRASH_LIST has one "MODE<TAB>COMMAND" line for each
case that crashes today. The command exits with status 1 for a crash that is not on the list.
It prints NEW_PASS for a listed case that no longer crashes.
"""
import concurrent.futures as cf
import os
import subprocess
import sys

LIMIT = 5

PREFIXES = ['', '>o', '2>&1', '<f', '>>o', '3>o']
# keyword or group: (complete short body, unclosed body)
GROUPS = {
    'for': ('for i in a; do :; done', 'for i in a; do :'),
    'while': ('while false; do :; done', 'while true; do :'),
    'until': ('until true; do :; done', 'until false; do :'),
    'if': ('if true; then :; fi', 'if true; then :'),
    'case': ('case x in x) :;; esac', 'case x in x) :;;'),
    'select': ('select i in a; do break; done', 'select i in a; do :'),
    '{': ('{ :; }', '{ :'),
    '(': ('( : )', '( :'),
    '!': ('! true', '! { :'),
}
ENDINGS = ['nothing', 'complete', 'unclosed']
MODES = ['c', 'file', 'stdin']


def cases():
    for prefix in PREFIXES:
        for keyword, (complete, unclosed) in GROUPS.items():
            for ending in ENDINGS:
                text = {'nothing': keyword, 'complete': complete, 'unclosed': unclosed}[ending]
                yield (prefix + ' ' + text).strip()


def run(cjsh, mode, text, index, work):
    d = os.path.join(work, 'case-%d' % index)
    os.makedirs(d, exist_ok=True)
    open(os.path.join(d, 'f'), 'w').close()
    home = os.path.join(work, 'home')
    os.makedirs(home, exist_ok=True)
    argv, stdin = [cjsh], b''
    if mode == 'c':
        argv += ['-c', text]
    elif mode == 'file':
        open(os.path.join(d, 'script'), 'w').write(text + '\n')
        argv += ['script']
    else:
        stdin = (text + '\n').encode()
    try:
        p = subprocess.run(argv, input=stdin, cwd=d, env={'PATH': '', 'HOME': home},
                           capture_output=True, timeout=LIMIT)
    except subprocess.TimeoutExpired:
        return 'TIMEOUT'
    return 'SIGNAL %d' % -p.returncode if p.returncode < 0 else None


def main():
    args = [a for a in sys.argv[1:] if a != '--print-cases']
    if '--print-cases' in sys.argv:
        print('\n'.join(cases()))
        return
    cjsh, known_path, work = args
    known = {l.rstrip('\n') for l in open(known_path) if l.strip() and not l.startswith('#')}
    os.makedirs(work, exist_ok=True)
    jobs = [(m, t) for m in MODES for t in cases()]
    with cf.ThreadPoolExecutor(max_workers=4) as ex:
        results = list(ex.map(lambda ij: run(cjsh, ij[1][0], ij[1][1], ij[0], work), enumerate(jobs)))
    bad, crashing = 0, 0
    for (mode, text), result in zip(jobs, results):
        key = '%s\t%s' % (mode, text)
        if result:
            crashing += 1
            if key not in known:
                print('FAIL\t%s\t%s' % (result, key))
                bad += 1
        elif key in known:
            print('NEW_PASS\t' + key)
    print('cases=%d crashing=%d known=%d unexpected=%d' % (len(jobs), crashing, len(known), bad))
    print(f'CJSH_TEST_COUNTS passed={len(jobs) - crashing} failed={crashing} skipped=0 regressions={bad}')
    sys.exit(1 if bad else 0)


if __name__ == '__main__':
    main()

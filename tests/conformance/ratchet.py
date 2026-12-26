#!/usr/bin/env python3

# ratchet.py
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

"""Compare a conformance run with a pass-list baseline.

Exit status 1 if any case in the baseline no longer passes (a regression).
New passes are listed so the baseline can be raised.

Usage:
  ratchet.py oils RESULTS_JSON SHELL_LABEL BASELINE_TXT [--write-new NEW_BASELINE_TXT]
  ratchet.py yash RESULTS_DIR BASELINE_TXT [--write-new NEW_BASELINE_TXT]

Use --report-only in place of BASELINE_TXT to report outcomes on another platform.
"""
import glob
import json
import os
import re
import sys


def oils_results(results, label):
    passes = ['%s#%d\t%s' % (v['spec'], v['line'], v['desc'])
              for v in results.values() if v['shells'][label]['verdict'] == 'PASS']
    return set(passes), len(passes), len(results) - len(passes), 0, 0


def yash_results(reports):
    ok = set()
    passed = failed = skipped = interrupted = 0
    for report in reports:
        pending = False
        with open(report, errors='replace') as stream:
            for line in stream:
                if line.startswith('%%% START:'):
                    interrupted += pending
                    pending = True
                elif line.startswith('%%% ERROR[PASSED_UNEXPECTEDLY]: '):
                    # The suite expects yash to fail this check. A shell that meets it passes.
                    ok.add(line.rstrip('\n').partition(': ')[2])
                    passed += 1
                    pending = False
                elif line.startswith('%%% ERROR['):
                    failed += 1
                    pending = False
                elif line.startswith('%%% SKIPPED:'):
                    skipped += 1
                    pending = False
                else:
                    m = re.match(r'%%% OK\[[^\]]*\]: (.*)$', line.rstrip('\n'))
                    if m:
                        ok.add(m.group(1))
                        passed += 1
                        pending = False
        interrupted += pending
    return ok, passed, failed + interrupted, skipped, interrupted


def main():
    args = sys.argv[1:]
    write_new = None
    if '--write-new' in args:
        i = args.index('--write-new')
        write_new = args[i + 1]
        del args[i:i + 2]
    incomplete = 0
    details = {}
    if args[0] == 'oils':
        _, results, label, baseline = args
        with open(results) as stream:
            cases = json.load(stream)
        details = {'%s#%d\t%s' % (case['spec'], case['line'], case['desc']): case['shells'][label]
                   for case in cases.values()}
        now, passed, failed, skipped, interrupted = oils_results(cases, label)
        if baseline == '--report-only':
            incomplete = sum(case['shells'][label]['verdict'] in ('CRASH', 'TIMEOUT')
                             for case in cases.values())
    elif args[0] == 'yash':
        _, results, baseline = args
        now, passed, failed, skipped, interrupted = yash_results(
            glob.glob(os.path.join(results, '*-p.trs')))
    else:
        sys.exit(__doc__)
    if baseline == '--report-only':
        if write_new:
            sys.exit('--report-only cannot update a pass list')
        print(f'CJSH_TEST_COUNTS passed={passed} failed={failed} skipped={skipped}')
        if incomplete or interrupted or passed + failed + skipped == 0:
            sys.exit(f'Incomplete run: {incomplete} crashes or timeouts, {interrupted} interrupted cases, '
                     f'{passed + failed + skipped} total cases')
        return
    base = {l for l in open(baseline).read().split('\n') if l}
    lost = sorted(base - now)
    gained = sorted(now - base)
    print('baseline=%d now=%d regressions=%d new_passes=%d' % (len(base), len(now), len(lost), len(gained)))
    for l in lost:
        print('REGRESSION\t' + l)
        if l in details:
            # The result shows why a case that passes on other machines fails here.
            print('RESULT\t' + json.dumps(details[l]))
    for l in gained:
        print('NEW_PASS\t' + l)
    if write_new:
        if lost:
            sys.exit('refusing to write a new baseline while regressions exist')
        open(write_new, 'w').write('\n'.join(sorted(base | now)) + '\n')
    print(f'CJSH_TEST_COUNTS passed={passed} failed={failed} skipped={skipped} '
          f'regressions={len(lost)} interrupted={interrupted}')
    sys.exit(1 if lost else 0)


if __name__ == '__main__':
    main()

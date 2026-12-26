#!/usr/bin/env python3

# run_spec.py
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

"""Run Oils specs with the dialect expectations in tests/README.md."""
import concurrent.futures as cf
import json
import os
import re
import shutil
import subprocess
import sys

KV = re.compile(r'##\s+(?:(OK(?:-\d)?|BUG(?:-\d)?|N-I)\s+([\w+/]+)\s+)?([\w\-]+):\s*(.*)')
END = re.compile(r'##\s+END')
# The LLVM profile runtime of a coverage build sets this variable in each process of the
# shell. A case that lists the variables then prints one more line.
PROFILE_RUNTIME_LINE = re.compile(r'^__LLVM_PROFILE_RT_INIT_ONCE=.*\n?', re.M)

# A case passes when the result equals the default expectation of the suite, or the default
# expectation with the values that an OK, BUG, or N-I annotation gives for the reference shell.
REFERENCE_SHELL = {'cjsh': 'bash', 'cjsh_bash': 'bash', 'cjsh_posix': 'dash'}

# Each entry replaces the accepted results of one case. The comment gives the evidence.
NATIVE_AND_BASH_RESULTS = {
    # Bash 5.3.20 keeps an unset name local until its declaring function returns. The suite
    # records that result only for dash, and it records an older result for Bash.
    ('assign', 281): {'stdout': 'x=temp-binding\nx=mutated-temp\nx=local\nx=\nx=global\n'},
    ('assign', 397): {'stdout': 'x=temp-binding\nx=local\n- operator = default\n:- operator = default\n'},
    # The case turns POSIX mode on. An assignment to a readonly variable then ends the shell with
    # status 2, as in dash and yash.
    ('bugs', 45): {'status': 2},
}
BASH_RESULTS = {
    # Bash 5.3 rejects a single-quoted operand in arithmetic. Older releases removed the quotes.
    ('dparen', 130): {'stdout': '42\n'},
    ('for-expr', 96): {'stdout': '3\n4\n3\n4\n'},
    ('type-compat', 92): {'stdout': '||\n'},
}
POSIX_RESULTS = {
    # cjsh enables hashall by default, including in POSIX mode.
    ('sh-options', 15): {'stdout': 'hu\n'},
    # POSIX mode fails with status 1 for pwd in a deleted directory, as bash --posix does.
    ('builtin-cd', 194): {'stdout': '/tmp/oil-spec-test/pwd\nstatus=0\nstatus=1\n'},
    # These cases stop at their first line in dash, so the suite has no result for dash.
    # Without that line, dash gives status 127 for "builtin" and status 2 for "read -t" and "read -n".
    ('builtin-kill', 102): {'stdout': '127\n'},
    ('builtin-read', 605): {'stdout': '2\n'},
    ('builtin-read', 794): {'stdout': 'status=2\n'},
    # The commands "builtin write" fail. The suite expects status 1, and POSIX mode has no "builtin".
    ('extglob-files', 293): {'status': 127, 'stdout': ''},
}
EXCEPTIONS = {
    'cjsh': NATIVE_AND_BASH_RESULTS,
    'cjsh_bash': {**NATIVE_AND_BASH_RESULTS, **BASH_RESULTS},
    'cjsh_posix': POSIX_RESULTS,
}


def accepted_results(case, spec, label):
    """Return each stdout, stderr, and status combination that passes `case`."""
    exception = EXCEPTIONS[label].get((spec, case['line']))
    if exception is not None:
        return [{**case['expect'], **exception}]
    variants = case['variants'].get(REFERENCE_SHELL[label], {}).values()
    return [case['expect'], *({**case['expect'], **variant} for variant in variants)]


def matches(expected, status, out, err):
    return (status == expected.get('status', 0) and out == expected.get('stdout', out)
            and err == expected.get('stderr', err))


def parse(path):
    cases, cur = [], None
    with open(path, encoding='utf-8', errors='surrogateescape') as f:
        lines = f.read().split('\n')
    lines = [l + '\n' for l in lines[:-1]] + ([lines[-1]] if lines[-1] else [])
    i = 0
    state = 'outer'  # outer -> code -> meta
    buf = None

    def store(qual, shells, key, value):
        if qual is None:
            cur['expect'][key] = value
            return
        for shell in shells.split('/'):
            # One shell can have more than one annotation, such as OK and OK-2.
            cur['variants'].setdefault(shell, {}).setdefault(qual, {})[key] = value

    while i < len(lines):
        line = lines[i]
        if buf is not None:  # inside multiline STDOUT/STDERR
            if line.startswith('##'):
                store(*target, ''.join(buf))
                buf = None
                if END.match(line):
                    i += 1
                continue
            buf.append(line)
            i += 1
            continue
        if line.startswith('####'):
            cur = {'desc': line[4:].strip(), 'code': [], 'line': i + 1, 'expect': {}, 'variants': {}}
            cases.append(cur)
            state = 'code'
            i += 1
            continue
        m = KV.match(line)
        if m and cur is not None:
            qual, shells, key, val = m.groups()
            state = 'meta'
            if key in ('STDOUT', 'STDERR'):
                buf, target = [], (qual, shells, key.lower())
            elif key in ('stdout', 'stderr'):
                store(qual, shells, key, val + '\n')
            elif key in ('stdout-json', 'stderr-json'):
                store(qual, shells, key[:-5], json.loads(val))
            elif key == 'status':
                store(qual, shells, key, int(val))
            i += 1
            continue
        if cur is not None and state == 'code':
            if not line.lstrip().startswith('#') or line.startswith('#!'):
                cur['code'].append(line)
        i += 1
    for c in cases:
        c['code'] = ''.join(c['code'])
    return cases


def run_case(sh_label, argv, case, idx, spec, tmp_root, home, path_env):
    d = os.path.join(tmp_root, sh_label, '%s-%03d' % (spec, idx))
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    if '_tmp/' in case['code'] and 'mkdir' not in case['code']:
        # The suite runs from its own repository, which has this directory.
        os.mkdir(os.path.join(d, '_tmp'))
    env = {
        'PATH': path_env, 'HOME': home, 'TMP': d, 'SH': argv[0],
        'LC_ALL': os.environ.get('LOCALE', 'en_US.UTF-8'), 'REPO_ROOT': os.environ['OILS_ROOT'],
    }
    code = case['code']
    # These two cases expect an order from the sleeps of concurrent jobs. A loaded runner
    # starts a job late, so each sleep is longer here. The expected output is the same.
    if spec == 'background' and case['line'] == 85:
        # The three jobs end 1 s apart. With sleeps of 0.3, 0.2, and 0.1 s, the job with the
        # sleep of 0.2 s ended last in a coverage run on macOS.
        code = code.replace('sleep 0.0$i', 'sleep $i')
    if spec == 'background' and case['line'] == 261:
        code = code.replace('sleep 0.0', 'sleep 0.')
    if spec == 'builtin-trap' and '/spec/testdata/' in code:
        # The script sends a signal after 0.1 s to a shell that ends after 0.2 s. In a coverage
        # run on macOS the shell ended first. This copy of the script gives the signal 1.5 s.
        name = os.path.basename(code.strip())
        with open(os.path.join(env['REPO_ROOT'], 'spec', 'testdata', name)) as f:
            text = f.read().replace('sleep 0.1', 'sleep 0.5').replace('sleep 0.2', 'sleep 2')
        with open(os.path.join(d, name), 'w') as f:
            f.write(text)
        code = '/bin/sh "$TMP/%s"\n' % name
    accepted = accepted_results(case, spec, sh_label)
    if spec == 'builtin-type-bash' and 'touch /tmp/{mv,tar,grep}\n' in code:
        # Both type cases need three executables. POSIX shells keep the fixture braces literal.
        code = code.replace('/tmp/{mv,tar,grep}', '"$TMP/mv" "$TMP/tar" "$TMP/grep"')
        code = code.replace('PATH=/tmp:$PATH', 'PATH="$TMP:$PATH"')
        accepted = [{**expected, 'stdout': expected['stdout'].replace('/tmp/', d + '/')} for expected in accepted]
    run_argv, stdin_data = argv, code.encode('utf-8', 'surrogateescape')
    if os.environ.get('MODE') == 'file':
        # Some cases list the files of their directory. Keep the script in another one.
        script = d + '.sh'
        open(script, 'wb').write(stdin_data)
        run_argv, stdin_data = argv + [script], b''
    try:
        p = subprocess.run(run_argv, input=stdin_data,
                           cwd=d, env=env, capture_output=True, timeout=5)
        out = PROFILE_RUNTIME_LINE.sub('', p.stdout.decode('utf-8', 'surrogateescape'))
        err = p.stderr.decode('utf-8', 'surrogateescape')
        status = p.returncode
    except subprocess.TimeoutExpired:
        return 'TIMEOUT', None
    ok = any(matches(expected, status, out, err) for expected in accepted)
    # A case can expect that a signal ends the shell, as for "ulimit -f 1".
    if status < 0 and not ok:
        return 'CRASH', {'status': status, 'stdout': out[-300:], 'stderr': err[-300:]}
    return ('PASS' if ok else 'FAIL'), {'status': status, 'stdout': out[-400:], 'stderr': err[-300:]}


def main():
    shells = json.loads(os.environ['SHELLS'])  # {"label": ["argv0", ...]}
    specs = sys.argv[1:]
    tmp_root = os.environ.get('WORK', '/tmp/cjsh-spec/work')
    home = os.path.join(tmp_root, '_home')
    os.makedirs(home, exist_ok=True)
    # SPEC_BIN holds the Oils helper programs (argv.py and others) that the specs call by name.
    spec_bin = os.environ.get('SPEC_BIN') or os.path.join(os.path.dirname(os.path.abspath(__file__)), 'bin')
    path_env = spec_bin + ':/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin'
    results = {}
    jobs = []
    with cf.ThreadPoolExecutor(max_workers=int(os.environ.get('JOBS', '8'))) as ex:
        for spec_path in specs:
            spec = os.path.basename(spec_path).replace('.test.sh', '')
            for idx, case in enumerate(parse(spec_path)):
                for label, argv in shells.items():
                    fut = ex.submit(run_case, label, argv, case, idx, spec, tmp_root, home, path_env)
                    jobs.append((spec, idx, case, label, fut))
        for spec, idx, case, label, fut in jobs:
            verdict, detail = fut.result()
            key = '%s#%d' % (spec, idx)
            r = results.setdefault(key, {'spec': spec, 'desc': case['desc'], 'line': case['line'],
                                         'code': case['code'][:600],
                                         'expect': case['expect'],
                                         'shells': {}})
            r['shells'][label] = {'verdict': verdict, 'detail': detail}
    json.dump(results, open(os.environ['OUT'], 'w'), indent=1)


if __name__ == '__main__':
    main()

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


LOCAL_UNSET_CASES = {
    ('assign', 281),
    ('assign', 373),
    ('assign', 397),
    ('builtin-vars', 378),
}

# The Bash dialect gives the Bash 5.3 result in these cases. The suite records that result
# in the named blocks, and the blocks replace the default expectation.
BASH_VARIANT_CASES = {
    # An array literal in an operand is a syntax error.
    ('array', 394): ('bash_status',),
    ('assign-deferred', 95): ('bash_status', 'bash_stdout'),
    ('assign-deferred', 106): ('bash_status', 'bash_stdout'),
    # A declaration name from an expansion, or after builtin or command, splits its operands.
    # The suite records one result for dash and bash in assign 458.
    ('assign', 458): ('dash_stdout',),
    ('builtin-meta-assign', 88): ('bash_bug_stdout',),
    ('builtin-meta-assign', 118): ('bash_bug_stdout',),
    ('builtin-meta-assign', 159): ('bash_bug_stdout',),
    ('builtin-meta-assign', 207): ('bash_bug_stdout',),
    # ulimit ignores a second operand.
    ('builtin-process', 166): ('bash_bug_stdout',),
    # shopt -p prints xpg_echo.
    ('sh-options', 748): ('bash_stdout',),
    # unset with a temporary binding removes that binding and keeps the local variable.
    ('temp-binding', 40): ('bash_bug_stdout',),
    # The values of an associative array come in the Bash table order.
    ('var-op-bash', 488): ('bash_stdout',),
}

# The Bash dialect gives the Bash 5.3 result in these cases, and the suite has no block for
# that result. Each entry holds the result of Bash 5.3.
BASH_RESULT_CASES = {
    # The suite has the line "BUG bash stdout: x=/home/bob". Bash expands a tilde after = .
    ('tilde', 25): {'stdout': 'x=/home/bob\n'},
    # The suite has the line "N-I bash/zsh status: 1". A quoted operand is an error.
    ('arith', 53): {'status': 1},
    # Bash 5.3 rejects a single-quoted operand in arithmetic. Older releases removed the quotes.
    ('dparen', 130): {'stdout': '42\n'},
    ('for-expr', 96): {'stdout': '3\n4\n3\n4\n'},
    ('type-compat', 92): {'stdout': '||\n'},
}

# POSIX mode ends the shell with status 2 after an assignment to a readonly variable, as dash
# and yash do. The suite records that status in the lines "OK dash/mksh status: 2".
READONLY_ASSIGNMENT_CASES = {
    ('assign', 538),
    ('bugs', 25),
    ('bugs', 32),
    ('bugs', 45),
    ('builtin-vars', 228),
    ('builtin-vars', 265),
}


def parse(path):
    cases, cur, mode = [], None, None
    lines = open(path, encoding='utf-8', errors='surrogateescape').read().split('\n')
    lines = [l + '\n' for l in lines[:-1]] + ([lines[-1]] if lines[-1] else [])
    i = 0
    state = 'outer'  # outer -> code -> meta
    buf = None
    while i < len(lines):
        line = lines[i]
        if buf is not None:  # inside multiline STDOUT/STDERR
            if line.startswith('##'):
                if cur is not None and buf_key is not None:
                    cur[buf_key] = ''.join(buf)
                buf = None
                if END.match(line):
                    i += 1
                continue
            buf.append(line)
            i += 1
            continue
        if line.startswith('####'):
            cur = {'desc': line[4:].strip(), 'code': [], 'line': i + 1}
            cases.append(cur)
            state = 'code'
            i += 1
            continue
        m = KV.match(line)
        if m and cur is not None:
            qual, shells, key, val = m.groups()
            state = 'meta'
            if key in ('STDOUT', 'STDERR'):
                buf, buf_key = [], key.lower() if qual is None else None
                if key == 'STDOUT' and qual == 'OK':
                    for shell in ('dash', 'bash'):
                        if shell in shells.split('/'):
                            buf_key = shell + '_stdout'
                            break
                elif key == 'STDOUT' and qual == 'BUG' and 'bash' in shells.split('/'):
                    buf_key = 'bash_bug_stdout'
            elif qual == 'OK':
                shell_list = shells.split('/')
                if 'dash' in shell_list:
                    if key == 'stdout-json':
                        cur['dash_stdout'] = json.loads(val)
                    elif key == 'status':
                        cur['dash_status'] = int(val)
                if 'bash' in shell_list:
                    if key == 'stdout-json':
                        cur['bash_stdout'] = json.loads(val)
                    elif key == 'status':
                        cur['bash_status'] = int(val)
            elif qual == 'BUG' and 'bash' in shells.split('/') and key == 'stdout':
                cur['bash_bug_stdout'] = val + '\n'
            elif qual is None:
                if key in ('stdout', 'stderr'):
                    cur[key] = val + '\n'
                elif key in ('stdout-json', 'stderr-json'):
                    cur[key[:-5]] = json.loads(val)
                elif key == 'status':
                    cur['status'] = int(val)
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
    expected_stdout = case.get('stdout')
    expected_status = case.get('status', 0)
    if sh_label in ('cjsh', 'cjsh_bash'):
        if (spec, case['line']) in LOCAL_UNSET_CASES:
            expected_stdout = case['dash_stdout']
        elif (spec, case['line']) == ('builtin-vars', 56):
            expected_stdout = case['bash_stdout']
        elif (spec, case['line']) == ('arith', 333):
            # A number with a fraction is an arithmetic error with status 1, as in Bash.
            expected_status = case['bash_status']
        elif (spec, case['line']) == ('bugs', 45):
            # The case turns POSIX mode on. See READONLY_ASSIGNMENT_CASES.
            expected_status = case['dash_status']
        elif (spec, case['line']) == ('brace-expansion', 91):
            # Native and Bash modes expand inner braces inside an unmatched outer {, as Bash 5.3 does.
            expected_stdout = case['bash_bug_stdout']
    if sh_label == 'cjsh_bash':
        for field in BASH_VARIANT_CASES.get((spec, case['line']), ()):
            if field.endswith('_status'):
                expected_status = case[field]
            else:
                expected_stdout = case[field]
        result = BASH_RESULT_CASES.get((spec, case['line']), {})
        expected_stdout = result.get('stdout', expected_stdout)
        expected_status = result.get('status', expected_status)
        if spec == 'empty-bodies' and case['line'] in (3, 17):
            expected_stdout = case['bash_stdout']
            expected_status = case['bash_status']
        elif spec == 'builtin-printf' and case['line'] in (792, 805):
            # The dialect prints %q in the Bash backslash format.
            expected_stdout = case['bash_stdout']
        elif (spec, case['line']) in (('assign', 147), ('builtin-meta', 60), ('redirect-multi', 230)):
            # builtin-meta: Bash 5.3 returns 0 when command -v finds one of its names.
            # redirect-multi: Bash 5.3 expands a glob in the operand of >&.
            expected_stdout = case['bash_bug_stdout']
    elif sh_label == 'cjsh_posix':
        if spec == 'empty-bodies' and case['line'] in (3, 17):
            expected_stdout = case['dash_stdout']
            expected_status = case['dash_status']
        elif (spec, case['line']) == ('alias', 112):
            expected_stdout = case['dash_stdout']
        elif spec == 'func-parsing' and case['line'] in (76, 82):
            expected_status = case['dash_status']
        elif spec == 'builtin-eval-source' and case['line'] in (210, 224):
            # A syntax error in eval or dot ends a POSIX shell, as in dash and bash --posix.
            expected_stdout = case['dash_stdout']
            expected_status = case['dash_status']
        elif (spec, case['line']) == ('sh-options', 15):
            # cjsh enables hashall by default, including in POSIX mode.
            expected_stdout = 'h' + expected_stdout
        elif (spec, case['line']) == ('arith', 53):
            # The suite has the line "N-I dash status: 2". A quoted operand is an error.
            expected_status = 2
        elif (spec, case['line']) in READONLY_ASSIGNMENT_CASES:
            expected_status = case['dash_status']
        elif (spec, case['line']) == ('builtin-cd', 194):
            # POSIX mode fails with status 1 for pwd in a deleted directory, as bash --posix does.
            expected_stdout = '/tmp/oil-spec-test/pwd\nstatus=0\nstatus=1\n'
    if spec == 'builtin-type-bash' and 'touch /tmp/{mv,tar,grep}\n' in code:
        # Both type cases need three executables. POSIX shells keep the fixture braces literal.
        code = code.replace('/tmp/{mv,tar,grep}', '"$TMP/mv" "$TMP/tar" "$TMP/grep"')
        code = code.replace('PATH=/tmp:$PATH', 'PATH="$TMP:$PATH"')
        expected_stdout = expected_stdout.replace('/tmp/', d + '/')
    run_argv, stdin_data = argv, code.encode('utf-8', 'surrogateescape')
    if os.environ.get('MODE') == 'file':
        script = os.path.join(d, '_case.sh')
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
    ok = True
    if expected_stdout is not None and out != expected_stdout:
        ok = False
    if 'stderr' in case and err != case['stderr']:
        ok = False
    if status != expected_status:
        ok = False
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
                                         'expect': {k: case[k] for k in ('stdout', 'stderr', 'status') if k in case},
                                         'shells': {}})
            r['shells'][label] = {'verdict': verdict, 'detail': detail}
    json.dump(results, open(os.environ['OUT'], 'w'), indent=1)


if __name__ == '__main__':
    main()

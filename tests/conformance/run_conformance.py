#!/usr/bin/env python3

# run_conformance.py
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

"""Run one conformance suite on cjsh, then compare the result with its pass list.

Usage:
  run_conformance.py oils|yash --cjsh PATH --dialect native|posix|bash --suite-dir DIR
                     --work DIR --locale LOCALE [--update]

The command exits with status 1 when a case on the pass list fails (a regression).
With --update, it also adds the new passes to the pass list in baseline/.
Set CJSH_CONFORMANCE_REPORT_ONLY=1 to report platform results without a pass list.
"""
import argparse
import glob
import json
import os
from pathlib import Path
import runpy
import shutil
import signal
import stat
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def read_pins():
    pins = {}
    for line in open(os.path.join(HERE, 'PINS')):
        if line.strip() and not line.startswith('#'):
            name, commit = line.split()
            pins[name] = commit
    return pins


def check_pin(name, suite_dir):
    want = read_pins()[name]
    p = subprocess.run(['git', '-C', suite_dir, 'rev-parse', 'HEAD'], capture_output=True, text=True)
    have = p.stdout.strip()
    if p.returncode != 0 or have != want:
        sys.exit('The %s checkout %s is at %s. The pinned commit is %s (see tests/conformance/PINS). '
                 'Run "git -C %s checkout %s".' % (name, suite_dir, have or 'an unknown commit', want, suite_dir, want))


def prepare_oils_bin(oils_dir, work):
    """Copy the Oils helper programs and change python2 to python3. Use our own argv.py."""
    out = os.path.join(work, 'spec-bin')
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)
    src = os.path.join(oils_dir, 'spec', 'bin')
    for name in os.listdir(src):
        data = open(os.path.join(src, name), 'rb').read().replace(b'python2', b'python3')
        path = os.path.join(out, name)
        open(path, 'wb').write(data)
        os.chmod(path, stat.S_IRWXU)
    # The Oils argv.py prints Python 2 style byte strings. Ours does the same under Python 3.
    shutil.copy(os.path.join(HERE, 'oils-spec', 'argv.py'), os.path.join(out, 'argv.py'))
    os.chmod(os.path.join(out, 'argv.py'), stat.S_IRWXU)
    # Many specs call tac, which a clean macOS does not have. Give every machine the same one.
    tac = os.path.join(out, 'tac')
    with open(tac, 'w') as f:
        f.write('#!/bin/sh\nexec awk \'{ line[NR] = $0 } END { for (i = NR; i > 0; i--) print line[i] }\' "$@"\n')
    os.chmod(tac, stat.S_IRWXU)
    return out


def find_harness(yash_dir, harness):
    """The yash tests need a yash binary to run their driver script. Another shell gives other results."""
    path = harness or (os.path.join(yash_dir, 'yash') if os.access(os.path.join(yash_dir, 'yash'), os.X_OK) else shutil.which('yash'))
    if not path:
        sys.exit('No yash binary found. Pass --harness, or build the pinned checkout: '
                 'cd %s && ./configure --disable-nls && make yash' % yash_dir)
    return os.path.abspath(path)


def run_ratchet(args, update, baseline, report_only=False):
    cmd = [sys.executable, '-I', os.path.join(HERE, 'ratchet.py'), *args,
           '--report-only' if report_only else baseline]
    if update:
        cmd += ['--write-new', baseline]
    # The selected interpreter runs the repository ratchet script.
    return subprocess.run(cmd).returncode  # nosemgrep: dangerous-subprocess-use-tainted-env-args


def rerun_oils_regressions(run_spec, env, specs, out_json, label, baseline):
    """Run the spec files of failed pass-list cases again, one job at a time.

    Some cases depend on timing, such as jobs that sleep 10, 20, and 30 ms and
    must finish in order. A loaded machine can fail them. A case that passes on
    the serial rerun counts as a pass and prints as FLAKY. A real regression
    fails both runs.
    """
    results = json.load(open(out_json))
    base = {line for line in open(baseline).read().split('\n') if line}
    failed = {key: case for key, case in results.items()
              if case['shells'][label]['verdict'] != 'PASS'
              and '%s#%d\t%s' % (case['spec'], case['line'], case['desc']) in base}
    if not failed:
        return
    names = {case['spec'] for case in failed.values()}
    rerun_specs = [path for path in specs if os.path.basename(path)[:-len('.test.sh')] in names]
    rerun_json = out_json[:-len('.json')] + '-rerun.json'
    rerun_env = dict(env, JOBS='1', OUT=rerun_json, WORK=env['WORK'] + '-rerun')
    # The retry uses a subset of the same manifest.
    # nosemgrep: dangerous-subprocess-use-tainted-env-args
    if subprocess.run(run_spec + rerun_specs, env=rerun_env).returncode != 0:
        return
    rerun = json.load(open(rerun_json))
    for key, case in failed.items():
        again = rerun.get(key)
        if again and again['line'] == case['line'] and again['shells'][label]['verdict'] == 'PASS':
            print('FLAKY\t%s#%d\t%s' % (case['spec'], case['line'], case['desc']), flush=True)
            results[key] = again
    json.dump(results, open(out_json, 'w'))


def kill_marked_processes(marker):
    """Kill the processes whose environment holds `marker` and return their count.

    A yash case that hangs keeps its shells after the harness timeout ends the
    harness. They hold the terminal and load the machine for later runs.
    """
    pids = []
    if sys.platform == 'darwin':
        out = subprocess.run(['ps', '-AE', '-ww', '-o', 'pid=,command='], capture_output=True,
                             text=True).stdout
        pids = [int(line.split(None, 1)[0]) for line in out.splitlines() if marker in line]
    elif os.path.isdir('/proc'):
        for entry in os.listdir('/proc'):
            try:
                if entry.isdigit() and marker.encode() in open('/proc/%s/environ' % entry, 'rb').read():
                    pids.append(int(entry))
            except OSError:
                pass
    killed = 0
    for pid in pids:
        try:
            os.kill(pid, signal.SIGKILL)
            killed += 1
        except OSError:
            pass
    return killed


def rerun_yash_regressions(env, label, wrapper, baseline):
    """Retry each Yash test file with pass list failures once in isolation."""
    required = {}
    for case in Path(baseline).read_text().splitlines():
        required.setdefault(case.partition(':')[0], set()).add(case)
    yash_results = runpy.run_path(os.path.join(HERE, 'ratchet.py'))['yash_results']
    work = Path(env['WORK'])
    retry_dir = work / 'retry'
    for report in sorted((work / label).glob('*-p.trs')):
        test = report.with_suffix('.tst').name
        before, passed, failed, skipped, _ = yash_results([report])
        expected = required.get(test, set())
        missing = expected - before
        if not missing:
            continue
        if not retry_dir.exists():
            shutil.copytree(work / 'base', retry_dir)
        cmd = [os.path.join(HERE, 'yash-posix', 'one.sh'), wrapper, test]
        # Use only test filenames from the pinned suite's results.
        # nosemgrep: dangerous-subprocess-use-tainted-env-args
        result = subprocess.run(cmd, cwd=retry_dir, env=env)
        kill_marked_processes('CJSH_YASH_RUN_ID=' + env['CJSH_YASH_RUN_ID'])
        retried = retry_dir / report.name
        if result.returncode != 0 or not retried.is_file():
            continue
        after, retry_passed, retry_failed, retry_skipped, interrupted = yash_results([retried])
        if (interrupted or expected - after or
                passed + failed + skipped != retry_passed + retry_failed + retry_skipped):
            continue
        shutil.copyfile(retried, report)
        for case in sorted(missing):
            print('FLAKY\t' + case, flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('suite', choices=['oils', 'yash'])
    ap.add_argument('--cjsh', required=True)
    ap.add_argument('--dialect', choices=['native', 'posix', 'bash'], required=True)
    ap.add_argument('--suite-dir', required=True)
    ap.add_argument('--work', required=True)
    ap.add_argument('--locale', default='en_US.UTF-8')
    ap.add_argument('--harness', default='', help='yash binary that runs the yash tests (default: yash in the checkout or in PATH)')
    ap.add_argument('--update', action='store_true')
    ap.add_argument('--report-only', action='store_true',
                    default=os.environ.get('CJSH_CONFORMANCE_REPORT_ONLY') == '1')
    a = ap.parse_args()
    if a.suite == 'yash' and a.dialect == 'bash':
        ap.error('Only Oils supports --dialect bash.')
    if a.report_only and a.update:
        ap.error('--report-only cannot be combined with --update')

    check_pin(a.suite, a.suite_dir)
    label = 'cjsh' if a.dialect == 'native' else 'cjsh_' + a.dialect
    extra = {'native': [], 'posix': ['--posix'], 'bash': ['--dialect', 'bash']}[a.dialect]
    shutil.rmtree(a.work, ignore_errors=True)
    os.makedirs(a.work)
    # On macOS a new file takes the group of its directory, and /tmp belongs to
    # wheel. Use the effective group so that test -G sees the shell's group.
    os.chown(a.work, -1, os.getegid())

    if a.suite == 'oils':
        baseline = os.path.join(HERE, 'baseline', 'oils-spec-%s-pass.txt' % label)
        specs = [os.path.join(a.suite_dir, 'spec', l.strip()) for l in open(os.path.join(HERE, 'oils-spec', 'specs.txt')) if l.strip()]
        out_json = os.path.join(a.work, 'oils.json')
        env = dict(os.environ, SHELLS=json.dumps({label: [a.cjsh] + extra}), MODE='file',
                   JOBS=os.environ.get('JOBS', '4'), OILS_ROOT=a.suite_dir, WORK=os.path.join(a.work, 'cases'),
                   OUT=out_json, LOCALE=a.locale, SPEC_BIN=prepare_oils_bin(a.suite_dir, a.work))
        run_spec = [sys.executable, '-I', os.path.join(HERE, 'oils-spec', 'run_spec.py')]
        # The checked-in manifest supplies each spec name to the Python driver.
        # nosemgrep: dangerous-subprocess-use-tainted-env-args
        rc = subprocess.run(run_spec + specs, env=env).returncode
        if rc != 0:
            sys.exit('run_spec.py failed with status %d' % rc)
        if not a.report_only:
            rerun_oils_regressions(run_spec, env, specs, out_json, label, baseline)
        sys.exit(run_ratchet(['oils', out_json, label], a.update, baseline, a.report_only))

    baseline = os.path.join(HERE, 'baseline', 'yash-posix-%s-pass.txt' % label)
    wrapper = os.path.join(a.work, 'cjsh-' + a.dialect)
    run_id = '%d-%s' % (os.getpid(), label)
    env = dict(os.environ, WORK=a.work, YASH_SRC=a.suite_dir, HARNESS_SH=find_harness(a.suite_dir, a.harness),
               CJSH_YASH_RUN_ID=run_id)
    # The wrapper generator quotes each argument before writing shell source.
    # nosemgrep: dangerous-subprocess-use-tainted-env-args
    subprocess.run([os.path.join(HERE, 'yash-posix', 'make_cjsh_wrapper.sh'), a.cjsh, wrapper] + extra, env=env, check=True)
    # The repository driver receives the wrapper path as one argument.
    # nosemgrep: dangerous-subprocess-use-tainted-env-args
    rc = subprocess.run([os.path.join(HERE, 'yash-posix', 'run_all.sh'), label, wrapper], env=env).returncode
    leftover = kill_marked_processes('CJSH_YASH_RUN_ID=' + run_id)
    if leftover:
        print('killed %d processes that hung yash cases left behind' % leftover)
    if rc != 0:
        sys.exit('run_all.sh failed with status %d' % rc)
    if a.report_only:
        results_dir = os.path.join(a.work, label)
        tests = {os.path.basename(path)[:-4] for path in glob.glob(os.path.join(results_dir, '*-p.tst'))}
        results = {os.path.basename(path)[:-4] for path in glob.glob(os.path.join(results_dir, '*-p.trs'))}
        if not tests or tests != results:
            sys.exit('run_all.sh did not produce every yash result file')
    else:
        rerun_yash_regressions(env, label, wrapper, baseline)
    sys.exit(run_ratchet(['yash', os.path.join(a.work, label)], a.update, baseline, a.report_only))


if __name__ == '__main__':
    main()

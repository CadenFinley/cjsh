#!/usr/bin/env python3
"""Run the pinned yash install and configure scripts in POSIX mode."""

from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from run_conformance import check_pin


class YashScripts(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix='cjsh-real-corpus-')
        self.addCleanup(directory.cleanup)
        self.work = Path(directory.name)

    def check_script(self, name, *args, status=0, stderr=''):
        result = subprocess.run(
            [CJSH, '--posix', YASH / name, *args], cwd=self.work,
            env={'HOME': str(self.work), 'PATH': '/usr/bin:/bin', 'LC_ALL': 'C'},
            capture_output=True, text=True, timeout=5,
        )
        self.assertEqual((result.returncode, result.stdout, result.stderr), (status, '', stderr))

    def test_install_copies_file(self):
        contents = b'portable install helper\n'
        (self.work / 'source').write_bytes(contents)
        self.check_script('install-sh', '-c', 'source', 'installed')
        self.assertEqual((self.work / 'installed').read_bytes(), contents)

    def test_install_creates_directories(self):
        self.check_script('install-sh', '-d', 'created/nested')
        self.assertTrue((self.work / 'created/nested').is_dir())

    def test_configure_rejects_unknown_option(self):
        option = '--cjsh-corpus-invalid-option'
        self.check_script('configure', option, status=1,
                          stderr=f'{YASH / "configure"}: {option}: unknown argument\n')
        self.assertEqual(list(self.work.iterdir()), [])


if __name__ == '__main__':
    CJSH, YASH = (Path(arg).resolve() for arg in sys.argv[1:])
    check_pin('yash', YASH)
    unittest.main(argv=sys.argv[:1], verbosity=2)

#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."

cmake --preset release
cmake --build --preset release --parallel
python3 -m unittest discover -s tests/tooling -p 'test_*.py' -v
python3 tests/lint.py --jobs 4
ctest --preset release --parallel 4 --output-on-failure

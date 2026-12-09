#!/usr/bin/env sh
# test_advanced_test_operators.sh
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


if [ -n "$CJSH" ]; then 
    CJSH_PATH="$CJSH"
else 
    CJSH_PATH="$(cd "$(dirname "$0")/../../build" && pwd)/cjsh"
fi

echo "Test: Advanced test operators (POSIX compliance gaps)..."

TESTS_PASSED=0
TESTS_FAILED=0

pass_test() {
    echo "PASS: $1"
    TESTS_PASSED=$((TESTS_PASSED + 1))
}

fail_test() {
    echo "FAIL: $1"
    TESTS_FAILED=$((TESTS_FAILED + 1))
}

TEST_DIR="/tmp/cjsh_test_$$"
mkdir -p "$TEST_DIR"
cd "$TEST_DIR" || exit 1

touch regular_file
mkdir test_dir
ln -s regular_file symlink_file 2>/dev/null
mkfifo named_pipe 2>/dev/null

echo "Test -L operator for symbolic links"
if [ -L symlink_file ]; then
    "$CJSH_PATH" -c "test -L $TEST_DIR/symlink_file" 2>/dev/null
    if [ $? -eq 0 ]; then
        pass_test "test -L (symbolic link detection)"
    else
        fail_test "test -L (symbolic link detection) - not implemented"
    fi
else
    fail_test "test -L (symbolic link) - system doesn't support symlinks"
fi

echo "Test -p operator for named pipes"
if [ -p named_pipe ]; then
    "$CJSH_PATH" -c "test -p $TEST_DIR/named_pipe" 2>/dev/null
    if [ $? -eq 0 ]; then
        pass_test "test -p (named pipe detection)"
    else
        fail_test "test -p (named pipe detection) - not implemented"
    fi
else
    fail_test "test -p (named pipe) - system doesn't support named pipes"
fi

echo "Test -b operator for block devices"
BLOCK_DEV=""

BLOCK_DEVICE_CANDIDATES="/dev/disk0 /dev/disk1 /dev/sda /dev/sdb /dev/vda /dev/vdb /dev/xvda /dev/nvme0n1 /dev/mmcblk0"
for candidate in $BLOCK_DEVICE_CANDIDATES; do
    if [ -b "$candidate" ]; then
        BLOCK_DEV="$candidate"
        break
    fi
done

if [ -z "$BLOCK_DEV" ] && command -v lsblk >/dev/null 2>&1; then
    BLOCK_DEV="$(lsblk -ndo PATH,TYPE 2>/dev/null | awk '$2 == "disk" {print $1; exit}')"
fi

if [ ! -b "$BLOCK_DEV" ]; then
    # lsblk can list host devices without corresponding nodes in a container.
    BLOCK_DEV=""
    for candidate in /dev/*; do
        if [ -b "$candidate" ]; then
            BLOCK_DEV="$candidate"
            break
        fi
    done
fi

if [ -n "$BLOCK_DEV" ]; then
    "$CJSH_PATH" -c "test -b $BLOCK_DEV" 2>/dev/null
    if [ $? -eq 0 ]; then
        pass_test "test -b (block device detection)"
    else
        fail_test "test -b (block device detection) - not implemented"
    fi
else
    fail_test "test -b (block device) - no block device found"
fi

echo "Test -c operator for character devices"
if [ -c /dev/null ]; then
    "$CJSH_PATH" -c "test -c /dev/null" 2>/dev/null
    if [ $? -eq 0 ]; then
        pass_test "test -c (character device detection)"
    else
        fail_test "test -c (character device detection) - not implemented"
    fi
else
    fail_test "test -c (character device) - /dev/null not found"
fi

echo "Test -u operator for setuid bit"
SETUID_FILE=""
for file in /bin/su /usr/bin/su /bin/sudo /usr/bin/sudo; do
    if [ -u "$file" ] 2>/dev/null; then
        SETUID_FILE="$file"
        break
    fi
done

if [ -z "$SETUID_FILE" ]; then
    SETUID_FILE="$TEST_DIR/setuid_file"
    touch "$SETUID_FILE"
    chmod u+s "$SETUID_FILE" 2>/dev/null || true
    if [ ! -u "$SETUID_FILE" ]; then
        SETUID_FILE=""
    fi
fi

if [ -n "$SETUID_FILE" ]; then
    "$CJSH_PATH" -c "test -u $SETUID_FILE" 2>/dev/null
    if [ $? -eq 0 ]; then
        pass_test "test -u (setuid bit detection)"
    else
        fail_test "test -u (setuid bit detection) - not implemented"
    fi
else
    fail_test "test -u (setuid bit) - no setuid file found"
fi

echo "Test -k operator for sticky bit"
mkdir sticky_dir 2>/dev/null
chmod +t sticky_dir 2>/dev/null

if [ -k sticky_dir ]; then
    "$CJSH_PATH" -c "test -k $TEST_DIR/sticky_dir" 2>/dev/null
    if [ $? -eq 0 ]; then
        pass_test "test -k (sticky bit detection)"
    else
        fail_test "test -k (sticky bit detection) - not implemented"
    fi
else
    fail_test "test -k (sticky bit) - cannot set sticky bit on test directory"
fi

echo "Test -nt operator for file comparison"
touch older_file
sleep 1
touch newer_file

if [ newer_file -nt older_file ]; then
    "$CJSH_PATH" -c "test $TEST_DIR/newer_file -nt $TEST_DIR/older_file" 2>/dev/null
    if [ $? -eq 0 ]; then
        pass_test "test -nt (newer than comparison)"
    else
        fail_test "test -nt (newer than comparison) - not implemented"
    fi
else
    fail_test "test -nt - file timestamp comparison not working in reference shell"
fi

echo "Test -ot operator for file comparison"
if [ older_file -ot newer_file ]; then
    "$CJSH_PATH" -c "test $TEST_DIR/older_file -ot $TEST_DIR/newer_file" 2>/dev/null
    if [ $? -eq 0 ]; then
        pass_test "test -ot (older than comparison)"
    else
        fail_test "test -ot (older than comparison) - not implemented"
    fi
else
    fail_test "test -ot - file timestamp comparison not working in reference shell"
fi

if ln -s missing_target dangling_link &&
    "$CJSH_PATH" -c 'test regular_file -nt dangling_link &&
                     [ dangling_link -ot regular_file ] &&
                     [[ regular_file -nt dangling_link && dangling_link -ot regular_file ]]'; then
    pass_test "File timestamp comparisons follow symbolic links"
else
    fail_test "File timestamp comparisons follow symbolic links"
fi

echo "Test -ef operator for file equality"
ln regular_file hardlink_file 2>/dev/null

if [ -f hardlink_file ] && [ regular_file -ef hardlink_file ]; then
    "$CJSH_PATH" -c "test $TEST_DIR/regular_file -ef $TEST_DIR/hardlink_file" 2>/dev/null
    if [ $? -eq 0 ]; then
        pass_test "test -ef (same file comparison)"
    else
        fail_test "test -ef (same file comparison) - not implemented"
    fi
else
    fail_test "test -ef - hard links not supported or reference shell doesn't support -ef"
fi

cd /
rm -rf "$TEST_DIR"

echo ""
echo "================================"
echo "Advanced Test Operators Summary:"
echo "  PASSED: $TESTS_PASSED"
echo "  FAILED: $TESTS_FAILED"
echo "================================"

if [ $TESTS_FAILED -gt 0 ]; then
    exit 1
fi

exit 0

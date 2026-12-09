# vampire_numbers.sh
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

limit=125460

if [[ -z $limit || $limit == *[^0123456789]* ]]; then
    printf 'Set limit to a non-negative integer.\n' >&2
    exit 2
fi

# Remove leading zeros so CJsh uses decimal arithmetic.
limit=${limit#"${limit%%[^0]*}"}
limit=${limit:-0}
if [[ ${#limit} -gt 19 || ( ${#limit} -eq 19 && $limit > 9223372036854775807 ) ]]; then
    printf 'Set limit to 9223372036854775807 or less.\n' >&2
    exit 2
fi

same_digits() {
    local product=$1 fangs=$2 digit product_rest fangs_rest
    for digit in 0 1 2 3 4 5 6 7 8 9; do
        product_rest=${product//$digit/}
        fangs_rest=${fangs//$digit/}
        if [[ ${#product_rest} != "${#fangs_rest}" ]]; then
            return 1
        fi
    done
    return 0
}

declare -A matches=()
# Divide the limit first to avoid overflow when checking the next digit width.
for ((fang_min = 1; fang_min <= limit / 10 / fang_min; fang_min *= 10)); do
    fang_max=$((10 * fang_min - 1))
    product_min=$((10 * fang_min * fang_min))
    matches=()

    for ((first = fang_min; first <= fang_max && first * first <= limit; first++)); do
        second_min=$(((product_min + first - 1) / first))
        second_max=$((limit / first))
        if ((second_min < first)); then
            second_min=$first
        fi
        if ((second_max > fang_max)); then
            second_max=$fang_max
        fi

        for ((second = second_min; second <= second_max; second++)); do
            product=$((first * second))
            # Equal digit sums give equal remainders modulo 9.
            if (( (product - first - second) % 9 || (first % 10 == 0 && second % 10 == 0) )); then
                continue
            fi
            if same_digits "$product" "$first$second"; then
                matches[$product]="${matches[$product]} = $first * $second"
            fi
        done
    done

    if [ -n "${ZSH_VERSION-}" ]; then
        products=("${(k)matches[@]}")
    else
        products=("${!matches[@]}")
    fi
    for product in "${products[@]}"; do
        printf '%s%s\n' "$product" "${matches[$product]}"
    done
done

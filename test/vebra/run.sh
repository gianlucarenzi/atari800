#!/bin/sh
# Checks the blitter of the VEBRA emulation (src/vebra_blit.c) against the C model of the
# bitstream blit-0.1 (VERA_ATARI_PBI, next to this repository).
#   test/vebra/run.sh [SEEDS [CASES]]      defaults: 8 seeds of 2000 cases
set -e
here=$(cd "$(dirname "$0")" && pwd)
model=${BLIT_MODEL:-$here/../../../VERA_ATARI_PBI/fpga-vera/blit-0.1/test/blit_model.c}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
seeds=${1:-8}
cases=${2:-2000}

cc -std=c99 -O2 -Wall -Wextra -o "$tmp/check" "$here/vebra_blit_check.c" "$here/../../src/vebra_blit.c"
cc -O2 -o "$tmp/blit_model" "$model"

"$tmp/check" -d
seed=1
while [ "$seed" -le "$seeds" ]; do
    "$tmp/blit_model" "$seed" "$cases" > "$tmp/cases.txt" 2>/dev/null
    "$tmp/check" "$tmp/cases.txt"
    seed=$((seed + 1))
done

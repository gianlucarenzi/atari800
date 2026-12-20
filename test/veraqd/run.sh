#!/bin/sh
# Checks the engine of the VERAQD emulation (src/veraqd.c: the QDE processor with the firmware of the
# bitstream, and its blitter) against the C reference of QuickDraw of the qd-0.1 bitstream
# (VERA_ATARI_PBI, next to this repository).  The scenes are the ones the HDL testbench of the whole
# chip plays: random commands of every group, the VRAM and the answers must equal the reference.
# It also checks that the firmware built into src/veraqd_fw.h is the firmware of the board repository.
#   test/veraqd/run.sh [SEEDS [SCENES [COMMANDS [GROUPS]]]]      defaults: 6 seeds of 3 scenes of 40 commands, all groups (511)
#   QD_PIC=1|2           also records every scene into the VRAM and plays it from there (2: with limits that the list may not fit)
#   VERAQD_BOARD=dir     the fpga-vera/qd-0.1 of VERA_ATARI_PBI (default: ../VERA_ATARI_PBI/fpga-vera/qd-0.1)
set -e
here=$(cd "$(dirname "$0")" && pwd)
board=${VERAQD_BOARD:-$here/../../../VERA_ATARI_PBI/fpga-vera/qd-0.1}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
seeds=${1:-6}
scenes=${2:-3}
cmds=${3:-40}
groups=${4:-511}

python3 -I "$board/tools/qdasm.py" "$board/fw/qd.s" -o "$tmp/qd.hex" > /dev/null
python3 -I "$board/tools/fw2c.py" "$tmp/qd.hex" "$tmp/veraqd_fw.h" > /dev/null
if ! cmp -s "$tmp/veraqd_fw.h" "$here/../../src/veraqd_fw.h"; then
    echo "FAIL veraqd: src/veraqd_fw.h is not the firmware of $board:"
    echo "     python3 -I $board/tools/fw2c.py <hex of qdasm.py> src/veraqd_fw.h"
    exit 1
fi
echo "PASS veraqd: the built-in firmware is the one of the board repository"

cc -std=c99 -O2 -Wall -Wextra -o "$tmp/check" "$here/veraqd_check.c" "$here/../../src/veraqd.c" "$here/../../src/vebra_blit.c"
cc -O2 -Wno-unused-function -o "$tmp/qd_test" "$board/test/qd_test.c"

seed=1
while [ "$seed" -le "$seeds" ]; do
    mkdir -p "$tmp/s$seed"
    QD_RTL="$tmp/s$seed" "$tmp/qd_test" "$tmp/qd.hex" "$seed" "$scenes" "$cmds" "$groups" > /dev/null
    n=$(ls "$tmp/s$seed"/*.len | wc -l)    # QD_PIC=1|2: every scene is recorded and run again from the VRAM, so there are two (one when the list did not fit)
    "$tmp/check" "$tmp/qd.hex" "$tmp/s$seed" "$n" | tail -1
    seed=$((seed + 1))
done

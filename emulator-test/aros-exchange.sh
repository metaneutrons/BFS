#!/usr/bin/env bash
# Exchange images between native AROS x86_64 in QEMU, the Linux FUSE driver and
# the m68k handler in FS-UAE. Needs `make aros amiga amiga-test build/host/bfs`.
#
#   AROS_ISO=ISO [BFS_READER_HANDLER=HANDLER] aros-exchange.sh NORMAL INTERRUPTED OUTPUT
#
# NORMAL and INTERRUPTED are the images of tests/fuse/test_fuse_mount.py. AROS
# changes the first and recovers the second. The m68k reader then reads the
# image AROS changed, and AROS one that the current m68k handler changed.
# BFS_READER_HANDLER selects the reader, for example the handler of v0.2.0, the
# first release of format v3. OUTPUT/aros-changed.bfs is left for the way back
# to Linux: tests/fuse/test_fuse_mount.py --amiga-image.
set -euo pipefail

if [[ $# -ne 3 || -z "${AROS_ISO:-}" ]]; then
    printf 'Usage: AROS_ISO=ISO %s NORMAL_IMAGE INTERRUPTED_IMAGE OUTPUT_DIRECTORY\n' "$0" >&2
    exit 2
fi
normal=$1 interrupted=$2 output=$3
script_dir=$(cd "$(dirname "$0")" && pwd)
build=$(cd "$script_dir/.." && pwd)/build
reader=${BFS_READER_HANDLER:-$build/amiga/bfshandler}
mkdir -p "$output"

# run_guest aros|m68k TEST IMAGE RESULT [HANDLER]: run TEST on a copy of IMAGE.
run_guest() {
    local system=$1 test=$2 image=$3 result=$4 handler=${5:-} log=$4.log run disk
    if [[ $system == aros ]]; then
        python3 "$script_dir/aros-ci-test.py" --iso "$AROS_ISO" --timeout 300 \
            --handler "$build/aros/pc-x86_64/bfshandler" --bfs "$build/host/bfs" \
            --test-binary "$build/aros/pc-x86_64/bfs-test" \
            --image "$image" --filter "$test" >"$log" 2>&1 || { cat "$log" >&2; return 1; }
        disk=bfs.img
    else
        BFS_HANDLER=${handler:-$build/amiga/bfshandler} BFS_TEST_HDF=$image \
            BFS_TEST_FILTER=$test BFS_TEST_TIMEOUT=300 \
            bash "$script_dir/ci-test.sh" >"$log" 2>&1 || { cat "$log" >&2; return 1; }
        disk=test.hdf
    fi
    run=$(sed -n 's/^.*evidence directory: //p' "$log")
    cp "$run/$disk" "$result"
}

# compare CASE BEFORE AFTER: compare both images through the oracle.
compare() {
    python3 "$script_dir/linux-exchange.py" --case "$1" --before "$2" --after "$3"
}

run_guest aros linuxread_56 "$normal" "$output/aros-changed.bfs"
compare read "$normal" "$output/aros-changed.bfs"
run_guest aros linuxreap_57 "$interrupted" "$output/aros-recovered.bfs"
compare reap "$interrupted" "$output/aros-recovered.bfs"
run_guest m68k exchanged_58 "$output/aros-changed.bfs" "$output/m68k-read.bfs" "$reader"
compare same "$output/aros-changed.bfs" "$output/m68k-read.bfs"
run_guest m68k linuxread_56 "$normal" "$output/m68k-changed.bfs"
compare read "$normal" "$output/m68k-changed.bfs"
run_guest aros exchanged_58 "$output/m68k-changed.bfs" "$output/aros-read.bfs"
compare same "$output/m68k-changed.bfs" "$output/aros-read.bfs"
printf 'AROS image exchange passed.\n'

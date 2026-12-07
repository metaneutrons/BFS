#!/usr/bin/env bash
# Statistical PC profile of the BFS handler (and PFS3 for comparison) in FS-UAE.
# Usage: pc-profile.sh RUN_DIR HANDLER PROFILER WORKLOAD [...]
# The RDB loader takes no symbol hunks, so HANDLER is the stripped build;
# BFS_PC_SYMBOLS names the symbol source for the report: the link map that
# emulator-test/pc-profile-build.sh writes, or an unstripped build of the same code.
# Builds the benchmark image, replaces its Startup-Sequence by fs-pc-profile
# runs on DH1: (BFS) and DH2: (PFS3), boots it, and writes one report per
# workload and filesystem with tools/pc-profile-report.py. Diagnostic only.
set -euo pipefail
script_dir=$(cd "$(dirname "$0")" && pwd)
project_dir=$(cd "$script_dir/.." && pwd)

[[ $# -ge 4 ]] || { printf 'Usage: %s RUN_DIR HANDLER PROFILER WORKLOAD...\n' "$0" >&2; exit 2; }
run_dir=$1
handler=$2
profiler=$3
shift 3
for workload in "$@"; do
    [[ "$workload" =~ ^(exnext|create|delete|read|append4k|append1k)$ ]] ||
        { printf 'ERROR: unknown workload %s\n' "$workload" >&2; exit 2; }
done
[[ ! -e "$run_dir" ]] || { printf 'ERROR: %s exists\n' "$run_dir" >&2; exit 2; }
mkdir -p "$run_dir"
run_dir=$(cd "$run_dir" && pwd)

BFS_BENCH_MODE=compare BFS_BENCH_RUN_DIR=$run_dir BFS_BENCH_HANDLER_FILE=$handler \
    BFS_BENCH_ORDER=bfs-first "$script_dir/build-bench-image.sh" >"$run_dir/build.log"
cp "$profiler" "$run_dir/system/C/fs-pc-profile"

startup="$run_dir/system/S/Startup-Sequence"
{
    printf 'FailAt 21\nWait 3\nStack 32768\n'
    printf 'C:Format DRIVE DH2: NAME PFSTest NOICONS QUICK <NIL: >SYS:Results/format-pfs3.txt\nWait 2\n'
    for workload in "$@"; do
        printf 'C:fs-pc-profile DH1: %s SYS:Results/bfs-%s.bin >>SYS:Results/pc-profile.log\n' \
            "$workload" "$workload"
        printf 'C:fs-pc-profile DH2: %s SYS:Results/pfs3-%s.bin >>SYS:Results/pc-profile.log\n' \
            "$workload" "$workload"
    done
    printf 'Echo "BFS-PFS3-COMPLETE" >SYS:Results/complete.txt\n'
} >| "$startup"

display=()
if [[ "$(uname -s)" == Linux ]]; then display=(xvfb-run -a); fi
# run-bench.sh boots the image and waits for the marker; its result check
# fails because no compare results exist, which is expected here.
if ((${#display[@]})); then
    BFS_BENCH_MODE=compare BFS_BENCH_RUN_DIR=$run_dir \
        "${display[@]}" "$script_dir/run-bench.sh" "${BFS_PC_TIMEOUT:-1800}" >"$run_dir/run.log" 2>&1 || true
else
    BFS_BENCH_MODE=compare BFS_BENCH_RUN_DIR=$run_dir \
        "$script_dir/run-bench.sh" "${BFS_PC_TIMEOUT:-1800}" >"$run_dir/run.log" 2>&1 || true
fi
rm -f "$run_dir"/bench-*.hdf

results="$run_dir/system/Results"
cat "$results/pc-profile.log"
command -v m68k-amigaos-nm >/dev/null || { printf 'No m68k-amigaos-nm: run tools/pc-profile-report.py elsewhere\n'; exit 0; }
for workload in "$@"; do
    for fs in bfs pfs3; do
        [[ -f "$results/$fs-$workload.bin" ]] || { printf 'MISSING %s-%s\n' "$fs" "$workload"; continue; }
        symbols=${BFS_PC_SYMBOLS:-$handler}
        if [[ $fs == pfs3 ]]; then symbols=-; fi
        python3 "$project_dir/tools/pc-profile-report.py" "$symbols" \
            "$results/$fs-$workload.bin" 60 >"$run_dir/$fs-$workload.report"
    done
done
printf 'Reports in %s\n' "$run_dir"

#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
# Run the trace scenarios of tools/bfs-test-cases.def (BFS_TRACE_TEST) in FS-UAE
# and check what the handler traced against emulator-test/trace-expectations.json.
#
#   trace-scenarios.sh [--lane aros|kickstart] [--repeat N] [--output DIR]
#
# lane aros       the AROS ROM that tools/install-aros-rom.sh pins; the required gate.
# lane kickstart  the ROM named by BFS_KICKSTART_ROM; the optional lane.
# repeat N        run everything N times from scratch and compare the runs: the
#                 SHA-256 of the image the tool builds and of every trace.
#
# Needs the trace handler, the trace guest and the image tool (make trace-scenarios
# builds them), fs-uae, python3. The emulator configuration is the one of
# ci-test.sh (fsuae-config.sh). Results: DIR/results/runN/ (decoded traces, reports,
# SHA256SUMS), DIR/summary.txt; DIR/work holds the emulator runtime and images and
# is not evidence.
set -euo pipefail

script_dir=$(cd "$(dirname "$0")" && pwd)
project_dir=$(cd "$script_dir/.." && pwd)
build_dir=${BFS_BUILD_DIR:-"$project_dir/build"}
lane=aros
repeat=1
output=

while [[ $# -gt 0 ]]; do
    case $1 in
        --lane) lane=${2:?--lane needs a value}; shift 2 ;;
        --repeat) repeat=${2:?--repeat needs a value}; shift 2 ;;
        --output) output=${2:?--output needs a value}; shift 2 ;;
        *) printf 'Usage: %s [--lane aros|kickstart] [--repeat N] [--output DIR]\n' "$0" >&2; exit 2 ;;
    esac
done
case $lane in aros|kickstart) ;; *) printf 'ERROR: --lane is aros or kickstart.\n' >&2; exit 2 ;; esac
[[ $repeat =~ ^[1-9][0-9]*$ ]] || { printf 'ERROR: --repeat must be a positive integer.\n' >&2; exit 2; }
if [[ $lane == kickstart ]]; then
    : "${BFS_KICKSTART_ROM:?BFS_KICKSTART_ROM must name the Kickstart ROM for --lane kickstart}"
else
    unset BFS_KICKSTART_ROM
fi

handler=$build_dir/amiga/bfshandler-trace
guest=$build_dir/amiga/bfs-test-trace
image_tool=$build_dir/host/bfs-trace-image
for file in "$handler" "$guest" "$image_tool"; do
    [[ -f "$file" ]] || { printf 'ERROR: %s not found; run make trace-scenarios.\n' "$file" >&2; exit 2; }
done
output=${output:-"$build_dir/trace-scenarios/$lane"}
rm -rf "$output"
mkdir -p "$output/work" "$output/results"

digest=(shasum -a 256)
if command -v sha256sum >/dev/null 2>&1; then digest=(sha256sum); fi
sha256() { "${digest[@]}" "$1" | cut -d' ' -f1; }

scenarios=()
while IFS= read -r name; do
    scenarios+=("$name")
done < <(sed -n 's/^BFS_TRACE_TEST(\([a-z0-9_]*\), .*/\1/p' "$project_dir/tools/bfs-test-cases.def")
[[ ${#scenarios[@]} -gt 0 ]] || { printf 'ERROR: no trace scenarios in bfs-test-cases.def.\n' >&2; exit 2; }

failed=0
: > "$output/summary.txt"
note() { printf '%s\n' "$*" | tee -a "$output/summary.txt"; }

for ((run = 1; run <= repeat; run++)); do
    work=$output/work/run$run
    results=$output/results/run$run
    mkdir -p "$work" "$results"
    image=$work/trace-image.img
    "$image_tool" "$image"
    note "run $run: image $(sha256 "$image")"
    echo "$(sha256 "$image")  trace-image.img" > "$results/image.sha256"

    log=$work/ci-test.log
    status=0
    BFS_EMULATOR_RUNTIME=$work/emulator \
    BFS_AROS_DIR=${BFS_AROS_DIR:-"$build_dir/emulator/aros"} \
    BFS_HANDLER=$handler BFS_TEST_BINARY=$guest BFS_TEST_HDF=$image \
    BFS_TEST_FILTER=traces BFS_CLI=${BFS_CLI:-"$build_dir/host/bfs"} \
        bash "$script_dir/ci-test.sh" > "$log" 2>&1 || status=$?
    evidence=$(sed -n 's/^Integration evidence directory: //p' "$log")
    if (( status != 0 )); then
        note "run $run: the emulator run failed (status $status); see $log"
        tail -n 40 "$log" >&2
        failed=1
    fi
    [[ -n "$evidence" && -d "$evidence" ]] || { note "run $run: no evidence directory"; failed=1; continue; }
    cp "$evidence/system/bfs-test.result" "$results/bfs-test.result" 2>/dev/null || true
    echo "$(sha256 "$evidence/test.hdf")  image-after-run.img" >> "$results/image.sha256"

    : > "$results/SHA256SUMS"
    for name in "${scenarios[@]}"; do
        bin=$evidence/system/trace-$name.bin
        if [[ ! -f "$bin" ]]; then
            note "run $run: $name left no trace"
            failed=1
            continue
        fi
        echo "$(sha256 "$bin")  trace-$name.bin" >> "$results/SHA256SUMS"
        python3 "$project_dir/tools/exall_trace.py" decode "$bin" -o "$results/$name.trace" || failed=1
        python3 "$project_dir/tools/exall_trace.py" classify "$bin" --json "$results/$name.json" \
            > "$results/$name.report.txt" || failed=1
        if python3 "$project_dir/tools/exall_trace.py" check "$bin" \
            "$script_dir/trace-expectations.json" --scenario "$name" > "$results/$name.check.txt" 2>&1; then
            note "run $run: $name: as expected ($(sed -n 's/.*(\([0-9]* passes\)).*/\1/p' "$results/$name.check.txt"))"
        else
            note "run $run: $name: MISMATCH"
            cat "$results/$name.check.txt" >&2
            failed=1
        fi
    done
done

if (( repeat > 1 )); then
    same=1
    for ((run = 2; run <= repeat; run++)); do
        cmp -s "$output/results/run1/SHA256SUMS" "$output/results/run$run/SHA256SUMS" || same=0
        [[ "$(sed -n 1p "$output/results/run1/image.sha256")" == "$(sed -n 1p "$output/results/run$run/image.sha256")" ]] || same=0
    done
    if (( same )); then
        note "determinism: $repeat runs gave the same image and the same SHA-256 for every trace"
    else
        note "determinism: the runs DIFFER"
        for ((run = 2; run <= repeat; run++)); do
            diff "$output/results/run1/SHA256SUMS" "$output/results/run$run/SHA256SUMS" || true
        done
        failed=1
    fi
fi

if (( failed )); then
    note "trace scenarios on the $lane lane: FAILED"
    exit 1
fi
note "trace scenarios on the $lane lane: passed (${#scenarios[@]} scenarios, $repeat run(s))"

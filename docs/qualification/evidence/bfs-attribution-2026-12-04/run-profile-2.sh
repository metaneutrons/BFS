#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
# Run 2 of the attribution of 4 December 2026, in the Lima VM bfs-bench: 4
# split-write-compare and 4 split-write-durable-compare starts of the write
# probe (parts split and splitd), alternating filesystem order. Run 1 ended at
# its start 15 (split, round 3) because the verifier rejected it; see
# PILOT_SCOPE.md, section "Run 2". A start that the verifier or the emulator
# rejects is kept in results2/rejected and its slot is attempted again, at most
# three attempts per slot. No filtering by measured value.
set -euo pipefail
workspace=${1:?Usage: run-profile-2.sh WORKSPACE}
cd "$workspace/source"
result_root="$workspace/results2"
[[ ! -e "$result_root" ]]
mkdir -p "$result_root/rejected"
host_guard() {
    if pgrep -x fs-uae >/dev/null; then return 1; fi
    printf 'load %s\n' "$(cut -d' ' -f1-3 /proc/loadavg)"
}
{
    uname -a
    lscpu | sed -n '1,12p'
    free -m | sed -n '1,2p'
    fs-uae --version 2>&1 | head -1
    /opt/amitools/bin/pip show amitools | sed -n '1,2p'
    gcc --version | head -1
    make --version | head -1
    python3 --version
} >"$result_root/host-identity.txt" 2>&1
host_guard >"$result_root/host-guard-before.log"
export BFS_AMIGA_ASSETS_DIR="$workspace/assets/.assets"
export BFS_PFS3_HANDLER="$workspace/assets/.cache/pfs3aio"
export BFS_ROM_FILE="$workspace/assets/.assets/A1200.47.102.rom"
export BFS_BENCH_FORMATTER_FILE="$workspace/source/build/host/bfs"
export BFS_BENCH_BUFFERS=30
printf '%s  %s\n' \
    0dc9de909fcbf6d0b04c93ee36eee28a9c7d798aea18c08a73106dd04cfb3c5b "$workspace/inputs/write-probe/bfshandler" \
    20e751e8c558af9ca80ed4c597162fad272326fb8cf0265c3f4a7ad8c2395bf2 "$workspace/inputs/fs-compare-write-bench" \
    bc72facfdddf32e312ed3ea136849da195f2a2300f179e69599b853fe8974df7 "$BFS_PFS3_HANDLER" \
    68f9d3a36c2866d054f41c29b600618642a4807dfb6bca7354d4879a36c9aa7c "$BFS_ROM_FILE" \
    >"$result_root/input-identities.sha256"
sha256sum "$BFS_BENCH_FORMATTER_FILE" >"$result_root/formatter-identity.sha256"
sha256sum -c "$result_root/input-identities.sha256" >"$result_root/input-check.log"
sha256sum -c "$workspace/source-identities.sha256" >"$result_root/source-check.before.log"
printf 'slot\tpart\tround\torder\tmode\trun_name\n' >"$result_root/schedule.tsv"
printf 'slot\tattempt\tstatus\trun_name\tdetail\n' >"$result_root/attempts.tsv"
printf 'slot\tattempt\twhen\tseconds\tbest\n' >"$result_root/calibration.tsv"

# Fixed CPU work, timed. It documents the host speed around every attempt and
# gates the start of an attempt: it begins when the calibration is within 1.5
# times the best one of this run, or after at most 40 tries 15 s apart.
calibrate() {
    python3 - <<'PY'
import time
start = time.perf_counter()
total = 0
for i in range(4_000_000):
    total += i * i
print(f"{time.perf_counter() - start:.3f}")
PY
}
best=""
note_calibration() {
    local slot=$1 attempt=$2 when=$3 seconds
    seconds=$(calibrate)
    if [[ -z $best ]] || awk -v a="$seconds" -v b="$best" 'BEGIN { exit !(a < b) }'; then
        best=$seconds
    fi
    printf '%s\t%s\t%s\t%s\t%s\n' "$slot" "$attempt" "$when" "$seconds" "$best" \
        >>"$result_root/calibration.tsv"
    awk -v a="$seconds" -v b="$best" 'BEGIN { exit !(a <= 1.5 * b) }'
}
gate() {
    local slot=$1 attempt=$2 try
    for try in $(seq 1 40); do
        if note_calibration "$slot" "$attempt" "before-try-$try"; then return 0; fi
        sleep 15
    done
    printf 'gate timeout, started anyway\n' >>"$result_root/host-guards.log"
}

one_attempt() {
    local mode=$1 handler=$2 guest=$3 order=$4 run_dir=$5
    export BFS_BENCH_HANDLER_FILE=$handler BFS_BENCH_GUEST_FILE=$guest
    mkdir -p "$run_dir" || return 1
    BFS_BENCH_MODE=$mode BFS_BENCH_RUN_DIR=$run_dir BFS_BENCH_ORDER=$order \
        bash emulator-test/build-bench-image.sh >"$run_dir/build.log" 2>&1 || return 1
    (cd "$run_dir" && sha256sum system/L/bfshandler system/L/pfs3aio \
        system/C/fs-compare-bench >runtime-inputs.sha256) || return 1
    [[ $(sha256sum "$run_dir/system/L/bfshandler" | cut -d' ' -f1) == \
       $(sha256sum "$BFS_BENCH_HANDLER_FILE" | cut -d' ' -f1) ]] || return 1
    [[ $(sha256sum "$run_dir/system/C/fs-compare-bench" | cut -d' ' -f1) == \
       $(sha256sum "$BFS_BENCH_GUEST_FILE" | cut -d' ' -f1) ]] || return 1
    [[ $(sha256sum "$run_dir/system/L/pfs3aio" | cut -d' ' -f1) == \
       $(sha256sum "$BFS_PFS3_HANDLER" | cut -d' ' -f1) ]] || return 1
    python3 - "$run_dir/bfs-rdb.json" <<'PY' || return 1
import json
import sys
with open(sys.argv[1], encoding='ascii') as stream:
    partitions = json.load(stream)['rdb']['partitions']
assert len(partitions) == 1
assert partitions[0]['dos_env']['num_buffer'] == 30
PY
    (cd "$run_dir/system" && find C L Libs -type f ! -path L/bfshandler -print0 | LC_ALL=C sort -z | xargs -0 sha256sum >"$run_dir/installed-assets.sha256") || return 1
    BFS_BENCH_MODE=$mode BFS_BENCH_RUN_DIR=$run_dir \
        xvfb-run -a bash emulator-test/run-bench.sh 600 >"$run_dir/run.log" 2>&1 || return 1
    (cd "$run_dir" && sha256sum system/L/bfshandler system/L/pfs3aio \
        system/C/fs-compare-bench >runtime-inputs.post.sha256 &&
        cmp runtime-inputs.sha256 runtime-inputs.post.sha256) || return 1
}

slot=0
run_slot() {
    local part=$1 round=$2 order=$3 mode handler guest run_name run_dir attempt detail
    case "$part" in
        split)  mode=split-write-compare
                handler="$workspace/inputs/write-probe/bfshandler"
                guest="$workspace/inputs/fs-compare-write-bench" ;;
        splitd) mode=split-write-durable-compare
                handler="$workspace/inputs/write-probe/bfshandler"
                guest="$workspace/inputs/fs-compare-write-bench" ;;
        *) return 1 ;;
    esac
    slot=$((slot + 1))
    printf '%s\t%s\t%s\t%s\t%s\tattr2-%s-%s-%s\n' "$slot" "$part" "$round" "$order" "$mode" \
        "$part" "$round" "$order" >>"$result_root/schedule.tsv"
    for attempt in 1 2 3; do
        run_name="attr2-$part-$round-$order"
        if (( attempt > 1 )); then run_name="$run_name-a$attempt"; fi
        run_dir="$result_root/$run_name"
        host_guard >>"$result_root/host-guards.log"
        gate "$slot" "$attempt"
        printf 'START %s.%s %s %s\n' "$slot" "$attempt" "$run_name" "$(date -u +%FT%TZ)"
        [[ ! -e "$run_dir" ]]
        if one_attempt "$mode" "$handler" "$guest" "$order" "$run_dir"; then
            note_calibration "$slot" "$attempt" after >/dev/null || true
            printf '%s\t%s\taccepted\t%s\t\n' "$slot" "$attempt" "$run_name" >>"$result_root/attempts.tsv"
            printf 'PASS %s.%s %s %s\n' "$slot" "$attempt" "$run_name" "$(date -u +%FT%TZ)"
            return 0
        fi
        note_calibration "$slot" "$attempt" after-rejected >/dev/null || true
        detail=$(grep -h -m1 -E '^ERROR' "$run_dir/run.log" 2>/dev/null || printf 'no ERROR line in run.log')
        printf '%s\t%s\trejected\t%s\t%s\n' "$slot" "$attempt" "$run_name" "$detail" \
            >>"$result_root/attempts.tsv"
        printf 'REJECTED %s.%s %s %s\n' "$slot" "$attempt" "$run_name" "$detail"
        pkill -x fs-uae || true
        mv "$run_dir" "$result_root/rejected/$run_name"
    done
    printf 'SLOT %s failed after three attempts\n' "$slot"
    return 1
}
for part in split splitd; do
    for round in 1 2 3 4; do
        order=bfs-first
        if (( round % 2 == 0 )); then order=pfs3-first; fi
        run_slot "$part" "$round" "$order"
    done
done
[[ $slot == 8 ]]
host_guard >"$result_root/host-guard-after.log"
sha256sum -c "$result_root/input-identities.sha256" >"$result_root/input-check.post.log"
sha256sum -c "$workspace/source-identities.sha256" >"$result_root/source-check.post.log"
printf 'ATTRIBUTION_RUN2_COMPLETE 8 %s\n' "$(date -u +%FT%TZ)"

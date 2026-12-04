#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
# Attribution of 4 December 2026: 8 compare starts of the 68040 release handler
# (part rel), then 4 deep-compare starts of the performance probe (part deep),
# 4 split-write-compare and 4 split-write-durable-compare starts of the write
# probe (parts split and splitd). Alternating filesystem order. No retry or
# outlier filter. Scope: PILOT_SCOPE.md.
set -euo pipefail
workspace=${1:?Usage: run-profile.sh WORKSPACE}
cd "$workspace/source"
result_root="$workspace/results"
[[ ! -e "$result_root" ]]
mkdir -p "$result_root"
quiet_guard() {
    local unit state
    for unit in actions.runner.metaneutrons-snapdog-os.cachy.service gitlab-runner.service; do
        state=$(systemctl show "$unit" -p LoadState -p ActiveState -p SubState -p MainPID)
        printf '%s\n%s\n' "$unit" "$state"
        [[ "$state" == *'LoadState=loaded'* && "$state" == *'ActiveState=inactive'* &&
           "$state" == *'SubState=dead'* && "$state" == *'MainPID=0'* ]] || return 1
    done
    [[ $(docker inspect -f '{{.State.Running}}' snapdog-runner) == false ]] || return 1
    if pgrep -x fs-uae >/dev/null || pgrep -x fs-uae-tap >/dev/null ||
       pgrep -f '^/opt/runner/bin/Runner\.(Listener|Worker)' >/dev/null; then return 1; fi
}
quiet_guard >"$result_root/quiet-before.log"
export BFS_AMIGA_ASSETS_DIR=/home/fabian/.cache/bfs-performance/work-2026-10-03/emulator-test/.assets
export BFS_PFS3_HANDLER=/home/fabian/.cache/bfs-performance/work-2026-10-03/emulator-test/.cache/pfs3aio
export BFS_ROM_FILE=/home/fabian/Amiga/kick.a1200.47.102.rom
export BFS_BENCH_FORMATTER_FILE="$workspace/inputs/bfs-formatter"
export BFS_BENCH_BUFFERS=30
printf '%s  %s\n' \
    e2e274bbd604dce11b2fcbcb631f0c13322034408018be72d2f6d55c99987212 "$workspace/inputs/release040/bfshandler" \
    5b2ea46ef5878ba5f4357c7e820910a13f32c4326c55e8d364528d53d4708cc6 "$workspace/inputs/probe/bfshandler" \
    0dc9de909fcbf6d0b04c93ee36eee28a9c7d798aea18c08a73106dd04cfb3c5b "$workspace/inputs/write-probe/bfshandler" \
    87acabf9938ed41e303289ad92f2edd5d7c3408041ccc4c6c56086c10a271345 "$workspace/inputs/fs-compare-bench" \
    20e751e8c558af9ca80ed4c597162fad272326fb8cf0265c3f4a7ad8c2395bf2 "$workspace/inputs/fs-compare-write-bench" \
    bc72facfdddf32e312ed3ea136849da195f2a2300f179e69599b853fe8974df7 "$BFS_PFS3_HANDLER" \
    68f9d3a36c2866d054f41c29b600618642a4807dfb6bca7354d4879a36c9aa7c "$BFS_ROM_FILE" \
    a34639e012c72246fa98158165ed4c7a81a0b0b7aaa229fa31eed65737f434a1 "$BFS_BENCH_FORMATTER_FILE" \
    >"$result_root/input-identities.sha256"
sha256sum -c "$result_root/input-identities.sha256" >"$result_root/input-check.log"
sha256sum -c "$workspace/source-identities.sha256" >"$result_root/source-check.before.log"
printf 'sequence\tpart\tround\torder\tmode\trun_name\n' >"$result_root/schedule.tsv"
sequence=0
run_one() {
    local part=$1 round=$2 order=$3 mode handler guest run_name run_dir
    case "$part" in
        rel)    mode=compare
                handler="$workspace/inputs/release040/bfshandler"
                guest="$workspace/inputs/fs-compare-bench" ;;
        deep)   mode=deep-compare
                handler="$workspace/inputs/probe/bfshandler"
                guest="$workspace/inputs/fs-compare-bench" ;;
        split)  mode=split-write-compare
                handler="$workspace/inputs/write-probe/bfshandler"
                guest="$workspace/inputs/fs-compare-write-bench" ;;
        splitd) mode=split-write-durable-compare
                handler="$workspace/inputs/write-probe/bfshandler"
                guest="$workspace/inputs/fs-compare-write-bench" ;;
        *) return 1 ;;
    esac
    run_name="attr-$part-$round-$order"
    run_dir="$result_root/$run_name"
    export BFS_BENCH_HANDLER_FILE=$handler
    export BFS_BENCH_GUEST_FILE=$guest
    quiet_guard >>"$result_root/quiet-guards.log"
    sequence=$((sequence + 1))
    printf '%s\t%s\t%s\t%s\t%s\t%s\n' "$sequence" "$part" "$round" "$order" "$mode" "$run_name" >>"$result_root/schedule.tsv"
    printf 'START %s %s %s\n' "$sequence" "$run_name" "$(date -u +%FT%TZ)"
    [[ ! -e "$run_dir" ]]
    mkdir -p "$run_dir"
    BFS_BENCH_MODE=$mode BFS_BENCH_RUN_DIR=$run_dir BFS_BENCH_ORDER=$order \
        bash emulator-test/build-bench-image.sh >"$run_dir/build.log" 2>&1
    (cd "$run_dir" && sha256sum system/L/bfshandler system/L/pfs3aio \
        system/C/fs-compare-bench >runtime-inputs.sha256)
    [[ $(sha256sum "$run_dir/system/L/bfshandler" | cut -d' ' -f1) == \
       $(sha256sum "$BFS_BENCH_HANDLER_FILE" | cut -d' ' -f1) ]]
    [[ $(sha256sum "$run_dir/system/C/fs-compare-bench" | cut -d' ' -f1) == \
       $(sha256sum "$BFS_BENCH_GUEST_FILE" | cut -d' ' -f1) ]]
    [[ $(sha256sum "$run_dir/system/L/pfs3aio" | cut -d' ' -f1) == \
       $(sha256sum "$BFS_PFS3_HANDLER" | cut -d' ' -f1) ]]
    python3 - "$run_dir/bfs-rdb.json" <<'PY'
import json
import sys
with open(sys.argv[1], encoding='ascii') as stream:
    partitions = json.load(stream)['rdb']['partitions']
assert len(partitions) == 1
assert partitions[0]['dos_env']['num_buffer'] == 30
PY
    (cd "$run_dir/system" && find C L Libs -type f ! -path L/bfshandler -print0 | LC_ALL=C sort -z | xargs -0 sha256sum >"$run_dir/installed-assets.sha256")
    BFS_BENCH_MODE=$mode BFS_BENCH_RUN_DIR=$run_dir \
        xvfb-run -a bash emulator-test/run-bench.sh 600 >"$run_dir/run.log" 2>&1
    (cd "$run_dir" && sha256sum system/L/bfshandler system/L/pfs3aio \
        system/C/fs-compare-bench >runtime-inputs.post.sha256 &&
        cmp runtime-inputs.sha256 runtime-inputs.post.sha256)
    printf 'PASS %s %s %s\n' "$sequence" "$run_name" "$(date -u +%FT%TZ)"
}
for round in 1 2 3 4 5 6 7 8; do
    order=bfs-first
    if (( round % 2 == 0 )); then order=pfs3-first; fi
    run_one rel "$round" "$order"
done
for part in deep split splitd; do
    for round in 1 2 3 4; do
        order=bfs-first
        if (( round % 2 == 0 )); then order=pfs3-first; fi
        run_one "$part" "$round" "$order"
    done
done
[[ $sequence == 20 ]]
quiet_guard >"$result_root/quiet-after.log"
sha256sum -c "$result_root/input-identities.sha256" >"$result_root/input-check.post.log"
sha256sum -c "$workspace/source-identities.sha256" >"$result_root/source-check.post.log"
printf 'ATTRIBUTION_COMPLETE 20 %s\n' "$(date -u +%FT%TZ)"

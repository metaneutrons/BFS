#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
# Mac side: stage the workspace in the Lima VM bfs-bench and start the series
# there, detached. The VM has no host mounts; everything arrives as tar files.
# Usage: launch-lima.sh WORKSPACE.tar ASSETS.tar
# WORKSPACE.tar holds source/ (git archive without docs/qualification),
# inputs/, run-profile.sh and source-identities.sha256. ASSETS.tar holds the
# local copies .assets/ and .cache/pfs3aio of emulator-test/ and stays out of
# the repository.
set -euo pipefail
vm=bfs-bench
ws_tar=${1:?Usage: launch-lima.sh WORKSPACE.tar ASSETS.tar}
assets_tar=${2:?Usage: launch-lima.sh WORKSPACE.tar ASSETS.tar}
if [[ $(limactl list --format '{{.Status}}' "$vm") != Running ]]; then
    limactl start "$vm" --tty=false
fi
home=$(limactl shell "$vm" -- printenv HOME | tr -d '\r')
ws=$(limactl shell "$vm" -- mktemp -d "$home/bench-attr-2026-12-04.XXXXXX" | tr -d '\r')
printf 'WORKSPACE %s\n' "$ws"
limactl copy "$ws_tar" "$vm:$ws/workspace.tar"
limactl copy "$assets_tar" "$vm:$ws/assets.tar"
# Keep the Mac awake for the series (one hour at most).
caffeinate -dimsu -t 3600 >/dev/null 2>&1 &
printf 'CAFFEINATE %s\n' "$!"
limactl shell "$vm" -- bash -s -- "$ws" <<'REMOTE'
set -euo pipefail
ws=$1
cd "$ws"
tar -x -f workspace.tar
mkdir assets
tar -x -f assets.tar -C assets
rm workspace.tar assets.tar
chmod +x inputs/*/bfshandler inputs/fs-compare-bench inputs/fs-compare-write-bench
(cd source && make build/host/bfs >"$ws/formatter-build.log" 2>&1)
setsid nohup bash "$ws/run-profile.sh" "$ws" >"$ws/runner-console.log" 2>&1 </dev/null &
sleep 5
cat "$ws/runner-console.log"
REMOTE

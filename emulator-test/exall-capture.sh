#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
# Real-use capture of ExAll and ExNext passes (docs/exall-trace.md), local only.
#
#   exall-capture.sh [--selftest]
#
# Boots a Workbench made from your Workbench 3.2 disks on a Kickstart 3.2, with a BFS volume
# mounted through the handler built with BFS_TRACE, and drains the handler's event trace into a
# file while you use the machine. When you close the emulator window the trace is decoded and
# classified: build/capture/<time>/session.trace and session.report.txt. A trace holds inode
# numbers, lock numbers and tree stamps, no names, so a session may be committed as evidence.
#
# What it needs (nothing is searched for; name every path):
#   BFS_KICKSTART_ROM       the Kickstart ROM (default: $BFS_AMIGA_ASSETS_DIR/A1200.47.102.rom,
#                           with BFS_AMIGA_ASSETS_DIR defaulting to emulator-test/.assets; if that
#                           is missing and the asset bucket is configured, it is fetched)
#   BFS_WORKBENCH_ADF_DIR   a folder with Workbench3.2.adf and Install3.2.adf
#   BFS_WORKBENCH_ISO       or a CD image that holds ADF/Workbench3.2.adf and ADF/Install3.2.adf
#                           (the AmigaOS 3.2 CD)
#                           With neither, and the asset bucket configured (BFS_ASSETS_S3_*, see
#                           emulator-test/README.md, "Licensed files"), both disks are fetched
#                           from the bucket and checked against the hashes of
#                           tools/amiga-assets.pins.
#   xdftool                 from amitools, to unpack the disk (pip install amitools)
# Optional:
#   BFS_CAPTURE_IMAGE       a BFS image to use; it is copied, the original is never touched.
#                           Default: a new image with a few folders (tools/bfs-trace-image.c).
#   BFS_CAPTURE_DIR         where the session goes (default build/capture)
#
# --selftest runs headless and drives the Workbench itself: it opens a drawer of the BFS
# volume through the Workbench's ARexx port and checks that the Workbench program ran and that
# the trace holds that drawer's listing, next to a listing the shell made. That is the proof
# that the route works. It does not take a screenshot and never reads the screen.
set -euo pipefail

script_dir=$(cd "$(dirname "$0")" && pwd)
project_dir=$(cd "$script_dir/.." && pwd)
build_dir=${BFS_BUILD_DIR:-"$project_dir/build"}
# shellcheck source=emulator-test/fsuae-config.sh
source "$script_dir/fsuae-config.sh"

selftest=0
case ${1:-} in
    --selftest) selftest=1 ;;
    '') ;;
    *) printf 'Usage: %s [--selftest]\n' "$0" >&2; exit 2 ;;
esac

handler=$build_dir/amiga/bfshandler-trace
capture_tool=$build_dir/amiga/bfs-trace-capture
image_tool=$build_dir/host/bfs-trace-image
for file in "$handler" "$capture_tool" "$image_tool"; do
    [[ -f "$file" ]] || { printf 'ERROR: %s not found; run make exall-capture.\n' "$file" >&2; exit 2; }
done
command -v fs-uae >/dev/null 2>&1 || { printf 'ERROR: fs-uae is required.\n' >&2; exit 2; }
command -v xdftool >/dev/null 2>&1 || {
    printf 'ERROR: xdftool is required to unpack the Workbench disk (pip install amitools).\n' >&2
    exit 2
}

digest=(shasum -a 256)
if command -v sha256sum >/dev/null 2>&1; then digest=(sha256sum); fi
sha256() { "${digest[@]}" "$1" | cut -d' ' -f1; }

root=${BFS_CAPTURE_DIR:-"$build_dir/capture"}
run=$root/$(date +%Y%m%d-%H%M%S)
mkdir -p "$run"

# ── The ROM ──────────────────────────────────────────────────
rom=${BFS_KICKSTART_ROM:-}
if [[ -z "$rom" ]]; then
    assets=${BFS_AMIGA_ASSETS_DIR:-"$script_dir/.assets"}
    rom=$assets/A1200.47.102.rom
    if [[ ! -f "$rom" ]] && "$project_dir/tools/fetch-amiga-assets.sh" --check >/dev/null 2>&1; then
        "$project_dir/tools/fetch-amiga-assets.sh" "$root/assets" A1200.47.102.rom
        rom=$root/assets/A1200.47.102.rom
    fi
fi
[[ -f "$rom" ]] || {
    printf 'ERROR: no Kickstart ROM. Set BFS_KICKSTART_ROM, or put A1200.47.102.rom in %s.\n' \
        "${BFS_AMIGA_ASSETS_DIR:-$script_dir/.assets}" >&2
    exit 2
}

# ── The Workbench: unpack the disk once per disk ────────────
adf=
install_adf=
if [[ -n "${BFS_WORKBENCH_ADF_DIR:-}" ]]; then
    adf=$BFS_WORKBENCH_ADF_DIR/Workbench3.2.adf
    install_adf=$BFS_WORKBENCH_ADF_DIR/Install3.2.adf
elif [[ -n "${BFS_WORKBENCH_ISO:-}" ]]; then
    [[ -f "$BFS_WORKBENCH_ISO" ]] || { printf 'ERROR: %s not found.\n' "$BFS_WORKBENCH_ISO" >&2; exit 2; }
    mkdir -p "$root/adf"
    bsdtar -xf "$BFS_WORKBENCH_ISO" -C "$root/adf" ADF/Workbench3.2.adf ADF/Install3.2.adf
    adf=$root/adf/ADF/Workbench3.2.adf
    install_adf=$root/adf/ADF/Install3.2.adf
elif "$project_dir/tools/fetch-amiga-assets.sh" --check >/dev/null 2>&1; then
    # Nothing named, the bucket is configured: the script deletes a file whose SHA-256 is not the pinned one.
    "$project_dir/tools/fetch-amiga-assets.sh" "$root/assets" Workbench3.2.adf Install3.2.adf
    adf=$root/assets/Workbench3.2.adf
    install_adf=$root/assets/Install3.2.adf
else
    printf 'ERROR: name the Workbench disks: BFS_WORKBENCH_ADF_DIR (a folder with Workbench3.2.adf and\n' >&2
    printf '       Install3.2.adf) or BFS_WORKBENCH_ISO (a CD image with ADF/Workbench3.2.adf and\n' >&2
    printf '       ADF/Install3.2.adf), or configure the asset bucket (BFS_ASSETS_S3_*). No folder\n' >&2
    printf '       is searched.\n' >&2
    exit 2
fi
for file in "$adf" "$install_adf"; do
    [[ -f "$file" ]] || { printf 'ERROR: %s not found.\n' "$file" >&2; exit 2; }
done
wb=$root/workbench-$(sha256 "$adf" | cut -c1-8)-$(sha256 "$install_adf" | cut -c1-8)
if [[ ! -d "$wb/S" ]]; then
    # xdftool unpacks into a directory that does not exist yet (into a subdirectory otherwise).
    rm -rf "$wb.partial"
    xdftool "$adf" unpack "$wb.partial" > /dev/null
    [[ -d "$wb.partial/S" ]] || { printf 'ERROR: the unpacked disk has no S directory.\n' >&2; exit 1; }
    # In Workbench 3.2 the ROM holds only stubs of icon.library and workbench.library; LoadWB asks
    # for the libraries on disk ("Please insert a volume containing LIBS/workbench.library") and
    # waits for ever. The Workbench disk does not carry them; the Install disk does.
    for library in icon.library workbench.library; do
        xdftool "$install_adf" read "Libs/$library" "$wb.partial/Libs/$library" > /dev/null
        [[ -s "$wb.partial/Libs/$library" ]] || { printf 'ERROR: %s is not on %s.\n' "$library" "$install_adf" >&2; exit 1; }
    done
    mv "$wb.partial" "$wb"
fi
# A fresh copy for this session: the Workbench writes into its disk.
system=$run/system
cp -R "$wb" "$system"
# Three lines of the floppy's startup sequence do not work from a folder, and each would
# make the boot wait for ever (found by logging the boot step by step, not by looking at the
# screen): AddBuffers asks DF0: for buffers, where no disk is, CPU CHECKINSTALL wants to
# install a processor library from a disk, and BindDrivers scans an empty expansion drawer.
# Without them nothing is lost: the machine is emulated and has no expansion drivers. Every
# other line stays as it is.
grep -v -e '^AddBuffers >NIL: DF0: ' -e '^CPU CHECKINSTALL' -e '^BindDrivers' \
    "$system/S/Startup-sequence" > "$system/S/Startup-sequence.new"
mv "$system/S/Startup-sequence.new" "$system/S/Startup-sequence"

# ── The session ─────────────────────────────────────────────
mkdir -p "$system/L" "$system/C" "$system/capture"
cp "$handler" "$system/L/bfshandler"
cp "$capture_tool" "$system/C/bfs-trace-capture"
image=$run/capture.img
if [[ -n "${BFS_CAPTURE_IMAGE:-}" ]]; then
    [[ -f "$BFS_CAPTURE_IMAGE" ]] || { printf 'ERROR: %s not found.\n' "$BFS_CAPTURE_IMAGE" >&2; exit 2; }
    cp "$BFS_CAPTURE_IMAGE" "$image"
else
    "$image_tool" "$image"
fi

{
    echo '; BFS trace capture (emulator-test/exall-capture.sh)'
    echo 'Run >NIL: <NIL: C:bfs-trace-capture DH1: SYS:capture/session.bin 3'
    if (( selftest )); then
        echo 'Run >NIL: <NIL: Execute S:capture-selftest'
        cat > "$system/S/capture-selftest" <<'SELF'
Wait 45 SEC
; a listing from the shell, of a directory the Workbench does not open below, so that the
; trace holds a pass of known origin whatever the Workbench does
Dir >SYS:capture/dir.log DH1:hrt2
Run >NIL: <NIL: SYS:System/RexxMast
Wait 8 SEC
Run >NIL: <NIL: SYS:Rexxc/rx S:open-drawer.rexx
Wait 40 SEC
Echo "ready" >SYS:capture/selftest-ready
SELF
        cat > "$system/S/open-drawer.rexx" <<'REXX'
/* Open a drawer of the BFS volume in Workbench, as a double click does. */
ADDRESS WORKBENCH
WINDOW 'TraceTest:hrt' OPEN
REXX
    fi
} >> "$system/S/User-Startup"

config=$run/capture.fs-uae
export FSUAE_KICKSTART=$rom FSUAE_SYSTEM_DIR=$system FSUAE_BFS_IMAGE=$image
export FSUAE_BFS_HANDLER=$system/L/bfshandler
if (( selftest )); then unset FSUAE_VISIBLE; else export FSUAE_VISIBLE=1; fi
fsuae_write_config "$config"
fsuae_command "$config"
printf 'Session directory: %s\n' "$run"
printf 'ROM %s\nBFS handler %s\nWorkbench disk %s\nInstall disk %s\n' "$(sha256 "$rom")" "$(sha256 "$handler")" "$(sha256 "$adf")" "$(sha256 "$install_adf")"

session=$system/capture/session.bin
FSEMU_AUDIO_DRIVER=null "${FSUAE_COMMAND[@]}" > "$run/fs-uae.log" 2>&1 &
emulator=$!

# Closing the window would end the machine at once, before the capture program can drain the
# last records. So the capture ends from here: the stop file is made on the host, the program
# sees it through the folder drive, drains for the last time and writes the done file.
stop_capture() {
    touch "$session.stop"
    for _ in $(seq 1 30); do
        [[ -f "$session.done" ]] && break
        sleep 1
    done
}

if (( selftest )); then
    # The guest script lists a directory and has the Workbench open a drawer, then says it is ready.
    deadline=$((SECONDS + ${BFS_CAPTURE_TIMEOUT:-300}))
    while [[ ! -f "$system/capture/selftest-ready" ]] && kill -0 "$emulator" 2>/dev/null &&
          (( SECONDS < deadline )); do
        sleep 1
    done
    stop_capture
else
    printf 'Use the machine. When you are done, press Return here (do not close the window first).\n'
    while kill -0 "$emulator" 2>/dev/null; do
        if read -r -t 1 _; then
            stop_capture
            break
        fi
    done
fi
kill "$emulator" 2>/dev/null || true
wait "$emulator" 2>/dev/null || true

# ── What was captured ───────────────────────────────────────
[[ -f "$session" ]] || { printf 'ERROR: the session left no trace file; see %s.\n' "$run" >&2; exit 1; }
cp "$session" "$run/session.bin"
[[ -f "$system/capture/session.bin.status" ]] && cp "$system/capture/session.bin.status" "$run/session.status"
decode_args=()
if [[ ! -f "$session.done" ]]; then
    decode_args=(--mark-invalid "the emulator was stopped without a final drain: events after the last answer are missing")
    printf 'WARNING: no final drain; the trace is marked invalid.\n' >&2
fi
status=0
python3 "$project_dir/tools/exall_trace.py" decode "$run/session.bin" "${decode_args[@]}" \
    -o "$run/session.trace" || status=$?
if (( status == 0 )); then
    python3 "$project_dir/tools/exall_trace.py" classify "$run/session.trace" \
        --json "$run/session.json" | tee "$run/session.report.txt"
fi
printf 'Session: %s\n' "$run"

if (( selftest )); then
    problems=0
    grep -q 'workbench screen open' "$run/session.status" 2>/dev/null || {
        echo 'SELFTEST FAIL: the Workbench screen did not open'; problems=1; }
    grep -q 'workbench program running' "$run/session.status" 2>/dev/null || {
        echo 'SELFTEST FAIL: the Workbench program never ran'; problems=1; }
    # The shell lists hrt2 (five entries). The drawer hrt (twelve entries) is opened only through the
    # Workbench, so a complete pass over twelve entries is the Workbench's listing.
    python3 "$project_dir/tools/exall_trace.py" classify "$run/session.trace" --json "$run/selftest.json" \
        > /dev/null 2>&1 || problems=1
    python3 - "$run/selftest.json" <<'PY' || problems=1
import json, sys
passes = json.load(open(sys.argv[1]))["passes"]
shell = [p for p in passes if p["entries"] == 5 and p["complete"]]
workbench = [p for p in passes if p["entries"] == 12 and p["complete"]]
print(f"SELFTEST: {len(passes)} passes in the trace: {len(shell)} from the shell (five entries), "
      f"{len(workbench)} from the Workbench (twelve entries)")
sys.exit(0 if shell and workbench else 1)
PY
    (( problems )) && { echo 'SELFTEST FAILED'; exit 1; }
    echo 'SELFTEST PASSED: Workbench booted from the disk, mounted the BFS volume and a drawer listing is in the trace'
fi
exit "$status"

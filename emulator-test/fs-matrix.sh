#!/usr/bin/env bash
# Relative benchmark of BFS, PFS3, SFS, FFS and FAT (fat95) under FS-UAE.
#
# Usage: fs-matrix.sh LABEL COUNT
#
# Each run boots one A1200/68040 system with one RDB HDF per filesystem
# (equal 255.5 MiB partitions, DH1 to DH5) and runs the unchanged checked
# compare workload (tools/fs-compare-bench.c, normal or durable mode) on
# every volume.
# Run i starts with filesystem (i - 1) mod N and continues in list order, so
# every filesystem takes every position equally often when COUNT is a
# multiple of N. BFS is formatted on the host; the others are formatted
# in the guest with C:Format, each with its own defaults.
#
# Results land in build/benchmark/LABEL-I/system/Results/<fs>.tsv; summarize
# them with tools/fs-matrix-summary.py LABEL. The HDFs are removed after each
# run.
#
# Inputs (defaults in parentheses):
#   BFS_MATRIX_FILESYSTEMS  filesystems to include ("bfs pfs3 sfs ffs fat")
#   BFS_BENCH_HANDLER_FILE  BFS handler (build/amiga/bfshandler)
#   BFS_PFS3_HANDLER        pfs3aio (emulator-test/.cache/pfs3aio)
#   BFS_SFS_HANDLER         SmartFilesystem (emulator-test/.cache/SmartFilesystem)
#   BFS_SFS_FORMAT_TOOL     build/amiga/sfs-quick-format (make amiga-sfs-quick-format);
#                           SFS does not answer ACTION_FORMAT from C:Format
#   BFS_SFS_NORECYCLED      1 formats SFS without its Recycled directory (0)
#   BFS_FAT95_HANDLER       fat95 (emulator-test/.cache/fat95)
#   BFS_FFS_DOSTYPE         FFS DosType (0x444F5303, FFS International)
#   BFS_BENCH_BUFFERS       BFS de_NumBuffers (30)
#   BFS_MATRIX_TIMEOUT      seconds per run before FS-UAE is stopped (600)
#   BFS_MATRIX_MODE         normal, or durable: every timed write phase includes
#                           the commit of its writes (normal)
# FFS comes from the Kickstart ROM. Fetch SFS and fat95 with
# tools/fetch-bench-filesystems.sh.
set -euo pipefail

script_dir=$(cd "$(dirname "$0")" && pwd)
project_dir=$(cd "$script_dir/.." && pwd)
# shellcheck source=emulator-test/bench-config.sh
source "$script_dir/bench-config.sh"

if [[ $# -ne 2 ]]; then
    printf 'Usage: %s LABEL COUNT\n' "$0" >&2
    exit 2
fi
label=$1
count=$2
[[ "$label" =~ ^[A-Za-z0-9_.-]+$ ]] || { printf 'ERROR: invalid label\n' >&2; exit 2; }
[[ "$count" =~ ^[1-9][0-9]*$ ]] || { printf 'ERROR: COUNT must be positive\n' >&2; exit 2; }

assets=${BFS_AMIGA_ASSETS_DIR:-$script_dir/.assets}
rom=${BFS_ROM_FILE:-$assets/A1200.47.102.rom}
bfs_handler=${BFS_BENCH_HANDLER_FILE:-$project_dir/build/amiga/bfshandler}
pfs3_handler=${BFS_PFS3_HANDLER:-$script_dir/.cache/pfs3aio}
sfs_handler=${BFS_SFS_HANDLER:-$script_dir/.cache/SmartFilesystem}
sfs_format=${BFS_SFS_FORMAT_TOOL:-$project_dir/build/amiga/sfs-quick-format}
sfs_format_options=
case "${BFS_SFS_NORECYCLED:-0}" in
    0) ;;
    1) sfs_format_options=NORECYCLED ;;
    *) printf 'ERROR: BFS_SFS_NORECYCLED must be 0 or 1\n' >&2; exit 2 ;;
esac
fat95_handler=${BFS_FAT95_HANDLER:-$script_dir/.cache/fat95}
ffs_dostype=${BFS_FFS_DOSTYPE:-0x444F5303}
formatter=${BFS_BENCH_FORMATTER_FILE:-$project_dir/build/host/bfs}
guest=${BFS_BENCH_GUEST_FILE:-$project_dir/build/amiga/fs-compare-bench}
timeout=${BFS_MATRIX_TIMEOUT:-600}
case "${BFS_MATRIX_MODE:-normal}" in
    normal) bench_args= ;;
    durable) bench_args=" durable" ;;
    *) printf 'ERROR: BFS_MATRIX_MODE must be normal or durable\n' >&2; exit 2 ;;
esac
[[ "$timeout" =~ ^[1-9][0-9]*$ ]] || { printf 'ERROR: BFS_MATRIX_TIMEOUT must be positive\n' >&2; exit 2; }
read -r -a filesystems <<<"${BFS_MATRIX_FILESYSTEMS:-bfs pfs3 sfs ffs fat}"
buffers=$(bfs_bench_resolve_buffers) || {
    printf 'ERROR: BFS_BENCH_BUFFERS must be a decimal integer from 1 to 128\n' >&2
    exit 2
}
[[ "$ffs_dostype" =~ ^0x444[Ff]530[0-7]$ ]] || {
    printf 'ERROR: BFS_FFS_DOSTYPE must be 0x444F5300 to 0x444F5307\n' >&2
    exit 2
}

need_file() {
    [[ -f "$2" ]] || { printf 'ERROR: %s not found: %s\n' "$1" "$2" >&2; exit 1; }
}
need_file ROM "$rom"
need_file "guest benchmark (make amiga-fs-compare-bench)" "$guest"
[[ -d "$assets/C" ]] || { printf 'ERROR: Workbench commands not found: %s/C\n' "$assets" >&2; exit 1; }
command -v rdbtool >/dev/null || { printf 'ERROR: rdbtool not found\n' >&2; exit 1; }
command -v fs-uae >/dev/null || { printf 'ERROR: fs-uae not found\n' >&2; exit 1; }
((${#filesystems[@]} >= 1 && ${#filesystems[@]} <= 5)) || {
    printf 'ERROR: BFS_MATRIX_FILESYSTEMS must name one to five filesystems\n' >&2
    exit 2
}
for fs in "${filesystems[@]}"; do
    case "$fs" in
        bfs) need_file "BFS handler" "$bfs_handler"; need_file "BFS formatter" "$formatter" ;;
        pfs3) need_file pfs3aio "$pfs3_handler" ;;
        sfs) need_file SmartFilesystem "$sfs_handler"; need_file "sfs-quick-format (make amiga-sfs-quick-format)" "$sfs_format" ;;
        fat) need_file fat95 "$fat95_handler" ;;
        ffs) ;;
        *) printf 'ERROR: unknown filesystem: %s\n' "$fs" >&2; exit 2 ;;
    esac
done

# Partition geometry shared by every HDF: cylinders 2 to 1023 of 16 x 32.
readonly part_offset=$(( 2 * 16 * 32 * 512 ))
readonly part_bytes=$(( 1022 * 16 * 32 * 512 ))

# make_hdf FS DRIVE PATH: create the RDB HDF for FS as DRIVE.
make_hdf() {
    local fs=$1 drive=$2 hdf=$3
    local -a add=(+ init + add "name=$drive" start=2 end=1023 bootable=False)
    case "$fs" in
        bfs) add+=(dostype=0x42465300 "num_buffer=$buffers"
                   + fsadd "$bfs_handler" version=1.0 dostype=0x42465300) ;;
        pfs3) add+=(dostype=0x50465303
                    + fsadd "$pfs3_handler" "version=${BFS_PFS3_VERSION:-20.0}" dostype=0x50465303) ;;
        sfs) add+=(dostype=0x53465300
                   + fsadd "$sfs_handler" "version=${BFS_SFS_VERSION:-1.279}" dostype=0x53465300) ;;
        fat) add+=(dostype=0x46415401
                   + fsadd "$fat95_handler" "version=${BFS_FAT95_VERSION:-3.18}" dostype=0x46415401) ;;
        ffs) add+=("dostype=$ffs_dostype") ;;
    esac
    rdbtool -f "$hdf" create size=256Mi cyls=512 heads=16 secs=32 "${add[@]}" >/dev/null 2>&1
    if [[ "$fs" == bfs ]]; then
        local part
        part=$(mktemp)
        dd if=/dev/zero of="$part" bs=4096 count=$(( part_bytes / 4096 )) status=none
        "$formatter" format "$part" --label BFSTest --block-size 4096 >/dev/null
        dd if="$part" of="$hdf" bs=512 seek=$(( part_offset / 512 )) conv=notrunc status=none
        rm -f "$part"
    fi
    rdbtool -r "$hdf" info >"${hdf%.hdf}-rdb-info.txt"
}

# format_line FS DRIVE: guest command that formats DRIVE, or nothing for BFS.
# C:Format asks for RETURN; S:return supplies it.
format_line() {
    local options='NOICONS QUICK'
    case "$1" in
        bfs) return 0 ;;
        pfs3) printf 'C:Format DRIVE %s: NAME PFSTest %s' "$2" "$options" ;;
        sfs) printf 'C:sfs-quick-format %s: SFSTest %s' "$2" "$sfs_format_options" ;;
        ffs) printf 'C:Format DRIVE %s: NAME FFSTest %s FFS INTL' "$2" "$options" ;;
        fat) printf 'C:Format DRIVE %s: NAME FATTEST %s' "$2" "$options" ;;
    esac
    printf ' <S:return >SYS:Results/format-%s.txt\n' "$1"
}

build_run() {
    local run_dir=$1 start=$2 wb="$1/system" n=${#filesystems[@]} k fs drive
    mkdir -p "$wb/C" "$wb/L" "$wb/Libs" "$wb/S" "$wb/Devs" "$wb/Results"
    cp -R "$assets/C/." "$wb/C/"
    if [[ -d "$assets/L" ]]; then cp -R "$assets/L/." "$wb/L/"; fi
    if [[ -d "$assets/Libs" ]]; then cp -R "$assets/Libs/." "$wb/Libs/"; fi
    cp "$guest" "$wb/C/fs-compare-bench"
    if [[ " ${filesystems[*]} " == *" sfs "* ]]; then cp "$sfs_format" "$wb/C/sfs-quick-format"; fi
    printf '\n' >"$wb/S/return"
    {
        printf '; Relative filesystem benchmark (%s)\nFailAt 21\nWait 3\n' "${filesystems[*]}"
        printf 'Version >SYS:Results/info.txt\nCPU >>SYS:Results/info.txt\nAvail >>SYS:Results/info.txt\n'
        for k in "${!filesystems[@]}"; do
            format_line "${filesystems[$k]}" "DH$((k + 1))"
        done
        printf 'Wait 2\nInfo >SYS:Results/info-after-format.txt\n'
        for ((k = 0; k < n; k++)); do
            local index=$(( (start + k) % n ))
            fs=${filesystems[$index]}
            drive=DH$((index + 1))
            printf 'Echo "--- %s (%s:) ---"\n' "$fs" "$drive"
            printf 'C:fs-compare-bench %s:%s >SYS:Results/%s.tsv\n' "$drive" "$bench_args" "$fs"
        done
        printf 'Echo "FS-MATRIX-COMPLETE" >SYS:Results/complete.txt\n'
    } >"$wb/S/Startup-Sequence"
    for k in "${!filesystems[@]}"; do
        make_hdf "${filesystems[$k]}" "DH$((k + 1))" "$run_dir/bench-${filesystems[$k]}.hdf"
    done
}

run_emulator() {
    local run_dir=$1 timeout=$2 cfg="$1/bench.fs-uae" pid k
    {
        printf '[fs-uae]\namiga_model = A1200\nchip_memory = 2048\nfast_memory = 8192\n'
        printf 'cpu = 68040\nuae_cpu_speed = max\nuae_cpu_24bit_addressing = false\n'
        printf 'kickstart_file = %s\nhard_drive_0 = %s/system\n' "$rom" "$run_dir"
        printf 'hard_drive_0_label = System\nhard_drive_0_priority = 0\n'
        for k in "${!filesystems[@]}"; do
            printf 'hard_drive_%d = %s/bench-%s.hdf\n' "$((k + 1))" "$run_dir" "${filesystems[$k]}"
        done
        printf 'floppy_speed = 0\nwindow_width = 800\nwindow_height = 600\nwindow_hidden = 1\n'
        printf 'automatic_input_grab = 0\naudio_driver = null\n'
    } >"$cfg"
    local -a command=(fs-uae "$cfg")
    if [[ "$(uname -s)" == Linux ]]; then command=(xvfb-run -a "${command[@]}"); fi
    FSEMU_AUDIO_DRIVER=null "${command[@]}" >"$run_dir/fs-uae.log" 2>&1 &
    pid=$!
    for ((k = 0; k < timeout; k++)); do
        sleep 1
        if [[ -f "$run_dir/system/Results/complete.txt" ]]; then sleep 1; break; fi
        kill -0 "$pid" 2>/dev/null || break
    done
    if kill -0 "$pid" 2>/dev/null; then kill "$pid" 2>/dev/null || true; fi
    wait "$pid" 2>/dev/null || true
    [[ -f "$run_dir/system/Results/complete.txt" ]]
}

n=${#filesystems[@]}
for ((i = 1; i <= count; i++)); do
    run_dir="$project_dir/build/benchmark/$label-$i"
    [[ ! -e "$run_dir" ]] || { printf 'ERROR: %s exists\n' "$run_dir" >&2; exit 1; }
    mkdir -p "$run_dir"
    build_run "$run_dir" $(( (i - 1) % n ))
    if run_emulator "$run_dir" "$timeout"; then
        for fs in "${filesystems[@]}"; do
            if ! grep -q $'^PASS\t1$' "$run_dir/system/Results/$fs.tsv" 2>/dev/null; then
                printf 'FAIL %s: %s did not pass\n' "$run_dir" "$fs"
            fi
        done
    else
        printf 'FAIL %s: no completion marker\n' "$run_dir"
    fi
    rm -f "$run_dir"/bench-*.hdf
done
printf 'Series %s complete.\n' "$label"

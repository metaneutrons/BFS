#!/usr/bin/env bash
# Run the Amiga integration suite against a minimal, checksum-verified AROS system,
# or, when BFS_KICKSTART_ROM names a Kickstart, on that ROM (the optional lane
# described in emulator-test/README.md). The FS-UAE configuration comes from
# fsuae-config.sh, which the trace scenarios and the capture use as well.
set -euo pipefail

script_dir=$(cd "$(dirname "$0")" && pwd)
# shellcheck source=emulator-test/fsuae-config.sh
source "$script_dir/fsuae-config.sh"
project_dir=$(cd "$script_dir/.." && pwd)
build_dir=${BFS_BUILD_DIR:-"$project_dir/build"}
runtime_dir=${BFS_EMULATOR_RUNTIME:-"$build_dir/emulator"}
aros_dir=${BFS_AROS_DIR:-"$runtime_dir/aros"}
handler=${BFS_HANDLER:-"$build_dir/amiga/bfshandler"}
test_binary=${BFS_TEST_BINARY:-"$build_dir/amiga/bfs-test"}
bfs=${BFS_CLI:-"$build_dir/host/bfs"}
guest_cli=${BFS_GUEST_CLI:-}
fixture=${BFS_TEST_HDF:-}
timeout_seconds=${BFS_TEST_TIMEOUT:-1800}
profile=${BFS_TEST_PROFILE:-full}
filter=${BFS_TEST_FILTER:-}
kickstart=${BFS_KICKSTART_ROM:-}

case "$profile" in
    full|quick) ;;
    *) printf 'ERROR: BFS_TEST_PROFILE must be full or quick.\n' >&2; exit 2 ;;
esac

[[ -z "$filter" || "$filter" =~ ^[A-Za-z0-9_-]+(\+[A-Za-z0-9_-]+)*$ ]] || {
    printf 'ERROR: BFS_TEST_FILTER contains unsupported characters.\n' >&2
    exit 2
}

[[ "$timeout_seconds" =~ ^[1-9][0-9]*$ ]] || {
    printf 'ERROR: BFS_TEST_TIMEOUT must be a positive integer.\n' >&2
    exit 2
}

if [[ -n "$kickstart" ]]; then
    [[ -f "$kickstart" ]] || { printf 'ERROR: Kickstart ROM not found: %s\n' "$kickstart" >&2; exit 2; }
    rom_files=("$kickstart")
    FSUAE_KICKSTART=$kickstart
    FSUAE_KICKSTART_EXT=
else
    mkdir -p "$aros_dir"
    (cd "$project_dir" && tools/install-aros-rom.sh "$aros_dir")
    rom_files=("$aros_dir/aros-amiga-m68k-rom.bin" "$aros_dir/aros-amiga-m68k-ext.bin")
    FSUAE_KICKSTART=${rom_files[0]}
    FSUAE_KICKSTART_EXT=${rom_files[1]}
fi

command -v fs-uae >/dev/null 2>&1 || { printf 'ERROR: fs-uae is required.\n' >&2; exit 2; }
[[ -f "$handler" ]] || { printf 'ERROR: handler not found: %s\n' "$handler" >&2; exit 2; }
[[ -f "$test_binary" ]] || {
    printf 'ERROR: integration test binary not found: %s\n' "$test_binary" >&2
    exit 2
}
if [[ -n "$fixture" ]]; then
    [[ -f "$fixture" ]] || { printf 'ERROR: HDF fixture not found: %s\n' "$fixture" >&2; exit 2; }
else
    [[ -x "$bfs" ]] || { printf 'ERROR: bfs not found: %s\n' "$bfs" >&2; exit 2; }
fi

mkdir -p "$runtime_dir"
run_dir=$(mktemp -d "$runtime_dir/run.XXXXXX")
system_dir="$run_dir/system"
hdf="$run_dir/test.hdf"
config="$run_dir/ci-test.fs-uae"
result="$system_dir/bfs-test.result"
emulator_log="$run_dir/fs-uae.log"
printf 'Integration evidence directory: %s\n' "$run_dir"
mkdir -p "$system_dir/C" "$system_dir/L" "$system_dir/S"
cp "$handler" "$system_dir/L/bfshandler"
cp "$test_binary" "$system_dir/C/bfs-test"
cp "$project_dir/tools/bfs-test-cases.def" "$run_dir/test-cases.def"
if [[ -n "$filter" ]]; then
    printf 'C:bfs-test DH1: LOG=SYS:bfs-test.result %s\n' "$filter" \
        > "$system_dir/S/Startup-Sequence"
else
    cp "$script_dir/startup/ci-test" "$system_dir/S/Startup-Sequence"
fi
if [[ "$profile" == quick ]]; then
    if [[ -n "$filter" ]]; then
        printf 'C:bfs-test DH1: LOG=SYS:bfs-test.result %s QUICK\n' "$filter" \
            > "$system_dir/S/Startup-Sequence"
    else
        printf 'C:bfs-test DH1: LOG=SYS:bfs-test.result QUICK\n' \
            > "$system_dir/S/Startup-Sequence"
    fi
fi

if [[ -n "$guest_cli" ]]; then
    cp "$guest_cli" "$system_dir/C/bfs"
    {
        printf 'C:bfs info DH1: >SYS:release-info.txt\n'
        printf 'C:bfs check DH1: >SYS:release-check.txt\n'
        cat "$system_dir/S/Startup-Sequence"
    } > "$run_dir/guest-startup"
    cp "$run_dir/guest-startup" "$system_dir/S/Startup-Sequence"
fi

if [[ -n "$fixture" ]]; then
    cp "$fixture" "$hdf"
else
    dd if=/dev/zero of="$hdf" bs=1M count=32 status=none
    "$bfs" format "$hdf" --label BFSTest --block-size 4096
fi

FSUAE_SYSTEM_DIR=$system_dir
FSUAE_BFS_IMAGE=$hdf
FSUAE_BFS_HANDLER=$system_dir/L/bfshandler
fsuae_write_config "$config"

digest=(shasum -a 256)
if command -v sha256sum >/dev/null 2>&1; then digest=(sha256sum); fi
inputs=("$system_dir/L/bfshandler" "$system_dir/C/bfs-test" "${rom_files[@]}")
if [[ -n "$guest_cli" ]]; then inputs+=("$system_dir/C/bfs"); fi
"${digest[@]}" "${inputs[@]}" | tee "$run_dir/executed.sha256"

printf 'Starting FS-UAE integration test with a %ss timeout.\n' "$timeout_seconds"
fsuae_command "$config"
FSEMU_AUDIO_DRIVER=null python3 "$script_dir/ci_runner.py" \
    --result "$result" --log "$emulator_log" --profile "$profile" \
    --filter "$filter" \
    --timeout "$timeout_seconds" --inventory "$run_dir/test-cases.def" \
    -- "${FSUAE_COMMAND[@]}"

if [[ -n "$guest_cli" ]]; then
    grep -Eq '^Volume: +BFSTest$' "$system_dir/release-info.txt"
    grep -Fxq 'CLEAN' "$system_dir/release-check.txt"
    printf 'Packaged CLI verified BFSTest and reported CLEAN.\n'
fi

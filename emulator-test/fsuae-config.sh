#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
# The one FS-UAE configuration of the BFS emulator tests. ci-test.sh (CI and
# local), the trace scenarios and the real-use capture all source this file, so
# the machine they run is defined once. It is a library: source it, then call
# fsuae_write_config and fsuae_command.
#
# The machine is an A1200 with a 68040 and 8 MiB of fast memory, floppies at full
# speed, no audio. The boot volume is a folder (System) that holds the startup
# sequence; the BFS volume is an image with the handler under test loaded from a
# file. Everything else is a parameter, set in the environment before the call:
#
#   FSUAE_KICKSTART       ROM file (required). The AROS ROM in CI, a Kickstart for
#                         the optional lane and for the capture.
#   FSUAE_KICKSTART_EXT   extended ROM; the AROS ROM needs one, Kickstart does not.
#   FSUAE_SYSTEM_DIR      folder that boots as System (label System, priority 0).
#                         Empty: no boot folder, the machine boots from a floppy.
#   FSUAE_BFS_IMAGE       image of the BFS volume (required).
#   FSUAE_BFS_HANDLER     the handler file to load for it (required).
#   FSUAE_FLOPPIES        space-separated disk images; the first is in df0:, the
#                         next three in df1: to df3:, any more are in the swap list.
#   FSUAE_VISIBLE         1: show the window and take the keyboard and mouse. The
#                         default is a hidden window, for CI.
#   FSUAE_EXTRA           further "key = value" lines, one per line, appended last.
#
# Nothing here reads or writes any file but the one it is given.

fsuae_write_config() {
    local output=${1:?fsuae_write_config OUTPUT}
    : "${FSUAE_KICKSTART:?FSUAE_KICKSTART must name the ROM file}"
    : "${FSUAE_BFS_IMAGE:?FSUAE_BFS_IMAGE must name the BFS volume image}"
    : "${FSUAE_BFS_HANDLER:?FSUAE_BFS_HANDLER must name the handler file}"
    local hidden=1 grab=0 floppy index
    if [[ "${FSUAE_VISIBLE:-0}" == 1 ]]; then hidden=0; grab=1; fi
    {
        cat <<EOF
[fs-uae]
amiga_model = A1200
chip_memory = 2048
fast_memory = 8192
cpu = 68040
uae_cpu_speed = max
uae_cpu_24bit_addressing = false
kickstart_file = $FSUAE_KICKSTART
EOF
        if [[ -n "${FSUAE_KICKSTART_EXT:-}" ]]; then
            printf 'kickstart_ext_file = %s\n' "$FSUAE_KICKSTART_EXT"
        fi
        local bfs_drive=0
        if [[ -n "${FSUAE_SYSTEM_DIR:-}" ]]; then
            printf 'hard_drive_0 = %s\nhard_drive_0_label = System\nhard_drive_0_priority = 0\n' \
                "$FSUAE_SYSTEM_DIR"
            bfs_drive=1
        fi
        printf 'hard_drive_%s = %s\nhard_drive_%s_file_system = %s\n' \
            "$bfs_drive" "$FSUAE_BFS_IMAGE" "$bfs_drive" "$FSUAE_BFS_HANDLER"
        index=0
        # shellcheck disable=SC2086 # FSUAE_FLOPPIES is a list of words by definition
        for floppy in ${FSUAE_FLOPPIES:-}; do
            if (( index < 4 )); then
                printf 'floppy_drive_%s = %s\n' "$index" "$floppy"
            fi
            printf 'floppy_image_%s = %s\n' "$index" "$floppy"
            index=$((index + 1))
        done
        cat <<EOF
floppy_speed = 0
audio_driver = null
window_hidden = $hidden
automatic_input_grab = $grab
EOF
        if [[ -n "${FSUAE_EXTRA:-}" ]]; then
            printf '%s\n' "$FSUAE_EXTRA"
        fi
    } > "$output"
}

# fsuae_command CONFIG: sets the array FSUAE_COMMAND to the command line that
# starts the emulator on CONFIG. On Linux a hidden run needs a virtual display.
fsuae_command() {
    local config=${1:?fsuae_command CONFIG}
    local fsuae
    fsuae=$(command -v fs-uae) || { printf 'ERROR: fs-uae is required.\n' >&2; return 2; }
    FSUAE_COMMAND=("$fsuae" "$config")
    if [[ "$(uname -s)" == Linux && "${FSUAE_VISIBLE:-0}" != 1 ]]; then
        command -v xvfb-run >/dev/null 2>&1 || {
            printf 'ERROR: xvfb-run is required on Linux.\n' >&2
            return 2
        }
        FSUAE_COMMAND=(xvfb-run -a "${FSUAE_COMMAND[@]}")
    fi
}

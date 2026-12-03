#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
# Refuse a directory that holds, or may hold, a licensed Amiga file. Run it on every
# path that a workflow uploads as an artifact: the Kickstart lane downloads a ROM
# from the private bucket and nothing of that may leave the runner.
#
#   check-no-licensed-files.sh DIR...
#
# A file fails if its SHA-256 is one of tools/amiga-assets.pins, if it starts like a
# Kickstart ROM image (the words 0x1114 or 0x1111 followed by 0x4EF9), or if it has
# the size of a standard floppy image (901,120 bytes). A missing directory passes: an
# upload step that has nothing to upload is not this guard's business.
set -euo pipefail

script_dir=$(cd "$(dirname "$0")" && pwd)
pins=${BFS_ASSETS_PINS:-"$script_dir/amiga-assets.pins"}
digest=(shasum -a 256)
if command -v sha256sum >/dev/null 2>&1; then digest=(sha256sum); fi

pinned=" "
if [[ -f "$pins" ]]; then
    while read -r sha _; do
        [[ "$sha" =~ ^[0-9a-f]{64}$ ]] && pinned+="$sha "
    done < <(grep -v '^[[:space:]]*#' "$pins")
fi

status=0
for dir in "$@"; do
    [[ -d "$dir" ]] || continue
    while IFS= read -r -d '' file; do
        reason=
        size=$(wc -c < "$file" | tr -d ' ')
        if [[ "$size" == 901120 ]]; then
            reason='the size of a floppy disk image'
        elif [[ "$size" -ge 4 ]]; then
            case $(head -c 4 "$file" | od -An -tx1 | tr -d ' \n') in
                11144ef9|11114ef9) reason='starts like a Kickstart ROM image' ;;
            esac
        fi
        if [[ -z "$reason" ]]; then
            sha=$("${digest[@]}" "$file" | cut -d' ' -f1)
            [[ "$pinned" == *" $sha "* ]] && reason='has the SHA-256 of a pinned licensed file'
        fi
        if [[ -n "$reason" ]]; then
            printf 'ERROR: %s %s; it must not be uploaded.\n' "$file" "$reason" >&2
            status=1
        fi
    done < <(find "$dir" -type f -print0)
done
exit "$status"

#!/usr/bin/env bash
# Fetch the third-party m68k filesystems for emulator-test/fs-matrix.sh from
# Aminet, check the archives against pinned SHA-256 digests and place the
# handlers in emulator-test/.cache (not committed).
#   SmartFilesystem 1.279 (disk/misc/SFS.lha)
#   fat95 3.18            (disk/misc/fat95.lha)
# Needs curl and an LHA extractor (lha, see tools/install-lha.sh).
set -euo pipefail

project_dir=$(cd "$(dirname "$0")/.." && pwd)
cache=${1:-$project_dir/emulator-test/.cache}
command -v lha >/dev/null || { printf 'ERROR: lha not found (tools/install-lha.sh)\n' >&2; exit 2; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$cache"

# fetch NAME SHA256 MEMBER TARGET [MEMBER TARGET...]
fetch() {
    local archive="$tmp/$1.lha" digest
    curl --fail --silent --show-error --location --retry 3 \
        -o "$archive" "https://aminet.net/disk/misc/$1.lha"
    if command -v sha256sum >/dev/null; then
        digest=$(sha256sum "$archive" | cut -d' ' -f1)
    else
        digest=$(shasum -a 256 "$archive" | cut -d' ' -f1)
    fi
    [[ "$digest" == "$2" ]] || {
        printf 'ERROR: %s.lha digest %s, expected %s\n' "$1" "$digest" "$2" >&2
        exit 1
    }
    mkdir "$tmp/$1"
    local name=$1
    shift 2
    while (($#)); do
        (cd "$tmp/$name" && lha xq "$archive" "$1")
        install -m 0644 "$tmp/$name/$1" "$cache/$2"
        printf '%s -> %s\n' "$name.lha" "$cache/$2"
        shift 2
    done
}

fetch SFS e6c4c3aee7bac96c7e6edded162fda8b5f9d9abf9680112b5028c5cf96b47d92 \
    Smartfilesystem/AmigaOS3.x/L/SmartFilesystem SmartFilesystem
fetch fat95 2fc476ada2ee8f1bc231d49c751bc59acb8de638dede6dc07f64924497431788 \
    fat95/l/fat95 fat95

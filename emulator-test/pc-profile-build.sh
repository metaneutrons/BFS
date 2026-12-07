#!/usr/bin/env bash
# Build the m68k handler object by object for tools/pc-profile-report.py.
# Usage: pc-profile-build.sh OUT_DIR [EXTRA_CFLAGS...]
# Writes OUT_DIR/bfshandler (stripped, for the image), OUT_DIR/bfshandler.map
# (link map, the report's symbol source) and the objects the map names. The
# hunk output keeps no static functions; the map and the objects' own symbol
# tables restore them. With no EXTRA_CFLAGS the code is the one `make amiga`
# builds, which the script checks. Extra flags such as -fno-inline-small-functions
# give a diagnostic variant whose profile splits inlined callers.
set -euo pipefail
script_dir=$(cd "$(dirname "$0")" && pwd)
project_dir=$(cd "$script_dir/.." && pwd)
[[ $# -ge 1 ]] || { printf 'Usage: %s OUT_DIR [EXTRA_CFLAGS...]\n' "$0" >&2; exit 2; }
out_dir=$1
shift
cd "$project_dir"
mkdir -p "$out_dir"

# make 3.81 (macOS) has no --eval, so the print rule comes as a second makefile.
# The single quotes are deliberate: make, not the shell, expands $(VAR).
# shellcheck disable=SC2016
query() {
    make -s --no-print-directory -f Makefile \
        -f <(printf 'pcp-print:\n\t@echo $(%s)\n' "$1") pcp-print
}
cc=$(query AMIGA_CC)
read -r -a srcs <<<"$(query AMIGA_SRCS)"
read -r -a cflags <<<"$(query AMIGA_CFLAGS)"
read -r -a ldflags <<<"$(query AMIGA_LDFLAGS)" # the amiga rule spells the same flags out
cflags+=("$@")

objs=()
for src in "${srcs[@]}"; do
    obj="$out_dir/$(basename "${src%.*}").o"
    "$cc" "${cflags[@]}" -c -o "$obj" "$src"
    # The assembly says which code section (.text, .text.unlikely) holds each
    # function; the object's symbol table does not.
    if [[ $src == *.c ]]; then "$cc" "${cflags[@]}" -S -o "${obj%.o}.s" "$src"; fi
    objs+=("$obj")
done
stripped=()
for flag in "${ldflags[@]}"; do [[ $flag == -s ]] || stripped+=("$flag"); done
"$cc" "${cflags[@]}" -o "$out_dir/bfshandler" "${objs[@]}" "${stripped[@]}" -s \
    -Wl,-Map,"$out_dir/bfshandler.map"

if [[ $# -eq 0 ]]; then
    make -s amiga >/dev/null
    text() { m68k-amigaos-objdump -s -j .text "$1" | tail -n +5 | shasum; }
    [[ "$(text "$out_dir/bfshandler")" == "$(text build/amiga/bfshandler)" ]] ||
        { printf 'ERROR: object build differs from make amiga\n' >&2; exit 1; }
fi
printf '%s\n' "$out_dir/bfshandler"

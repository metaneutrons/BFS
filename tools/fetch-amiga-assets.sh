#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
# Download licensed Amiga files (a Kickstart ROM, Workbench disks) from the private
# S3-compatible bucket and verify each against the SHA-256 in tools/amiga-assets.pins.
# The repository holds no such file; see emulator-test/README.md, "Licensed files".
#
#   fetch-amiga-assets.sh --check          exit 0 if the bucket is configured, 3 if not
#   fetch-amiga-assets.sh DEST [NAME...]   fetch the named files (default: all pinned)
#
# The access data comes from the environment and is never printed:
#   BFS_ASSETS_S3_ENDPOINT           https URL of the endpoint, for example
#                                    https://<account id>.r2.cloudflarestorage.com
#   BFS_ASSETS_S3_BUCKET             bucket name
#   BFS_ASSETS_S3_ACCESS_KEY_ID      a key that may only read (GET) this bucket
#   BFS_ASSETS_S3_SECRET_ACCESS_KEY
#   BFS_ASSETS_S3_REGION             optional; default: the first label of the endpoint
#                                    host (fsn1 for fsn1.your-objectstorage.com); Cloudflare R2
#                                    signs with the region auto, set it there
# Exit codes: 0 done, 1 download or verification failed, 2 usage, 3 not configured.
#
# The transport is curl with --aws-sigv4 (curl 7.86 or newer). The integrity guard is
# the pinned hash, not the transport: a file with another hash is deleted and the
# script fails. Files go to DEST only; nothing else is written.
set -euo pipefail

script_dir=$(cd "$(dirname "$0")" && pwd)
pins=${BFS_ASSETS_PINS:-"$script_dir/amiga-assets.pins"}
required=(BFS_ASSETS_S3_ENDPOINT BFS_ASSETS_S3_BUCKET BFS_ASSETS_S3_ACCESS_KEY_ID
          BFS_ASSETS_S3_SECRET_ACCESS_KEY)

missing=()
for name in "${required[@]}"; do
    [[ -n "${!name:-}" ]] || missing+=("$name")
done

if [[ ${1:-} == --check ]]; then
    if ((${#missing[@]})); then
        printf 'The asset bucket is not configured; unset or empty: %s\n' "${missing[*]}"
        exit 3
    fi
    printf 'The asset bucket is configured.\n'
    exit 0
fi

dest=${1:?Usage: fetch-amiga-assets.sh --check | DEST [NAME...]}
shift
if ((${#missing[@]})); then
    printf 'ERROR: the asset bucket is not configured; unset or empty: %s\n' "${missing[*]}" >&2
    exit 3
fi
[[ -f "$pins" ]] || { printf 'ERROR: pins file not found: %s\n' "$pins" >&2; exit 2; }

endpoint=${BFS_ASSETS_S3_ENDPOINT%/}
case $endpoint in
    https://*) ;;
    http://*) [[ ${BFS_ASSETS_ALLOW_HTTP:-0} == 1 ]] || {
        printf 'ERROR: the endpoint must be an https URL.\n' >&2; exit 2; } ;;
    *) printf 'ERROR: the endpoint must be an https URL.\n' >&2; exit 2 ;;
esac
region=${BFS_ASSETS_S3_REGION:-}
if [[ -z "$region" ]]; then
    host=${endpoint#*://}
    region=${host%%[.:/]*}
fi

proto='=https'
[[ ${BFS_ASSETS_ALLOW_HTTP:-0} == 1 ]] && proto='=https,http'

digest=(shasum -a 256)
if command -v sha256sum >/dev/null 2>&1; then digest=(sha256sum); fi

mkdir -p "$dest"
names=("$@")
if ((${#names[@]} == 0)); then
    while read -r _ _ name; do
        [[ -n "$name" ]] && names+=("$name")
    done < <(grep -v '^[[:space:]]*#' "$pins" | grep -v '^[[:space:]]*$')
fi

for name in "${names[@]}"; do
    [[ "$name" =~ ^[A-Za-z0-9._-]+$ ]] || { printf 'ERROR: unsupported file name: %s\n' "$name" >&2; exit 2; }
    line=$(grep -v '^[[:space:]]*#' "$pins" | awk -v n="$name" '$3 == n { print; exit }')
    [[ -n "$line" ]] || { printf 'ERROR: %s is not in %s\n' "$name" "$pins" >&2; exit 2; }
    read -r sha key _ <<<"$line"
    [[ "$sha" =~ ^[0-9a-f]{64}$ && "$key" =~ ^[A-Za-z0-9._/-]+$ ]] || {
        printf 'ERROR: malformed pin for %s\n' "$name" >&2; exit 2; }
    target=$dest/$name
    if [[ -f "$target" ]] && [[ "$("${digest[@]}" "$target" | cut -d' ' -f1)" == "$sha" ]]; then
        printf '%s is already here and verified.\n' "$name"
        continue
    fi
    partial=$target.partial
    rm -f "$partial"
    # The credentials go to curl on its standard input, not on its command line.
    if ! printf 'user = "%s:%s"\n' "$BFS_ASSETS_S3_ACCESS_KEY_ID" "$BFS_ASSETS_S3_SECRET_ACCESS_KEY" |
        curl --silent --show-error --fail --retry 3 --connect-timeout 20 --max-time 900 \
            --proto "$proto" \
            --aws-sigv4 "aws:amz:$region:s3" --config - \
            -H 'x-amz-content-sha256: UNSIGNED-PAYLOAD' \
            --output "$partial" "$endpoint/$BFS_ASSETS_S3_BUCKET/$key"; then
        rm -f "$partial"
        printf 'ERROR: the download of %s failed.\n' "$name" >&2
        exit 1
    fi
    actual=$("${digest[@]}" "$partial" | cut -d' ' -f1)
    if [[ "$actual" != "$sha" ]]; then
        rm -f "$partial"
        printf 'ERROR: %s does not have the pinned SHA-256 and was deleted.\n' "$name" >&2
        exit 1
    fi
    mv "$partial" "$target"
    printf 'Fetched and verified %s.\n' "$name"
done

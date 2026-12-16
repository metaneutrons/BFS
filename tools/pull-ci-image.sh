#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
# Print only the successfully pulled reference for docker run/create.
set -euo pipefail

image=${1:?expected a digest-pinned Docker Hub image}
if [[ ! $image =~ ^[a-z0-9_-]+/[a-z0-9_.-]+@sha256:[0-9a-f]{64}$ ]]; then
    echo "Expected namespace/image@sha256:<digest>" >&2
    exit 2
fi
for ref in "$image" "mirror.gcr.io/$image"; do
    if docker pull "$ref" >&2; then
        printf '%s\n' "$ref"
        exit 0
    fi
done
echo "Cannot pull $image from Docker Hub or its mirror" >&2
exit 1

#!/usr/bin/env bash
# SPDX-License-Identifier: MPL-2.0
set -euo pipefail

# Every job must have succeeded, with one exception that is intended: the optional
# Kickstart lane may also be skipped. It is skipped when its job condition says so
# (a fork), and it succeeds without running when the asset bucket is not configured
# (the job tells so in its summary). A failed or cancelled lane still fails the gate.
jq -e '
    keys == ["commit-hygiene", "coverage", "fault-corruption-qualification", "fuse-conformance",
             "host-tests", "integration-test", "kickstart-lane", "linux-build", "morphos-build",
             "quality", "sanitizers", "static-analysis"] and
    all(to_entries[]; (.key == "kickstart-lane" and (.value.result == "success" or .value.result == "skipped")) or
                      .value.result == "success")
' <<< "${NEEDS:?NEEDS must contain the complete GitHub job result object}"

#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# Whether CI passed for the commit that is tagged (docs/adr/0009, section 7). Reads on the standard
# input the answer of `GET /repos/{owner}/{repo}/actions/runs?head_sha=<sha>` and succeeds only if
# there is a run of the workflow named "CI" for that commit that finished with `success`. A release
# does not rebuild and retest everything the CI does: it refuses a commit the CI has not passed.
#
#   gh api "repos/$GITHUB_REPOSITORY/actions/runs?head_sha=$SHA&per_page=100" | scripts/release-ci-status.sh SHA

set -euo pipefail

sha=${1:?usage: release-ci-status.sh SHA < runs.json}
command -v jq >/dev/null || { echo "release-ci-status: jq is needed" >&2; exit 2; }

runs=$(cat)
passed=$(jq --arg sha "$sha" '[.workflow_runs[]? | select(.name == "CI" and .head_sha == $sha and .status == "completed" and .conclusion == "success")] | length' <<<"$runs") || {
    echo "release-ci-status: the answer is not JSON" >&2
    exit 1
}
if [ "${passed:-0}" -ge 1 ]; then
    echo "release-ci-status: CI passed for $sha"
    exit 0
fi
echo "release-ci-status: no run of CI that passed for $sha:" >&2
jq -r --arg sha "$sha" '.workflow_runs[]? | select(.head_sha == $sha) | "  \(.name): \(.status) \(.conclusion // "-")"' <<<"$runs" >&2 || true
exit 1

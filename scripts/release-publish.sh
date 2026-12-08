#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# What the release workflow does with the files once they are made (docs/adr/0009, section 7): if
# the tag has no release, creates it, with the notes and the files; if it has one (the web of GitHub
# makes the tag and the release together, so a release made by hand is already there when the workflow
# gets here), adds the files to it. It never replaces: a file that the release already has is an error,
# and so is a tag that does not exist. At the end it asks the release which files it has and fails if
# one of ours is not there, so that "it ran" is never mistaken for "it is complete".
#
#   scripts/release-publish.sh [--dry-run] TAG DIR NOTES
#
#   DIR    the files of the release: the packages and SHA256SUMS (scripts/release-checksums.sh)
#   NOTES  the text of the release (scripts/release-notes.sh), used only when the release is created
#
# --dry-run asks whether the release exists and says what it would do, and does not change anything.
#
#   GITHUB_REPOSITORY   owner/name (set by GitHub Actions)
#   GH_TOKEN            the token that gh uses (GitHub Actions: ${{ github.token }})

set -euo pipefail

dry_run=0
if [ "${1:-}" = "--dry-run" ]; then
    dry_run=1
    shift
fi
tag=${1:?usage: release-publish.sh [--dry-run] TAG DIR NOTES}
dir=${2:?usage: release-publish.sh [--dry-run] TAG DIR NOTES}
notes=${3:?usage: release-publish.sh [--dry-run] TAG DIR NOTES}
repo=${GITHUB_REPOSITORY:-}

die() {
    echo "release-publish: $*" >&2
    exit "${2:-1}"
}

[ -n "$repo" ] || die "GITHUB_REPOSITORY (owner/name) is not set" 2
case "$tag" in
    v[0-9]*.[0-9]*.[0-9]*) ;;
    *) die "'$tag' is not a tag of a release (vX.Y.Z)" 2 ;;
esac
[ -s "$notes" ] || die "$notes is missing or empty" 2
[ -d "$dir" ] || die "$dir is not a directory" 2
[ -f "$dir/SHA256SUMS" ] || die "$dir has no SHA256SUMS (scripts/release-checksums.sh makes it)" 2

shopt -s nullglob
files=("$dir"/*)
names=()
for file in "${files[@]}"; do
    [ -f "$file" ] || die "$file is not a file" 2
    names+=("$(basename "$file")")
done
[ "${#files[@]}" -ge 2 ] || die "$dir has nothing but SHA256SUMS" 2

# Does the tag have a release? A 404 is "no"; any other failure is not an answer, and it is not
# turned into "no" (that would create a second release, or fail with a message that says something else).
set +e
answer=$(gh api "repos/$repo/releases/tags/$tag" 2>&1)
status=$?
set -e
if [ "$status" -eq 0 ]; then
    exists=1
elif grep -q -e 'HTTP 404' -e '"status": *"404"' <<<"$answer"; then
    exists=0
else
    die "could not ask whether $tag has a release: $answer"
fi

if [ "$exists" -eq 1 ]; then
    echo "release-publish: $tag has a release already: its text is not touched, the ${#files[@]} files are added to it, and none is replaced"
    if [ "$dry_run" -eq 1 ]; then
        printf 'release-publish: (dry run) would add: %s\n' "${names[*]}"
        exit 0
    fi
    gh release upload "$tag" "${files[@]}" --repo "$repo"
else
    echo "release-publish: $tag has no release: it is created, with the text and the ${#files[@]} files"
    if [ "$dry_run" -eq 1 ]; then
        printf 'release-publish: (dry run) would create it with: %s\n' "${names[*]}"
        exit 0
    fi
    gh release create "$tag" "${files[@]}" --repo "$repo" \
        --verify-tag \
        --title "webhmi-arm-rt ${tag#v}" \
        --notes-file "$notes"
fi

# What the release has now, from the release and not from what was just asked of it.
present=$(gh api "repos/$repo/releases/tags/$tag" --jq '.assets[].name')
missing=0
for name in "${names[@]}"; do
    if ! grep -qxF -- "$name" <<<"$present"; then
        echo "release-publish: $name is not in the release of $tag" >&2
        missing=1
    fi
done
[ "$missing" -eq 0 ] || exit 1
echo "release-publish: the release of $tag has its ${#names[@]} files"

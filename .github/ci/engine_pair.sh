#!/bin/bash
# GitHub-hosted comparison job. HEAD is the selected commit, even if the
# push that started this run ends at a later commit.
set -euo pipefail
job=$1
case "$job" in
gcc | clang) groups="linux tests"; build=build ;;
windows) groups=windows; build=build-win ;;
*) echo "Unknown engine build: $1" >&2; exit 2 ;;
esac

base=$(git rev-parse HEAD^)
change=$(git rev-parse HEAD)
name=$(launcher/images.sh get "$groups")
image=$(docker image inspect --format '{{.Id}}' "$name")
echo "$job: $base -> $change, image $image" | tee -a "$GITHUB_STEP_SUMMARY"
pair=$(mktemp -d "$RUNNER_TEMP/engine-pair.XXXXXXXX")
trap 'rm -rf -- "$pair"' EXIT

# Export only committed sources. Both containers see the same paths, use
# the same release commands and start with an empty /work. Only the engine
# build trees come back to the runner, for comparison and diagnostics.
build_revision() {
    local revision=$1 side=$2
    mkdir "$pair/$side-src" "$pair/$side"
    git archive "$revision" | tar -xf - -C "$pair/$side-src"
    docker run --rm -v "$pair/$side-src:/src:ro" -w /src \
        -v "$PWD/.github/ci/engine.sh:/engine.sh:ro" -e PYTHONDONTWRITEBYTECODE=1 \
        "$image" bash -ec 'bash /engine.sh "$1" >&2; tar -C "/work/$2" -cf - .' \
        bash "$job" "$build" | tar -xf - -C "$pair/$side"
}

build_revision "$base" old
build_revision "$change" new
if ! python3 .github/ci/engine_bytes.py "$pair/old" "$pair/new" | tee -a "$GITHUB_STEP_SUMMARY"; then
    # The move report can explain a difference but cannot waive one.
    python3 tools/compare_engines.py "$pair/old" "$pair/new"
    exit 1
fi

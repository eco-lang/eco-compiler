#!/usr/bin/env bash
# EXPERIMENTAL: build the eco-jvm bundles (.deb, .tar.gz, .zip) into ./dist, beside the standard
# bundles (their names start eco-jvm, so they do not clash): the static musl eco with JVM (.jar)
# output, from docker/jvm-build.Dockerfile (plans/jvm-static-bundle.md).
#
# Ad hoc only: CI and docker/build-dist.sh (the standard bundle) never run this. It keeps its own
# build counter, .build-number-jvm, so the standard builds' numbers do not move.
#
# The version is <version.txt>~b<N>.g<hash>, plus .dirty when tracked files differ from HEAD, as
# docker/build-dist.sh makes it. N comes from BUILD_NUMBER when set, otherwise from .build-number-jvm,
# which this script increments.
#
# This exports the bundle stage only. To run every smoke test as well (the Alpine checks and the
# glibc-host stage), build the whole file:
#   docker build -f docker/jvm-build.Dockerfile --build-arg LLVM_IMAGE="$(scripts/deps.sh artifact alpine)" .
#
# Run from anywhere; extra arguments are passed on to docker build.
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"

base=$(tr -d '[:space:]' < version.txt)

if [ -n "${BUILD_NUMBER:-}" ]; then
    n=$BUILD_NUMBER
else
    counter=.build-number-jvm
    n=$(( $(cat "$counter" 2>/dev/null || echo 0) + 1 ))
    echo "$n" > "$counter"
fi

# .git is excluded from the Docker build context, so the hash is computed here.
hash=$(git rev-parse --short=12 HEAD)
git diff --quiet HEAD -- || hash="$hash.dirty"

version="${base}~b${n}.g${hash}"
echo "Building eco-jvm $version"

docker build -f docker/jvm-build.Dockerfile --target eco-jvm-bundle \
    --build-arg LLVM_IMAGE="$(scripts/deps.sh artifact alpine)" \
    --build-arg ECO_VERSION="$version" -o ./dist "$@" .

echo "Built eco-jvm $version into ./dist"

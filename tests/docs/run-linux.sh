#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."

# Use the same browser builds and fonts for local and CI screenshots.
docker run --rm --init --platform linux/amd64 --shm-size=1g --network=none \
    -e CI -v "$PWD/docs/site:/work/docs/site:ro" -v "$PWD/tests/docs:/work/tests/docs" \
    -w /work/tests/docs mcr.microsoft.com/playwright:v1.66.1-noble npm test -- "$@"

#!/usr/bin/env bash
# Usage: scripts/test.sh [debug|release]   (default: debug, i.e. with sanitizers)
# Builds, then runs every unit test through ctest.
set -euo pipefail

type="${1:-debug}"
root="$(cd "$(dirname "$0")/.." && pwd)"

"$root/scripts/build.sh" "$type"
ctest --test-dir "$root/build/$type" --output-on-failure

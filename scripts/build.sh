#!/usr/bin/env bash
# Usage: scripts/build.sh [release|debug]   (default: release)
# Configures and builds into build/<type>.
set -euo pipefail

type="${1:-release}"
case "$type" in
  release) cmake_type=Release ;;
  debug)   cmake_type=Debug ;;
  *) echo "usage: $0 [release|debug]" >&2; exit 1 ;;
esac

root="$(cd "$(dirname "$0")/.." && pwd)"
build_dir="$root/build/$type"

cmake -S "$root" -B "$build_dir" -DCMAKE_BUILD_TYPE="$cmake_type"
cmake --build "$build_dir" -j "$(nproc)"

#!/usr/bin/env bash
# Download a NASDAQ TotalView-ITCH 5.0 sample day into data/ and decompress it.
#
# Usage: scripts/download_sample.sh [FILE]
#   FILE defaults to 12302019.NASDAQ_ITCH50.gz (smallest full day: ~3.5 GB
#   compressed, roughly 2-3x that uncompressed). Other names: see
#   https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/
#
# Safe to re-run: the download resumes (-C -), and finished steps are skipped.
# data/ is gitignored: never commit these files.
set -euo pipefail

file="${1:-12302019.NASDAQ_ITCH50.gz}"
base_url="https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH"

root="$(cd "$(dirname "$0")/.." && pwd)"
data_dir="$root/data"
gz_path="$data_dir/$file"
out_path="${gz_path%.gz}"

mkdir -p "$data_dir"

if [[ -f "$out_path" ]]; then
  echo "Already decompressed: $out_path"
  exit 0
fi

echo "Downloading $file ..."
# --fail: treat HTTP errors as errors instead of saving the error page.
# -C -:   resume from however many bytes are already on disk.
# NASDAQ's server sometimes resets long transfers, so retry (each retry resumes).
for attempt in 1 2 3 4 5 6 7 8 9 10; do
  if curl --fail --location -C - --output "$gz_path" "$base_url/$file"; then
    break
  fi
  if [[ "$attempt" == 10 ]]; then
    echo "error: download failed after $attempt attempts" >&2
    exit 1
  fi
  echo "Download interrupted (attempt $attempt), resuming in 5 s ..." >&2
  sleep 5
done

# A gzip file always starts with the magic bytes 1f 8b. This catches an HTML
# error page saved under the .gz name.
magic="$(head -c 2 "$gz_path" | od -An -tx1 | tr -d ' \n')"
if [[ "$magic" != "1f8b" ]]; then
  echo "error: $gz_path is not a gzip file (got magic '$magic')" >&2
  exit 1
fi

echo "Decompressing (gzip verifies its CRC32 while doing this) ..."
# Decompress to a temp name and rename at the end, so an interrupted run never
# leaves a truncated file that looks complete.
gunzip --stdout "$gz_path" > "$out_path.partial"
mv "$out_path.partial" "$out_path"
rm "$gz_path"

ls -lh "$out_path"

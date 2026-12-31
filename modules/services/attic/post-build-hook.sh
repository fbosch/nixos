#!/usr/bin/env bash
set -eu

queue_dir="@queueDir@"

if [ -z "${OUT_PATHS:-}" ]; then
  exit 0
fi

umask 0027
mkdir -p "$queue_dir"
queue_file="$(mktemp "$queue_dir/.pending.XXXXXXXXXX")"
trap 'rm -f -- "$queue_file"' EXIT
printf '%s\n' "$OUT_PATHS" >"$queue_file"
# The hook runs as root; the DynamicUser reads through its private StateDirectory.
chmod 0644 "$queue_file"
mv "$queue_file" "$queue_dir/build-${queue_file##*.}.paths"

exit 0

#!/usr/bin/env bash
set -eu

attic_cli="@atticClient@/bin/attic"
cache_name="@cacheName@"
endpoint="@endpoint@"
queue_dir="@queueDir@"
token_file="${CREDENTIALS_DIRECTORY:?}/attic-admin-token"

# The startup target also starts us once to initialize the private directory.
shopt -s nullglob
queue=("$queue_dir"/build-*.paths)
if ((${#queue[@]} == 0)); then
  exit 0
fi

mkdir -p "$XDG_CONFIG_HOME"
if ! "$attic_cli" login --set-default rvn "$endpoint" "$(cat "$token_file")" >/dev/null 2>&1; then
  echo "attic upload worker: login failed" >&2
  exit 1
fi

# Leave each entry in place until success. systemd rechecks the path after exit.
while ((${#queue[@]})); do
  for queue_file in "${queue[@]}"; do
    "$attic_cli" push "$cache_name" --jobs 1 --stdin <"$queue_file"
    rm -- "$queue_file"
  done
  queue=("$queue_dir"/build-*.paths)
done

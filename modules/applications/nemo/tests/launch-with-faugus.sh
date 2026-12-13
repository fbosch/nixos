#!/usr/bin/env bash
set -euo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
launcher="$script_dir/../scripts/launch-with-faugus.sh"
root="$(mktemp -d)"
trap 'rm -rf -- "$root"' EXIT

export HOME="$root/home"
export XDG_CONFIG_HOME="$HOME/.config" XDG_DATA_HOME="$HOME/.local/share"
export XDG_STATE_HOME="$HOME/.local/state" XDG_RUNTIME_DIR="$root/run"
export TEST_LOG="$root/calls"
export TEST_SELECTION="GE-Proton Latest (default)"
export PATH="$root/bin:$PATH"
mkdir -p "$root/bin" "$XDG_CONFIG_HOME/faugus-launcher" "$root/game files"
printf '{"default-prefix":"%s"}\n' "$HOME/Custom Prefix" >"$XDG_CONFIG_HOME/faugus-launcher/config.json"

cat >"$root/bin/zenity" <<'EOF'
#!/usr/bin/env bash
[[ $1 == --list ]]
cat >/dev/null
printf '%s\n' "$TEST_SELECTION"
EOF
cat >"$root/bin/faugus-launcher" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
[[ $1 == --run ]]
eval "set -- $2"
while [[ $1 =~ ^[A-Z_]+= ]]; do
  export "$1"
  shift
done
exec "$@"
EOF
cat >"$root/bin/umu-run" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
printf '%s|%s|%s|%s\n' "$GAMEID" "$WINEPREFIX" "${PROTONPATH:-}" "$*" >>"$TEST_LOG"
EOF
chmod +x -- "$root/bin/"*

exe="$root/game files/Test Game.exe"
sh="$root/game files/Test Script.sh"
touch -- "$exe"
cat >"$sh" <<'EOF'
printf 'shell\n' >>"$TEST_LOG"
EOF
prefix="$HOME/Custom Prefix/nemo-shared/ge-proton-latest-default"
play="default|$prefix|Proton-GE Latest|$exe"

assert_calls() {
  diff -u <(printf '%s\n' "$@") "$TEST_LOG"
  : >"$TEST_LOG"
}

bash "$launcher" "$exe"
assert_calls "$play"
pinned_runner="GE-Proton11-11-x86_64"
pinned_prefix="$HOME/Custom Prefix/nemo-shared/ge-proton11-11-x86_64"
TEST_SELECTION="$pinned_runner" bash "$launcher" "$exe"
assert_calls "default|$pinned_prefix|$pinned_runner|$exe"

umu_prefix="$HOME/Custom Prefix/nemo-shared/umu-proton-latest"
TEST_SELECTION="UMU-Proton Latest" bash "$launcher" "$exe"
assert_calls "default|$umu_prefix||$exe"
bash "$launcher" "$sh"
assert_calls shell

#!/usr/bin/env bash
set -euo pipefail

readonly gamemode_destination="com.feralinteractive.GameMode"
readonly gamemode_path="/com/feralinteractive/GameMode"
readonly budget=$((12 * 1024 * 1024 * 1024))
readonly state="${RUNTIME_DIRECTORY:?}"
declare -a manager=()
declare -A wanted=()
shopt -s nullglob

protect() {
  local unit=$1 previous
  [[ ! -f $state/$unit ]] || return 0
  previous=$(systemctl "${manager[@]}" show --property=MemoryLow --value -- "$unit") || return 1
  [[ $previous == infinity ]] && return 0
  [[ $previous =~ ^[0-9]+$ ]] || return 1
  (( previous < budget )) || return 0

  # ExecStopPost must also be able to undo a partially applied policy.
  printf '%s\n' "$previous" >"$state/$unit" || return 1
  local -a properties=("MemoryLow=$budget")
  if [[ $unit == *.scope ]]; then
    properties+=(CPUWeight=900 IOWeight=900)
  fi
  systemctl "${manager[@]}" set-property --runtime -- "$unit" "${properties[@]}"
}

restore_unused() {
  local file unit previous failed=0
  for file in "$state"/*; do
    unit=${file##*/}
    [[ -z ${wanted[$unit]:-} ]] || continue
    # Transient scopes can disappear before GameUnregistered arrives.
    if [[ $unit == *.scope ]] && ! systemctl --user is-active --quiet -- "$unit"; then
      rm -f -- "$file"
      continue
    fi
    read -r previous <"$file"
    if systemctl "${manager[@]}" set-property --runtime -- "$unit" "MemoryLow=$previous"; then
      rm -f -- "$file"
    else
      failed=1
    fi
  done
  return "$failed"
}

is_transient_helper() {
  local pid="$1"
  local executable

  executable="$(readlink -f "/proc/$pid/exe" 2>/dev/null || true)"
  case "${executable##*/}" in
  collect2 | coreutils | i386-linux-gnu-inspect-library | ld | ld.bfd | objdump | x86_64-linux-gnu-inspect-library)
    return 0
    ;;
  esac

  return 1
}

collect_game() {
  local pid=$1 cgroup unit
  local -a units
  [[ $pid =~ ^[0-9]+$ ]] || return 0
  is_transient_helper "$pid" && return 0
  cgroup=$(sed -n 's/^0:://p' "/proc/$pid/cgroup" 2>/dev/null) || return 0
  [[ $cgroup == "$user_root"* ]] || return 0
  IFS=/ read -ra units <<<"${cgroup#"$user_root"}"
  for unit in "${units[@]}"; do
    case $unit in
      *.slice) ;;
      *.scope) break ;;
      *) return 0 ;;
    esac
  done
  [[ ${unit:-} == *.scope ]] || return 0
  for unit in "${units[@]}"; do
    wanted["$unit"]=1
    [[ $unit != *.scope ]] || break
  done
}

reconcile() {
  local games pid unit
  wanted=()
  # Recompute the union: several registered clients can share a scope or slice.
  games=$(busctl --user --json=short call "$gamemode_destination" "$gamemode_path" \
    "$gamemode_destination" ListGames | jq -r '.data[0][][0]')
  while read -r pid; do collect_game "$pid"; done <<<"$games"

  if (( ${#wanted[@]} )); then
    systemctl --no-ask-password start "$parent_unit"
    for unit in "${!wanted[@]}"; do protect "$unit"; done
  else
    systemctl --no-ask-password stop "$parent_unit"
  fi
  restore_unused
}

case $1 in
  protect-parents)
    protect user.slice
    protect "user-$2.slice"
    protect "user@$2.service"
    ;;
  restore-parents) restore_unused ;;
  cleanup)
    manager=(--user)
    systemctl --no-ask-password stop "$2"
    restore_unused
    ;;
  monitor)
    manager=(--user)
    readonly parent_unit=$2
    readonly user_root="/user.slice/user-$UID.slice/user@$UID.service/"
    coproc GAMEMODE_EVENTS {
      busctl --user monitor --json=short \
        --match="type='signal',sender='$gamemode_destination',interface='$gamemode_destination'" \
        --match="type='signal',sender='org.freedesktop.DBus',member='NameOwnerChanged',arg0='$gamemode_destination'"
    }
    reconcile
    while read -r event <&"${GAMEMODE_EVENTS[0]}"; do
      case $(jq -r '.member' <<<"$event") in
        GameRegistered | GameUnregistered | NameOwnerChanged) reconcile ;;
      esac
    done
    # Restart the listener if its D-Bus monitor exits unexpectedly.
    exit 1
    ;;
  *) exit 2 ;;
esac

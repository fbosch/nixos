{
  flake.modules.homeManager.desktop =
    { lib
    , pkgs
    , config
    , ...
    }:
    let
      flakeCheckScript = pkgs.writeShellScriptBin "flake-check-updates" ''
        set -euo pipefail
        export PATH=${pkgs.coreutils}/bin:${pkgs.jq}/bin:$PATH
        cache_dir="''${XDG_CACHE_HOME:-$HOME/.cache}"
        cache="$cache_dir/flake-updates.json"
        flake="''${1:-$HOME/nixos}"
        lock="$flake/flake.lock"
        mkdir -p "$cache_dir"

        fingerprint() {
          sha256sum "$lock" "$flake/flake.nix" | sha256sum | cut -d' ' -f1
        }
        key=$(fingerprint)
        # Allow for timer jitter without skipping the next six-hour slot.
        if [[ ''${2:-} == --automatic && -f $cache ]] &&
          jq -e --arg key "$key" '
            .fingerprint == $key and (.updates | length) == .count and
            (now - .checkedAt | . >= 0 and . < 19800)
          ' "$cache" >/dev/null; then
          exit 0
        fi

        work=$(mktemp -d "$cache_dir/flake-check.XXXXXX")
        trap 'rm -rf "$work"' EXIT
        jq -r '
          .nodes as $nodes | .nodes.root.inputs | to_entries[]
          | select(.value | type == "string")
          | select($nodes[.value].locked.rev != null) | .key
        ' "$lock" > "$work/inputs"
        mapfile -t inputs < "$work/inputs"

        check() {
          local limit=$1
          shift
          rm -f "$work/candidate"
          timeout "$limit" ${pkgs.nix}/bin/nix flake update "$@" \
            --flake "$flake" --reference-lock-file "$lock" \
            --output-lock-file "$work/candidate" >/dev/null || return 1
          jq -n --slurpfile old "$lock" --slurpfile new "$work/candidate" '
            def rev($graph; $name):
              $graph.nodes as $nodes | $nodes[$nodes.root.inputs[$name]].locked.rev;
            $ARGS.positional[] as $name
            | rev($old[0]; $name) as $currentRev
            | rev($new[0]; $name) as $newRev
            | select($newRev != null and $newRev != $currentRev)
            | {name: $name, $currentRev, currentShort: $currentRev[:7],
               $newRev, newShort: $newRev[:7]}
          ' --args "$@"
        }

        # An empty argument list would update every input.
        : > "$work/updates"
        complete=true
        if (( ''${#inputs[@]} )) && ! check 180s "''${inputs[@]}" > "$work/updates"; then
          : > "$work/updates"
          succeeded=0
          for name in "''${inputs[@]}"; do
            if check 60s "$name" > "$work/one"; then
              cat "$work/one" >> "$work/updates"
              ((succeeded += 1))
            else
              echo "Failed to check $name" >&2
              complete=false
            fi
          done
          (( succeeded > 0 )) || exit 1
        fi

        [[ $(fingerprint) == "$key" ]] || exit 1
        jq -s --arg timestamp "$(date -Iseconds)" --arg fingerprint "$key" \
          --argjson complete "$complete" '
          {count: length, updates: ., $timestamp, checkedAt: now,
           fingerprint: (if $complete then $fingerprint else null end)}
        ' "$work/updates" > "$work/cache"
        mv "$work/cache" "$cache"
      '';

      flatpakCheckScript = pkgs.writeShellScriptBin "flatpak-check-updates" ''
        set -euo pipefail
        CACHE_DIR="''${XDG_CACHE_HOME:-$HOME/.cache}"
        FLATPAK_CACHE_FILE="$CACHE_DIR/flatpak-updates.json"
        ${pkgs.coreutils}/bin/mkdir -p "$CACHE_DIR"
        FLATPAK_JSON="[]"
        available=$(${pkgs.flatpak}/bin/flatpak remote-ls --app --updates --columns=application,version,branch)
        while IFS=$'\t' read -r app version branch; do
          [ -n "$app" ] || continue
          current_version=$(${pkgs.flatpak}/bin/flatpak info --show-version "$app" 2>/dev/null || true)
          update=$(${pkgs.jq}/bin/jq -n \
            --arg app "$app" \
            --arg currentVersion "$current_version" \
            --arg newVersion "$version" \
            --arg branch "$branch" \
            '{app: $app, currentVersion: $currentVersion, newVersion: $newVersion, branch: $branch}')
          FLATPAK_JSON=$(printf '%s' "$FLATPAK_JSON" | ${pkgs.jq}/bin/jq --argjson update "$update" '. + [$update]')
        done <<< "$available"

        timestamp=$(${pkgs.coreutils}/bin/date -Iseconds)
        flatpak_cache_tmp=$(${pkgs.coreutils}/bin/mktemp "$CACHE_DIR/flatpak-updates.json.XXXXXX")
        ${pkgs.jq}/bin/jq -n \
          --argjson updates "$FLATPAK_JSON" \
          --arg timestamp "$timestamp" \
          '{count: ($updates | length), updates: $updates, timestamp: $timestamp}' \
          > "$flatpak_cache_tmp"
        ${pkgs.coreutils}/bin/mv "$flatpak_cache_tmp" "$FLATPAK_CACHE_FILE"
      '';

      checkerService = description: command: {
        Unit.Description = description;
        Service = {
          Type = "oneshot";
          ExecStart = command;
          Nice = 19;
          CPUWeight = 10;
          IOSchedulingClass = "idle";
          IOWeight = 10;
          PrivateTmp = true;
        };
      };

      checkerTimer = schedule: {
        Timer = {
          OnCalendar = schedule;
          OnBootSec = "5min";
          Persistent = true;
          RandomizedDelaySec = "10min";
        };
        Install.WantedBy = [ "timers.target" ];
      };
    in
    {
      home.packages = [ flakeCheckScript ];

      # Flatpak reconciliation may replace installed versions during activation.
      home.activation.flakeUpdatesCache = lib.hm.dag.entryAfter [ "flatpak-managed-install" "reloadSystemd" ] ''
        if [ -z "''${DRY_RUN:-}" ] && [ -S "''${XDG_RUNTIME_DIR:-}/bus" ]; then
          ${pkgs.systemd}/bin/systemctl --user start --no-block \
            flake-update-checker.service flatpak-update-checker.service
        fi
      '';

      systemd.user = {
        services = {
          flake-update-checker = checkerService "Check for available NixOS flake updates"
            "${flakeCheckScript}/bin/flake-check-updates ${config.home.homeDirectory}/nixos --automatic";
          flatpak-update-checker = checkerService "Check for available Flatpak updates"
            "${flatpakCheckScript}/bin/flatpak-check-updates";
        };
        timers = {
          flake-update-checker = checkerTimer "*-*-* 00/6:00:00";
          flatpak-update-checker = checkerTimer "hourly";
        };
      };
    };
}

{
  flake.modules.homeManager.desktop =
    { lib
    , pkgs
    , config
    , ...
    }:
    let
      flakeCheckScript = pkgs.writeShellApplication {
        name = "flake-check-updates";
        runtimeInputs = [ pkgs.git pkgs.curl pkgs.nix ];
        text = ''
          exec ${pkgs.python3}/bin/python3 -I ${./check_updates.py} "$@"
        '';
      };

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
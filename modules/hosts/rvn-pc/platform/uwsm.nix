{ inputs, ... }:
{
  flake.modules.nixos."hosts/rvn-pc/platform" =
    { lib, pkgs, ... }:
    let
      hyprland = inputs.hyprland.packages.${pkgs.stdenv.hostPlatform.system}.hyprland;
      # UWSM 0.28 checks the activation environment every 500 ms and missing
      # app-daemon pipes every second. Keep both gates and their timeout budgets.
      interval = "0.05";
      deferredApps = [
        "adwsteamgtk-update.service"
        "app-bitwarden@autostart.service"
        "vicinae.service"
      ];
      lua = pkgs.luajit.withPackages (ps: [ ps.luasocket ]);
      readiness = {
        environment.UWSM_WAIT_VARNAMES_SETTLETIME = interval;
        enableDefaultPath = false;
        restartIfChanged = false;
      };
    in
    {
      # The display manager exports its own session directory before systemPackages.
      # Keep the watchdog and desktop ID, skipping only the three nixGL probes.
      programs.hyprland.package = lib.mkForce (lib.makeOverridable pkgs.symlinkJoin {
        name = "${hyprland.name}-rvn-pc";
        paths = [ hyprland ];
        inherit (hyprland) version meta;
        passthru = { inherit (hyprland) providedSessions man dev; };
        postBuild = ''
          entry=share/wayland-sessions/hyprland.desktop
          unlink "$out/$entry"
          substitute "${hyprland}/$entry" "$out/$entry" \
            --replace-fail 'Exec=${hyprland}/bin/start-hyprland' 'Exec=${hyprland}/bin/start-hyprland --no-nixgl'
        '';
      });

      # Keep UWSM's generated drop-ins across boots. UWSM compares their contents
      # on login and reloads the user manager when store paths or options change.
      environment.sessionVariables.UWSM_UNIT_RUNG = "home";
      programs.uwsm.package = pkgs.uwsm.overrideAttrs (old: {
        postPatch = (old.postPatch or "") + ''
          substituteInPlace uwsm/main.py \
            --replace-fail 'step=0.5, end_buffer=3' 'step=${interval}, end_buffer=3' \
            --replace-fail 'int(timeout // step + 1)' 'int(timeout / step + 1)'
          substituteInPlace scripts/uwsm-app.sh \
            --replace-fail 'sleep 1' 'sleep ${interval}'
        '';
        # UWSM imports these modules on each invocation but cannot cache bytecode in the read-only store.
        postInstall = (old.postInstall or "") + ''
          ${pkgs.python3.interpreter} -m compileall -q --invalidation-mode checked-hash "$out/share/uwsm/modules/uwsm"
        '';
      });

      # Both the compositor's autoready helper and waitenv read this setting.
      systemd.user.services = {
        "wayland-wm@" = readiness;
        wayland-session-waitenv = readiness;

        # Only these apps wait, not graphical-session.target or its auth agents.
        # A weak dependency lets them start if the wallpaper helper fails.
        wallpaper-ready = {
          description = "Wait for the first Hyprland wallpaper layer";
          wantedBy = deferredApps;
          before = deferredApps;
          after = [ "graphical-session.target" ];
          partOf = [ "graphical-session.target" ];
          unitConfig.ConditionEnvironment = "HYPRLAND_INSTANCE_SIGNATURE";
          restartIfChanged = false;
          serviceConfig = {
            Type = "oneshot";
            RemainAfterExit = true;
            TimeoutStartSec = "3s";
            ExecStart = "${lua}/bin/luajit %h/.config/hypr/runtime/startup/wait-for-wallpaper.lua";
          };
        };
      };
    };
}

{
  flake.modules.nixos."hosts/rvn-pc/platform" =
    { pkgs, ... }:
    let
      # UWSM 0.28 checks the activation environment every 500 ms and missing
      # app-daemon pipes every second. Keep both gates and their timeout budgets.
      interval = "0.05";
      readiness = {
        environment.UWSM_WAIT_VARNAMES_SETTLETIME = interval;
        enableDefaultPath = false;
        restartIfChanged = false;
      };
    in
    {
      programs.uwsm.package = pkgs.uwsm.overrideAttrs (old: {
        postPatch = (old.postPatch or "") + ''
          substituteInPlace uwsm/main.py \
            --replace-fail 'step=0.5, end_buffer=3' 'step=${interval}, end_buffer=3' \
            --replace-fail 'int(timeout // step + 1)' 'int(timeout / step + 1)'
          substituteInPlace scripts/uwsm-app.sh \
            --replace-fail 'sleep 1' 'sleep ${interval}'
        '';
      });

      # Both the compositor's autoready helper and waitenv read this setting.
      systemd.user.services = {
        "wayland-wm@" = readiness;
        wayland-session-waitenv = readiness;
      };
    };
}

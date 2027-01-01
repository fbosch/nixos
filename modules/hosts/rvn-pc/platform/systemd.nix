{
  flake.modules.nixos."hosts/rvn-pc/platform" =
    { lib, pkgs, ... }:
    let
      deferredApps = [
        "adwsteamgtk-update.service"
        "app-bitwarden@autostart.service"
        "vicinae.service"
      ];
      lua = pkgs.luajit.withPackages (ps: [ ps.luasocket ]);
    in
    {
      systemd = {
        # Only these apps wait, not graphical-session.target or its auth agents.
        # A weak dependency lets them start if the wallpaper helper fails.
        user.services.wallpaper-ready = {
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

        services = {
          # tailscaled-set pulls in tailscaled during boot; keep both manual.
          tailscaled-set.wantedBy = lib.mkForce [ ];
          tailscaled.wantedBy = lib.mkForce [ ];

          # libvirt-guests starts libvirtd at boot; keep virtualization services manual.
          libvirt-guests.wantedBy = lib.mkForce [ ];
          libvirtd.wantedBy = lib.mkForce [ ];
        };
      };
    };
}

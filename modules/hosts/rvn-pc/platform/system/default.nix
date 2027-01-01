{
  flake.modules.nixos."hosts/rvn-pc/platform" =
    { pkgs, ... }:
    {
      environment.etc."xdg/weston/weston.ini".text = ''
        [core]
        shell=kiosk
        cursor-theme=Win11OSX
        cursor-size=24

        [output]
        name=DP-2
        mode=3440x1440@165
        app-ids=sddm-greeter-qt6

        [output]
        name=HDMI-A-2
        mode=2560x1440@60
        transform=rotate-270
      '';

      services.displayManager.sddm.settings = {
        Theme = {
          CursorTheme = "Win11OSX";
          CursorSize = 24;
        };
        Wayland.CompositorCommand = "${pkgs.weston}/bin/weston --shell=kiosk -c /etc/xdg/weston/weston.ini";
      };

      system.stateVersion = "25.11";

      nixpkgs.config.allowUnfree = true;

      hardware.bluetooth.enable = false;

      services = {
        upower.enable = true;
        dbus.enable = true;
        power-profiles-daemon.enable = true;
        timesyncd.enable = true;
        fstrim.enable = true;
        ananicy = {
          enable = true;
          package = pkgs.ananicy-cpp;
          rulesProvider = pkgs.ananicy-rules-cachyos;
        };
      };

      zramSwap = {
        enable = true;
        priority = 5;
      };

      boot.kernel.sysctl = {
        "vm.swappiness" = 10;
        "vm.vfs_cache_pressure" = 50;
      };

      security.polkit.enable = true;

      environment.systemPackages = with pkgs; [
        wget
        vim
        neovim
        keymapp
      ];
    };
}

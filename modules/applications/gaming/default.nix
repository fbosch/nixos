{ inputs, config, ... }:
let
  inherit (config.flake.meta.user) username;
in
{
  # NixOS module: Generic gaming system configuration
  flake.modules.nixos.gaming =
    { config, pkgs, ... }:
    let
      uid = toString config.users.users.${username}.uid;
      parentUnit = "gamemode-memory-parents.service";
      profileState = "%t/hypr-profiles/state.json";
      gamemodeResourcePolicy = pkgs.writeShellApplication {
        name = "gamemode-resource-policy";
        runtimeInputs = [
          pkgs.coreutils
          pkgs.gnused
          pkgs.jq
          pkgs.systemd
        ];
        text = builtins.readFile ./gamemode-resource-policy.sh;
      };
      policy = "${gamemodeResourcePolicy}/bin/gamemode-resource-policy";

      wowup-cf-wayland = pkgs.symlinkJoin {
        name = "wowup-cf-wayland";
        paths = [ pkgs.wowup-cf ];
        nativeBuildInputs = [ pkgs.makeWrapper ];
        postBuild = ''
          wrapProgram $out/bin/wowup-cf \
            --set ELECTRON_OZONE_PLATFORM_HINT wayland \
            --set NIXOS_OZONE_WL 1 \
            --add-flags --use-gl=angle \
            --add-flags --use-angle=opengl
        '';
      };
    in
    {
      environment.systemPackages = with pkgs; [
        mangohud
        wowup-cf-wayland
        protontricks
        wineWow64Packages.stable
        vulkan-tools
        protonup-qt
        wl-freeze
        # sgdboop - disabled due to build error in nixpkgs (function signature mismatch)
        nvitop
        prismlauncher # Minecraft launcher
        ruffle
        inputs.hytale-launcher.packages.${pkgs.stdenv.hostPlatform.system}.hytale-launcher
      ];

      hardware.graphics.enable = true;
      hardware.graphics.enable32Bit = true;

      programs = {
        gamescope = {
          enable = true;
          package = pkgs.gamescope.overrideAttrs (_: {
            NIX_CFLAGS_COMPILE = [ "-fno-fast-math" ]; # fixes weird stutter in wow when turning camera
          });
        };

        # Required for gaming performance
        gamemode = {
          enable = true;
          package = pkgs.gamemode.overrideAttrs (old: {
            patches = (old.patches or [ ]) ++ [
              (pkgs.fetchpatch {
                url = "https://github.com/FeralInteractive/gamemode/commit/92730d09dc20f654e7c96903c011cdade7a93e2f.patch";
                hash = "sha256-R/zcfLDCCnIeO05cYwK4GpY9QnHZeE+H5BX78LavuaE=";
              })
              ./gamemode-ioprio-off.patch
              ./gamemode-governor-off.patch
            ];
          });
          enableRenice = false;
          settings = {
            general = {
              # Hyprland's profile controller owns power transitions, not launcher lifetime.
              desiredgov = "off";
              renice = 0;
              ioprio = "off";
            };
            # GameMode 1.8.2 defaults back to periodic pinning unless both are disabled.
            cpu = {
              pin_cores = "no";
              park_cores = "no";
            };
          };
        };
      };

      # The user manager can only set MemoryLow below its delegation boundary.
      security.polkit.extraConfig = ''
        polkit.addRule(function(action, subject) {
          if (action.id == "org.freedesktop.systemd1.manage-units" &&
              action.lookup("unit") == ${builtins.toJSON parentUnit} &&
              (action.lookup("verb") == "start" || action.lookup("verb") == "stop") &&
              subject.user == ${builtins.toJSON username}) {
            return polkit.Result.YES;
          }
        });
      '';

      systemd.services.gamemode-memory-parents = {
        description = "Provide a shared GameMode memory budget to the desktop user manager";
        bindsTo = [ "user@${uid}.service" ];
        after = [ "user@${uid}.service" ];
        serviceConfig = {
          Type = "oneshot";
          RemainAfterExit = true;
          RuntimeDirectory = "gamemode-memory-parents";
          RuntimeDirectoryMode = "0700";
          ExecStart = "${policy} protect-parents ${uid}";
          ExecStopPost = "${policy} restore-parents";
        };
      };

      # profilectl atomically publishes the resolved profile, including manual overrides.
      systemd.user.paths.gamemode-profile = {
        wantedBy = [ "graphical-session.target" ];
        partOf = [ "graphical-session.target" ];
        unitConfig.ConditionUser = username;
        pathConfig.PathChanged = profileState;
      };

      systemd.user.services.gamemode-profile = {
        description = "Sync GameMode resource protection with the Hyprland profile";
        wantedBy = [ "graphical-session.target" ];
        partOf = [ "graphical-session.target" ];
        after = [ "gamemode-profile.path" ];
        unitConfig.ConditionUser = username;
        serviceConfig = {
          Type = "oneshot";
          ExecStart = "${policy} sync-profile ${profileState}";
        };
      };

      systemd.user.services.gamemode-resource-policy = {
        description = "Apply resource protection to GameMode client scopes";
        partOf = [ "graphical-session.target" ];
        after = [ "gamemoded.service" ];
        unitConfig.ConditionUser = username;
        serviceConfig = {
          ExecCondition = "${policy} is-gaming ${profileState}";
          RuntimeDirectory = "gamemode-resource-policy";
          RuntimeDirectoryMode = "0700";
          ExecStart = "${policy} monitor ${parentUnit}";
          ExecStopPost = "${policy} cleanup ${parentUnit}";
          Restart = "on-failure";
          RestartSec = 1;
        };
      };
    };

  # Home Manager module: Generic gaming user applications
  flake.modules.homeManager.applications =
    { pkgs, ... }:
    let
      # The 2.26.0 Linux AppImage ships the Electron logo as its desktop icon.
      wowupCfIcon = pkgs.fetchurl {
        url = "https://raw.githubusercontent.com/WowUp/WowUp/d3b392e63b1615e802b823805f428b5c3b38eddc/wowup-electron/assets/wowup_logo_cf.png";
        hash = "sha256-oyz2p1TrnGm+KeNGilHWj4aOvIoCiOLZhD2nTrXIbHk=";
      };

      hytaleLauncherIcon = pkgs.fetchurl {
        url = "https://cdn.jsdelivr.net/gh/homarr-labs/dashboard-icons/png/hytale.png";
        hash = "sha256-pBATM9a3+b2fRlo0kFGaoWe/YABcEI6X80TrrmNdnio=";
      };
    in
    {
      # Flatpak gaming applications
      services.flatpak.packages = [
        "org.freedesktop.Platform.VulkanLayer.vkBasalt//25.08" # Vulkan post-processing
        "org.freedesktop.Platform.VulkanLayer.MangoHud//25.08" # MangoHud overlay
        "io.github.limo_app.limo"
        "io.mgba.mGBA" # GBA emulator
      ];

      xdg.dataFile."icons/hicolor/512x512/apps/hytale-launcher.png".source = hytaleLauncherIcon;

      xdg.desktopEntries.wowup-cf = {
        name = "WowUp-CF";
        exec = "env ELECTRON_OZONE_PLATFORM_HINT=wayland NIXOS_OZONE_WL=1 wowup-cf --no-sandbox --use-gl=angle --use-angle=opengl %U";
        icon = "${wowupCfIcon}";
        type = "Application";
        categories = [ "Game" ];
        terminal = false;
        settings = {
          StartupWMClass = "WowUp-CF";
          X-AppImage-Version = pkgs.wowup-cf.version;
        };
      };
    };
}

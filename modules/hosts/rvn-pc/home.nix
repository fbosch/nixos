{ config, ... }:
let
  flakeConfig = config;
  obsidianVault = "/mnt/nas/FrederikDocs/Obsidian/Vault";
  obsidianVaultId = builtins.substring 0 16 (builtins.hashString "sha256" obsidianVault);
in
{
  flake.modules.nixos."hosts/rvn-pc/home" =
    { config, ... }:
    let
      surgeSystem = {
        inherit (config.services.surge) package outputDir;
      };
    in
    {
      home-manager = {
        extraSpecialArgs = { inherit surgeSystem; };

        users.${flakeConfig.flake.meta.user.username}.imports = [
          (
            { config, lib, pkgs, surgeSystem, ... }:
            {
              xdg.userDirs = {
                enable = true;
                setSessionVariables = true;
                download = surgeSystem.outputDir;
              };

              # Flatpak keeps Obsidian's global vault registry in its sandbox config.
              home.file.".var/app/md.obsidian.Obsidian/config/obsidian/obsidian.json" = {
                force = true;
                text = builtins.toJSON {
                  vaults = {
                    ${obsidianVaultId} = {
                      path = obsidianVault;
                      open = true;
                      ts = 0;
                    };
                  };
                };
              };
              services.flatpak.overrides."md.obsidian.Obsidian".Context.filesystems = [
                "${obsidianVault}:rw"
              ];

              home.file."Downloads".source = config.lib.file.mkOutOfStoreSymlink config.xdg.userDirs.download;

              xdg.configFile."gtk-3.0/bookmarks".text = ''
                file://${config.xdg.userDirs.download} Downloads
                file://${config.home.homeDirectory}/Pictures Pictures
                file:///mnt/games Games
                file://${config.home.homeDirectory}/Projects Projects
              '';

              services.surge = {
                inherit (surgeSystem) package outputDir;
                autostart = true;
                settings = {
                  general.default_download_dir = surgeSystem.outputDir;
                  network.proxy_url = "http://192.168.1.46:8889";
                };
              };

              systemd.user = {
                services = {
                  # Replace the shared Zen module's immediate default.target activation.
                  zen-prewarm.Install.WantedBy = lib.mkForce [ ];
                  screenshot-cleanup = {
                    Unit = {
                      Description = "Move screenshots older than seven days to the trash";
                    };
                    Service = {
                      Type = "oneshot";
                      Nice = 19;
                      CPUWeight = 10;
                      IOSchedulingClass = "idle";
                      IOWeight = 10;
                      ExecStart = "${pkgs.writeShellScript "screenshot-cleanup" ''
                        set -euo pipefail
                        screenshot_dir="${config.home.homeDirectory}/Pictures/screenshots"

                        if [ ! -d "$screenshot_dir" ]; then
                          exit 0
                        fi

                        while IFS= read -r -d "" image; do
                          ${pkgs.glib}/bin/gio trash "$image"
                        done < <(
                          ${pkgs.findutils}/bin/find "$screenshot_dir" \
                            -xdev \
                            -type f \
                            -regextype posix-extended \
                            -iregex '.*\.(avif|bmp|gif|heic|heif|jpe?g|jxl|png|svg|tiff?|webp)$' \
                            -mmin +10080 \
                            -print0
                        )
                      ''}";
                    };
                  };

                  trash-cleanup = {
                    Unit = {
                      Description = "Permanently remove trash items older than 30 days";
                    };
                    Service = {
                      Type = "oneshot";
                      Nice = 19;
                      CPUWeight = 10;
                      IOSchedulingClass = "idle";
                      IOWeight = 10;
                      ExecStart = "${pkgs.writeShellScript "trash-cleanup" ''
                        set -euo pipefail
                        trash_dir="''${XDG_DATA_HOME:-$HOME/.local/share}/Trash"
                        trash_files_dir="$trash_dir/files"
                        trash_info_dir="$trash_dir/info"

                        if [ ! -d "$trash_files_dir" ]; then
                          exit 0
                        fi

                        if [ ! -d "$trash_info_dir" ]; then
                          exit 0
                        fi

                        while IFS= read -r -d "" trash_info_file; do
                          info_name="''${trash_info_file##*/}"
                          entry_name="''${info_name%.trashinfo}"
                          ${pkgs.coreutils}/bin/rm -rf -- "$trash_files_dir/$entry_name" "$trash_info_file"
                        done < <(
                          ${pkgs.findutils}/bin/find "$trash_info_dir" \
                            -xdev \
                            -mindepth 1 \
                            -maxdepth 1 \
                            -type f \
                            -name "*.trashinfo" \
                            -mmin +43200 \
                            -print0
                        )
                      ''}";
                    };
                  };

                };
                timers = {
                  zen-prewarm = {
                    Unit = {
                      Description = "Defer Zen prewarming until after graphical session startup";
                      # Timers normally precede timers.target, which precedes graphical-session.target.
                      DefaultDependencies = false;
                      Conflicts = [ "shutdown.target" ];
                      Before = [ "shutdown.target" ];
                      PartOf = [ "graphical-session.target" ];
                      After = [ "graphical-session.target" ];
                    };
                    Timer = {
                      OnActiveSec = "10s";
                      AccuracySec = "1s";
                    };
                    Install.WantedBy = [ "graphical-session.target" ];
                  };
                  trash-cleanup = {
                    Unit = {
                      Description = "Daily trash cleanup timer";
                    };
                    Timer = {
                      OnCalendar = "daily";
                      Persistent = true;
                    };
                    Install.WantedBy = [ "timers.target" ];
                  };

                  screenshot-cleanup = {
                    Unit = {
                      Description = "Daily screenshot cleanup timer";
                    };
                    Timer = {
                      OnCalendar = "daily";
                      Persistent = true;
                    };
                    Install.WantedBy = [ "timers.target" ];
                  };
                };
              };
            }
          )
        ];
      };
    };
}

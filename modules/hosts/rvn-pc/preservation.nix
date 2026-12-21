{ config, inputs, ... }:
let
  inherit (config.flake.meta.user) username;
  machineIdValidationScript = ''
    machine_id_path="''${1:-/sysroot/persist/etc/machine-id}"

    if [[ ! -f "$machine_id_path" || -L "$machine_id_path" ]]; then
      echo "Persistent machine ID must be a regular file: $machine_id_path" >&2
      exit 1
    fi

    machine_id="$(<"$machine_id_path")"
    machine_id_size="$(wc -c < "$machine_id_path")"
    if [[ "$machine_id_size" -ne 33 || ! "$machine_id" =~ ^[0-9a-f]{32}$ || "$machine_id" == "00000000000000000000000000000000" ]]; then
      echo "Persistent machine ID is empty or malformed: $machine_id_path" >&2
      exit 1
    fi
  '';
  preserveAt = {
    "/persist" = {
      files = [
        {
          file = "/etc/machine-id";
          inInitrd = true;
          mode = "0444";
        }
        {
          file = "/var/lib/systemd/random-seed";
          how = "symlink";
          inInitrd = true;
          configureParent = true;
          mode = "0600";
        }
      ];

      directories = [
        {
          directory = "/var/lib/nixos";
          inInitrd = true;
          mode = "0755";
        }
        {
          directory = "/var/lib/systemd/timers";
          mode = "0755";
        }
        {
          directory = "/var/log";
          mode = "0755";
        }
        {
          directory = "/home/${username}";
          user = username;
          group = "users";
          mode = "0700";
        }
      ];
    };
  };
  # shortcut: Mirror upstream without its removed-option assertion; drop this when preservation stops reading `boot.initrd.systemd.enable`.
  preservationSystemModule =
    { config, lib, ... }:
    let
      cfg = config.preservation;
      inherit (import "${inputs.preservation}/lib.nix" { inherit lib; })
        mkRegularMountUnits
        mkInitrdMountUnits
        mkRegularTmpfilesRules
        mkInitrdTmpfilesRules
        ;
    in
    {
      imports = [ "${inputs.preservation}/options.nix" ];
      config = lib.mkIf cfg.enable {
        boot.initrd.systemd = {
          targets.initrd-preservation = {
            description = "Initrd Preservation Mounts";
            before = [ "initrd.target" ];
            wantedBy = [ "initrd.target" ];
          };
          tmpfiles.settings.preservation = lib.mkMerge (
            lib.flatten (lib.mapAttrsToList mkInitrdTmpfilesRules cfg.preserveAt)
          );
          mounts = lib.flatten (lib.mapAttrsToList mkInitrdMountUnits cfg.preserveAt);
        };

        systemd = {
          targets.preservation = {
            description = "Preservation Mounts";
            before = [ "sysinit.target" ];
            wantedBy = [ "sysinit.target" ];
          };
          tmpfiles.settings.preservation = lib.mkMerge (
            lib.flatten (lib.mapAttrsToList mkRegularTmpfilesRules cfg.preserveAt)
          );
          mounts = lib.flatten (lib.mapAttrsToList mkRegularMountUnits cfg.preserveAt);
        };
      };
    };
in
{
  flake.modules = {
    nixos."hosts/rvn-pc/preservation" =
      { lib, ... }:
      {
        imports = [
          preservationSystemModule
          config.flake.modules.nixos.preservation
        ];

        boot.initrd.systemd = {
          services.verify-persistent-machine-id = {
            description = "Verify restored persistent machine ID";
            requires = [ "sysroot-persist.mount" ];
            after = [
              "sysroot-persist.mount"
              "systemd-tmpfiles-setup-sysroot.service"
            ];
            before = [ "initrd-preservation.target" ];
            requiredBy = [ "initrd-preservation.target" ];
            unitConfig.DefaultDependencies = false;
            serviceConfig.Type = "oneshot";
            script = machineIdValidationScript;
          };
        };

        fileSystems = {
          "/nix".neededForBoot = true;
          "/persist".neededForBoot = true;
        };

        preservation = {
          enable = true;
          inherit preserveAt;
        };

        systemd.suppressedSystemUnits = [ "systemd-machine-id-commit.service" ];

        sops.age = {
          keyFile = lib.mkForce "/persist/var/lib/sops-nix/key.txt";
          generateKey = lib.mkForce false;
        };

        services.openssh = {
          generateHostKeys = false;
          hostKeys = [
            {
              path = "/persist/etc/ssh/ssh_host_rsa_key";
              type = "rsa";
              bits = 4096;
            }
            {
              path = "/persist/etc/ssh/ssh_host_ed25519_key";
              type = "ed25519";
            }
          ];
        };
      };

    homeManager."hosts/rvn-pc/preservation" =
      { lib, ... }:
      {
        sops.age.generateKey = lib.mkForce false;
      };
  };
}

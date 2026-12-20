{ inputs, ... }:
{
  # git-hooks.nix runs on staged files locally and on the full tree as a flake check.
  imports = [
    inputs.pre-commit-hooks.flakeModule
    inputs.treefmt-nix.flakeModule
  ];

  perSystem =
    { config
    , lib
    , pkgs
    , ...
    }:
    let
      lintChecks =
        let
          runFixture = name: sourceDir: runtimeInputs:
            pkgs.runCommand "check-${name}"
              { nativeBuildInputs = runtimeInputs; }
              ''
                mkdir -p scripts/ci
                cp -r ${sourceDir} scripts/${baseNameOf (toString sourceDir)}
                # These fixtures write executable command stubs at runtime.
                substitute ${../../scripts/ci + "/check-${name}.sh"} scripts/ci/check-${name}.sh \
                  --replace-quiet '#!/usr/bin/env bash' '#!${pkgs.bash}/bin/bash'
                bash scripts/ci/check-${name}.sh
                touch "$out"
              '';

          exposedPorts = pkgs.writeText "rvn-srv-exposed-ports.json" (
            builtins.toJSON inputs.self.nixosConfigurations.rvn-srv.config.services.exposedPorts
          );
        in
        {
          service-ports = pkgs.runCommand "check-service-ports" { nativeBuildInputs = [ pkgs.jq ]; } ''
            bash ${../../scripts/ci/check-service-ports.sh} \
              ${exposedPorts} ${../../docs/agents/service-ports.md}
            touch "$out"
          '';

          bootstrap-machine = runFixture "bootstrap-machine" ../../scripts/bootstrap [ pkgs.nix ];
          bootstrap-install = runFixture "bootstrap-install" ../../scripts/bootstrap [ pkgs.git ];
          encrypted-install = runFixture "encrypted-install" ../../scripts/bootstrap [ ];
          local-host-recovery = runFixture "local-host-recovery" ../../scripts/recovery [ ];
        };

      lintScript = pkgs.writeShellApplication {
        name = "lint";
        runtimeInputs = [ pkgs.nix ];
        text = ''
          exec nix build --no-link --no-write-lock-file --print-build-logs --keep-going \
            ${lib.escapeShellArgs (map
              (name: ".#checks.${pkgs.stdenv.hostPlatform.system}.${name}")
              ([ "treefmt" "pre-commit" ] ++ builtins.attrNames lintChecks)
            )}
        '';
      };

      gitHookRunner = pkgs.writeShellApplication {
        name = "nixos-git-hook";
        runtimeInputs = [
          config.pre-commit.settings.package
          pkgs.git
        ];
        text = ''
          hook_type="''${1:-}"
          shift || true

          case "$hook_type" in
            pre-commit | pre-push) ;;
            *)
              echo "nixos-git-hook: unsupported hook type: $hook_type" >&2
              exit 2
              ;;
          esac

          repo_root=$(git rev-parse --show-toplevel)
          cd "$repo_root"
          exec ${lib.getExe config.pre-commit.settings.package} hook-impl \
            --config=${config.pre-commit.settings.configFile} \
            --hook-type="$hook_type" \
            --hook-dir="$repo_root/.githooks" \
            -- "$@"
        '';
      };

      installScript = pkgs.writeShellApplication {
        name = "bootstrap-machine";
        runtimeInputs = with pkgs; [
          gh
          git
          gum
          nix
          openssh
          qrencode
        ];
        text = builtins.readFile ../../scripts/bootstrap/bootstrap-machine.sh;
      };

      rotateGpgReleaseScript = pkgs.writeShellApplication {
        name = "rotate-gpg-release";
        runtimeInputs = with pkgs; [
          gh
          gnupg
          xkcdpass
        ];
        text = builtins.readFile ../../scripts/maintenance/rotate-gpg-release.sh;
      };

      verifyGpgReleaseScript = pkgs.writeShellApplication {
        name = "verify-gpg-release";
        runtimeInputs = with pkgs; [
          coreutils
          gawk
          gh
          gnupg
          gnugrep
        ];
        text = builtins.readFile ../../scripts/maintenance/verify-gpg-release.sh;
      };
    in
    {
      checks = lintChecks;
      pre-commit = {
        check.enable = true;
        settings = {
          install.enable = false;
          package = pkgs.prek;
          excludes = [
            "^\.?/?\.agents/"
            "^\.?/?\.opencode/skills/"
            "^\.?/?\.github/skills/"
          ];
          hooks = {
            nixpkgs-fmt.enable = true;
            shfmt = {
              enable = true;
              settings.indent = 2;
            };
            statix = {
              enable = true;
              settings.ignore = [ "{.agents,.opencode/skills,.github/skills}/**" ];
            };
            deadnix = {
              enable = true;
              settings.noLambdaPatternNames = true;
            };
            actionlint.enable = true;
            shellcheck.enable = true;
            check-added-large-files = {
              enable = true;
              excludes = [ "^modules/desktop/display-manager/" ];
            };
            check-merge-conflicts.enable = true;
            check-symlinks.enable = true;
            end-of-file-fixer.enable = true;
            pngcheck = {
              enable = true;
              entry = "${pkgs.pngcheck}/bin/pngcheck";
              files = "\\.png$";
            };
            ripsecrets.enable = true;
            trim-trailing-whitespace = {
              enable = true;
              # Blank patch context lines contain a required space.
              excludes = [ "\\.md$" "\\.(patch|diff)$" ];
            };
          };
        };
      };

      treefmt = {
        programs = {
          nixpkgs-fmt.enable = true;
          shfmt = {
            enable = true;
            indent_size = 2;
            simplify = true;
          };
        };
        settings.formatter = {
          nixpkgs-fmt.excludes = [
            ".agents/**/*.nix"
            ".github/skills/**/*.nix"
            ".opencode/skills/**/*.nix"
          ];
          shfmt.includes = [ "*.sh" ];
        };
      };

      apps = {
        lint = {
          type = "app";
          program = "${lintScript}/bin/lint";
          meta.description = "Run formatting, repository lint, and shell contract checks";
        };
        fmt = {
          type = "app";
          program = "${config.treefmt.build.wrapper}/bin/treefmt";
          meta.description = "Format files via treefmt";
        };
        install = {
          type = "app";
          program = "${installScript}/bin/bootstrap-machine";
          meta.description = "Bootstrap a fresh NixOS host and copy /etc/nixos config";
        };
        rotate-gpg-release = {
          type = "app";
          program = "${rotateGpgReleaseScript}/bin/rotate-gpg-release";
          meta.description = "Rotate the encrypted GPG backup release asset in the private backup repo";
        };
        verify-gpg-release = {
          type = "app";
          program = "${verifyGpgReleaseScript}/bin/verify-gpg-release";
          meta.description = "Verify the encrypted GPG backup release asset decrypts in a throwaway keyring";
        };
      };

      devShells.default = pkgs.mkShell {
        packages =
          (with pkgs; [
            just
            git
            nil
            nixd
            statix
            deadnix
            actionlint
            shellcheck
            gum
            gitHookRunner
            lintScript
            qrencode
          ])
          ++ [ config.treefmt.build.wrapper ]
          ++ lib.attrValues config.treefmt.build.programs;
        shellHook = ''
          export NIXOS_GIT_HOOK_ROOT="$(git rev-parse --show-toplevel)"
        '';
      };
    };
}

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
      servicePortsDoc = ../../docs/agents/service-ports.md;
      generatedServicePortsDoc =
        let
          start = "<!-- BEGIN GENERATED SERVICE PORTS -->";
          end = "<!-- END GENERATED SERVICE PORTS -->";
          beforeTable = lib.splitString start (builtins.readFile servicePortsDoc);
          afterTable = lib.splitString end (lib.last beforeTable);
          entries = inputs.self.nixosConfigurations.rvn-srv.config.services.exposedPorts;
          formatPorts = protocol: ports:
            map (port: "`${toString port}/${protocol}`") (lib.sort (a: b: a < b) ports);
          rows = lib.sort builtins.lessThan (map
            (entry:
              let
                service = lib.escape [ "|" ] entry.service;
                ports = formatPorts "tcp" entry.tcpPorts ++ formatPorts "udp" entry.udpPorts;
              in
              "| `${service}` | ${lib.concatStringsSep ", " ports} |")
            entries);
          table = lib.concatLines ([ "| Service | Ports |" "| --- | --- |" ] ++ rows);
        in
        if builtins.length beforeTable != 2 || builtins.length afterTable != 2 || lib.hasInfix end (lib.head beforeTable) then
          throw "docs/agents/service-ports.md must contain one pair of generated table markers in order"
        else
          pkgs.writeText "service-ports.md" "${lib.head beforeTable}${start}\n${table}${end}${lib.last afterTable}";

      updateServicePorts = pkgs.writeShellApplication {
        name = "update-service-ports";
        text = ''
          doc=docs/agents/service-ports.md
          if [[ ! -f "$doc" ]]; then
            echo "Run update-service-ports from the repository root." >&2
            exit 1
          fi
          cat ${generatedServicePortsDoc} > "$doc"
        '';
      };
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

        in
        {
          service-ports = pkgs.runCommand "check-service-ports" { } ''
            diff -u --label docs/agents/service-ports.md --label generated \
              ${servicePortsDoc} ${generatedServicePortsDoc} || {
                echo "Run 'just update-service-ports' to regenerate the table." >&2
                exit 1
              }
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
        update-service-ports = {
          type = "app";
          program = lib.getExe updateServicePorts;
          meta.description = "Regenerate the rvn-srv service port table";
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

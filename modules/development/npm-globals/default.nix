{
  flake.modules.homeManager.development =
    { config
    , pkgs
    , lib
    , ...
    }:
    let
      npmGlobalsRepoDir = "$HOME/nixos/modules/development/npm-globals";
      pnpmHome =
        if pkgs.stdenv.hostPlatform.isDarwin then "$HOME/Library/pnpm" else "$HOME/.local/share/pnpm";
      pnpmStoreDir = "${pnpmHome}/store";
      stateDir = "$HOME/.local/state/pnpm-globals";
      pnpmGlobalBinDir = "${stateDir}/current/node_modules/.bin";

      installNpmGlobalPackagesScript = pkgs.writeShellApplication {
        name = "install-npm-global-packages";
        runtimeInputs = [
          pkgs.coreutils
          pkgs.pnpm
          pkgs.nodejs_24
          pkgs.bun
        ];
        text = builtins.readFile ./install-global-packages.sh;
      };

      installEnv = lockfilePath: ''
        export PNPM_HOME_VALUE="${pnpmHome}"
        export PNPM_STORE_DIR_VALUE="${pnpmStoreDir}"
        export STATE_DIR_VALUE="${stateDir}"
        export NPM_REGISTRY_HOST="registry.npmjs.org"
        export PNPM_BIN="${pkgs.pnpm}/bin/pnpm"
        export NODE_BIN_DIR="${pkgs.nodejs_24}/bin"
        export PNPM_BIN_DIR="${pkgs.pnpm}/bin"
        export BUN_BIN_DIR="${pkgs.bun}/bin"
        export LOCKFILE_PATH="${lockfilePath}"
      '';

      mkPnpmGlobalsCommand =
        { name
        , requiredFile
        , missingHint
        , beforeInstall ? ""
        , successMessage ? ""
        ,
        }:
        pkgs.writeShellApplication {
          inherit name;
          runtimeInputs = [
            pkgs.coreutils
            pkgs.pnpm
            pkgs.nodejs_24
            pkgs.bun
          ];
          text = ''
            export PNPM_HOME="${pnpmHome}"
            export PNPM_STORE_DIR="${pnpmStoreDir}"
            export PATH="${pkgs.nodejs_24}/bin:${pkgs.pnpm}/bin:${pkgs.bun}/bin:${pnpmGlobalBinDir}:$PATH"
            state_dir="${stateDir}"
            npm_globals_dir="''${NPM_GLOBALS_DIR:-''${1:-${npmGlobalsRepoDir}}}"

            mkdir -p "$PNPM_HOME/bin" "$PNPM_STORE_DIR" "$state_dir"

            if [ ! -f "$npm_globals_dir/${requiredFile}" ]; then
              echo "ERROR: ${requiredFile} not found in: $npm_globals_dir" >&2
              echo "${missingHint}" >&2
              exit 1
            fi

            rm -rf "$npm_globals_dir/node_modules"

            ${beforeInstall}

            ${installEnv "$npm_globals_dir/pnpm-lock.yaml"}

            ${installNpmGlobalPackagesScript}/bin/install-npm-global-packages

            ${successMessage}
          '';
        };

      updateNodePackages = mkPnpmGlobalsCommand {
        name = "pnpm-global-update";
        requiredFile = "package.json";
        missingHint = "Pass an explicit directory: pnpm-global-update /path/to/modules/development/npm-globals";
        beforeInstall = ''
          echo "Refreshing pnpm lockfile from pinned package.json versions..."
          (
            cd "$npm_globals_dir"
            pnpm install --lockfile-only
          )
        '';
        successMessage = ''
          echo ""
          echo "Lockfile refreshed and global npm packages updated."
          echo "Review and commit lockfile changes in: $npm_globals_dir/pnpm-lock.yaml"
        '';
      };

      upgradeNodePackages = mkPnpmGlobalsCommand {
        name = "pnpm-global-upgrade";
        requiredFile = "package.json";
        missingHint = "Pass an explicit directory: pnpm-global-upgrade /path/to/modules/development/npm-globals";
        beforeInstall = ''
          echo "Choose upgrades interactively (including majors) ..."
          (
            cd "$npm_globals_dir"
            pnpm update --interactive --latest
          )
        '';
        successMessage = ''
          echo ""
          echo "Interactive upgrade complete. Review and commit package.json + pnpm-lock.yaml in: $npm_globals_dir"
        '';
      };

      approveNodePackageBuilds = mkPnpmGlobalsCommand {
        name = "pnpm-global-approve-builds";
        requiredFile = "pnpm-workspace.yaml";
        missingHint = "Run this from the npm-globals checkout containing pnpm-workspace.yaml.";
        beforeInstall = ''
          echo "Review dependency build scripts..."
          (
            cd "$npm_globals_dir"
            # pnpm stores pending-build metadata in node_modules/.modules.yaml.
            trap 'rm -rf node_modules' EXIT
            pnpm install --frozen-lockfile --prod --ignore-scripts=false
            pnpm approve-builds
          )
        '';
        successMessage = ''
          echo ""
          echo "Build approvals applied. Review and commit pnpm-workspace.yaml + pnpm-lock.yaml in: $npm_globals_dir"
        '';
      };

      installNodePackages = mkPnpmGlobalsCommand {
        name = "pnpm-global-install";
        requiredFile = "pnpm-lock.yaml";
        missingHint = "Run 'pnpm-global-update' to generate it from package.json.";
      };

      updateNpmGlobalsAfterLogin = pkgs.writeShellApplication {
        name = "update-npm-globals-after-login";
        runtimeInputs = [
          pkgs.systemd
          pkgs.glibc.bin
        ];
        text = ''
          ${installEnv "${config.home.homeDirectory}/nixos/modules/development/npm-globals/pnpm-lock.yaml"}
          export PNPM_GLOBALS_ACTIVATION=1
          export PNPM_GLOBALS_NON_BLOCKING=1
          ${installNpmGlobalPackagesScript}/bin/install-npm-global-packages
        '';
      };
    in
    {
      home = {
        packages = [
          updateNodePackages
          upgradeNodePackages
          approveNodePackageBuilds
          installNodePackages
        ];

        sessionVariables = {
          PNPM_HOME = pnpmHome;
          PNPM_STORE_DIR = pnpmStoreDir;
          NPM_GLOBALS_BIN_DIR = pnpmGlobalBinDir;
        };

        sessionPath = [
          "$HOME/.local/bin"
          "/etc/profiles/per-user/$USER/bin"
          pnpmGlobalBinDir
        ];

        activation.installNpmGlobalPackages = lib.hm.dag.entryAfter [ "writeBoundary" ] ''
          if [ -n "''${oldGenPath:-}" ] && [ "''${oldGenPath}" = "''${newGenPath:-}" ]; then
            echo "Home Manager generation unchanged, skipping npm global update"
          ${lib.optionalString pkgs.stdenv.hostPlatform.isLinux ''
            elif ! ${pkgs.systemd}/bin/systemctl --user show --property=Version --value >/dev/null 2>&1; then
              echo "User systemd manager unavailable; deferring npm global update until login"
          ''}
          else
            ${installEnv "${config.home.homeDirectory}/nixos/modules/development/npm-globals/pnpm-lock.yaml"}
            export PNPM_GLOBALS_ACTIVATION=1
            export PNPM_GLOBALS_NON_BLOCKING=1
            ${installNpmGlobalPackagesScript}/bin/install-npm-global-packages || echo "WARNING: Failed to install/update npm global packages." >&2
          fi
        '';
      };

      systemd.user = lib.mkIf pkgs.stdenv.hostPlatform.isLinux {
        services.npm-globals-update = {
          Unit.Description = "Update managed npm global packages";
          Service = {
            Type = "oneshot";
            ExecStart = lib.getExe updateNpmGlobalsAfterLogin;
          };
        };

        timers.npm-globals-update = {
          Unit.Description = "Update managed npm global packages after login";
          Timer.OnStartupSec = "5s";
          Install.WantedBy = [ "timers.target" ];
        };
      };
    };
}

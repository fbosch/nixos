# NixOS flake task runner
# Usage: just <recipe>
#
# Recipes run in a plain shell so they stay usable when the network is down.
# Recipes needing the flake dev shell opt in with `nix develop -c`.

# List available recipes
default:
    @just --list

# Build the rvn-pc NixOS configuration
[group('build')]
build-pc:
    nh os build .#rvn-pc

# Build the rvn-srv NixOS configuration
[group('build')]
build-srv:
    nh os build .#rvn-srv

# Build custom container images for helium
[group('build')]
build-helium:
    sudo build-helium-images

# Build all custom container images
[group('build')]
build-images: build-helium

# Pre-pull the pinned PriceGhost PostgreSQL image before a server switch
[group('build')]
pull-priceghost-postgres:
    sudo podman pull "$(nix eval --raw --impure --expr 'let flake = builtins.getFlake (toString ./.); in flake.nixosConfigurations.rvn-srv.config.services."priceghost-container".postgresImage')"

# Push a Nix closure to Attic (defaults to current host system)
[group('build')]
push-attic $target='' $jobs='3':
    nix develop -c bash -euo pipefail -c 'if [[ -z $target ]]; then target=".#nixosConfigurations.$(hostname).config.system.build.toplevel"; fi; nix path-info -r "$target" | attic push --jobs "$jobs" --no-closure nix-cache --stdin'

# Build all local Hyprland plugins and run their regression tests
[group('checks')]
check-hyprland-plugins:
    nix build .#checks.x86_64-linux.hyprland-plugins --no-link --print-build-logs

# Generate the Hyprland plugin compilation database for clangd
[group('setup')]
configure-hyprland-plugins:
    nix develop .#hyprland-plugins -c cmake --fresh -S pkgs/by-name/hyprland-plugins -B pkgs/by-name/hyprland-plugins/build -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTING=ON

# Validate documented service ports against rvn-srv declarations
[group('checks')]
check-service-ports:
    nix build --no-link --no-write-lock-file --print-build-logs ".#checks.$(nix eval --impure --raw --expr builtins.currentSystem).service-ports"

# Regenerate the documented rvn-srv service ports
[group('checks')]
update-service-ports:
    nix run --no-write-lock-file .#update-service-ports
# Format all files
[group('checks')]
fmt:
    nix run .#fmt -- --no-cache

# Run formatting, repository lint, and shell contract checks
[group('checks')]
lint:
    nix run .#lint

# Ensure one configured NAS share is mounted on this client
[group('network')]
ensure-nas-mount $share:
    #!/usr/bin/env bash
    set -euo pipefail
    if [[ ! $share =~ ^[a-zA-Z0-9][a-zA-Z0-9._-]*$ ]]; then
        printf 'Expected a NAS share name, not a path: %s\n' "$share" >&2
        exit 1
    fi
    mountpoint="/mnt/nas/$share"
    unit=$(systemd-escape --path --suffix=mount "$mountpoint")
    properties=$(systemctl show --property=LoadState,Where,What,Type "$unit")
    load_state= where= source= type=
    while IFS='=' read -r key value; do
        case "$key" in
            LoadState) load_state=$value ;;
            Where) where=$value ;;
            What) source=$value ;;
            Type) type=$value ;;
        esac
    done <<< "$properties"
    if [[ $load_state != loaded || $where != "$mountpoint" || -z $source || ! $type =~ ^(cifs|nfs|nfs4)$ ]]; then
        printf 'No configured SMB or NFS mount for %s\n' "$mountpoint" >&2
        exit 1
    fi

    current_mount() {
        findmnt --mountpoint "$mountpoint" --nocanonicalize --uniq --raw --noheadings --output SOURCE,FSTYPE
    }
    expected_mount() {
        [[ $1 == "$source $type" || ( $type == nfs && $1 == "$source nfs4" ) ]]
    }

    mounted=$(current_mount) || mounted=
    if ! expected_mount "$mounted"; then
        if [[ -n $mounted && $mounted != *' autofs' ]]; then
            printf 'Unexpected mount at %s: %s\n' "$mountpoint" "$mounted" >&2
            exit 1
        fi
        if systemctl is-failed --quiet "$unit"; then
            sudo systemctl reset-failed "$unit"
        fi
        sudo systemctl start "$unit"
        mounted=$(current_mount) || mounted=
        if ! expected_mount "$mounted"; then
            printf 'Expected %s (%s) at %s, found: %s\n' "$source" "$type" "$mountpoint" "${mounted:-nothing}" >&2
            exit 1
        fi
    fi
    printf '%s mounted at %s\n' "$source" "$mountpoint"

# Measure rvn-pc package power and cooling at increasing CPU load (85°C cutoff)
[group('diagnostics')]
cpu-thermals:
    sudo /run/current-system/sw/bin/python3 -I scripts/maintenance/cpu-thermals.py

# Collect read-only Atticd and SQLite lock diagnostics from rvn-srv's repository clone
[group('diagnostics')]
atticd-diagnose $host='srv':
    ssh -tt -o BatchMode=yes "$host" 'bash ~/nixos/scripts/maintenance/atticd-diagnose.sh'

# Interactively inspect disk usage and reclaim Nix garbage or Trash contents
[group('maintenance')]
cleanup-disk:
    nix develop -c bash ./scripts/maintenance/cleanup-disk.sh

# Download the Parakeet ONNX model used by hyprwhspr-rs
[group('maintenance')]
download-hyprwhspr-parakeet $target='':
    bash ./scripts/desktop/download-hyprwhspr-parakeet-model.sh ${target:+"$target"}


# Manage local recovery archives; verify, compare, and restore accept an ID or --latest
[group('maintenance')]
recovery $operation='help' $backup_selector='' $approval='':
    sudo bash ./scripts/recovery/local-host-recovery.sh "$operation" ${backup_selector:+"$backup_selector"} ${approval:+"$approval"}


# Rotate the encrypted GPG backup release asset in the private backup repo
[group('maintenance')]
[positional-arguments]
rotate-gpg-release *args:
    nix run .#rotate-gpg-release -- "$@"

# Verify the GPG backup release asset decrypts and unlocks; accepts --backup-only, --repo <owner/name>, or --file <path>
[group('maintenance')]
[positional-arguments]
verify-gpg-release *args:
    nix run .#verify-gpg-release -- "$@"

# Sync SDDM wallpaper from hyprpaper config
[group('maintenance')]
sync-wallpaper $config='' $output='' $monitor='':
    bash ./scripts/desktop/sync-wallpaper.sh "$config" "$output" "$monitor"

# Update GitHub avatar hash in flake metadata
[group('maintenance')]
update-avatar:
    bash ./scripts/maintenance/update-avatar.sh

# Add/update current host age key in .sops.yaml and re-encrypt secrets
[group('maintenance')]
update-host-age-key:
    bash ./scripts/bootstrap/bootstrap-age.sh

# Update a local by-name package (optionally pass a package name)
[group('maintenance')]
update-local-package $package='':
    bash ./scripts/packages/update-local-package.sh ${package:+"$package"}

# Re-encrypt all secrets with current .sops.yaml recipients
[group('maintenance')]
update-sops-keys:
    bash ./scripts/maintenance/update-sops-keys.sh

# Show local DNS resolver and service diagnostics
[group('network')]
dns-status $domain='example.com':
    bash ./scripts/network/dns-status.sh "$domain"

# Show network, DNS, and VPN health diagnostics
[group('network')]
network-status $domain='example.com':
    bash ./scripts/network/network-status.sh "$domain"

# Compare public Cloudflare DNS against the system resolver
[group('network')]
network-recovery-check $domain='example.com':
    bash ./scripts/network/network-recovery-check.sh "$domain"

# Align running Mullvad settings with services.mullvad-vpn.runtimeSettings, then verify DNS
[group('network')]
network-restore-dns $domain='example.com':
    bash ./scripts/network/network-restore-dns.sh "$domain"

# Restart local DNS services (Mullvad-aware), then verify public and system DNS
[group('network')]
network-restart-dns $domain='example.com':
    sudo bash ./scripts/network/network-recover.sh dns "$domain"

# Restart NetworkManager and local DNS services (Mullvad-aware), then verify connectivity
[group('network')]
network-reset $domain='example.com':
    sudo bash ./scripts/network/network-recover.sh full "$domain"

# Register U2F key for current user (optionally set rp=pam://rvn-pc)
[group('setup')]
setup-u2f $rp='':
    bash ./scripts/maintenance/setup-u2f.sh ${rp:+"$rp"}

# Install flake-managed pre-commit hooks
[group('setup')]
install-hooks:
    bash ./scripts/dev/install-git-hooks.sh

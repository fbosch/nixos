{ config, lib, ... }:
let
  ethernet = "enp0s31f6";
  ifb = "ifb-cake";
  lan = "192.168.1.0/24";
in
{
  flake.modules.nixos."hosts/rvn-pc/platform" = { hostMeta, pkgs, ... }: {
    networking = {
      hostName = "rvn-pc";
      networkmanager = {
        # Keep DHCP-provided DNS out of resolv.conf so all lookups use dnsmasq.
        dns = lib.mkForce "none";
        unmanaged = [ "interface-name:${ifb}" ];
        dispatcherScripts = [
          {
            source = pkgs.writeShellScript "rvn-cake-dispatcher" ''
              case "$1:$2" in
                ${ethernet}:up) ${pkgs.systemd}/bin/systemctl --no-block restart rvn-cake.service ;;
                ${ethernet}:down) ${pkgs.systemd}/bin/systemctl --no-block stop rvn-cake.service ;;
              esac
            '';
          }
        ];
      };
      # Single funnel through dnsmasq: the Synology zone is answered locally,
      # everything else resolves via NextDNS (DoH through the Mullvad tunnel).
      nameservers = [ "127.0.0.1" ];
      timeServers = [ "time.nist.gov" ];
    };

    systemd.services.rvn-cake = {
      description = "Shape non-LAN IPv4 traffic on ${ethernet} with CAKE";
      # Also start on rebuild when NetworkManager has already emitted the up event.
      wantedBy = [ "multi-user.target" ];
      after = [ "NetworkManager.service" ];
      unitConfig.ConditionPathExists = "/sys/class/net/${ethernet}";
      path = [ pkgs.iproute2 pkgs.gnugrep ];
      serviceConfig = {
        Type = "oneshot";
        RemainAfterExit = true;
        RuntimeDirectory = "rvn-cake";
        CapabilityBoundingSet = [ "CAP_NET_ADMIN" ];
      };
      script = ''
        set -eu
        ip link add ${ifb} type ifb
        touch "$RUNTIME_DIRECTORY/ifb"
        tc qdisc replace dev ${ifb} root handle ca4: cake bandwidth 400mbit besteffort ethernet ingress
        ip link set ${ifb} up

        # Serve capped CAKE first so a saturated LAN cannot starve internet traffic.
        # Default to the second band (FQ-CoDel) for LAN, IPv6 and link-layer traffic.
        tc qdisc add dev ${ethernet} root handle ca1: prio bands 2 priomap 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1 1
        touch "$RUNTIME_DIRECTORY/root"
        tc qdisc replace dev ${ethernet} parent ca1:1 handle ca2: cake bandwidth 430mbit besteffort ethernet
        tc qdisc replace dev ${ethernet} parent ca1:2 handle ca3: fq_codel
        tc filter add dev ${ethernet} parent ca1: protocol ip pref 10 flower skip_hw dst_ip ${lan} classid ca1:2
        tc filter add dev ${ethernet} parent ca1: protocol ip pref 20 matchall skip_hw classid ca1:1

        tc qdisc add dev ${ethernet} handle ffff: ingress
        touch "$RUNTIME_DIRECTORY/ingress"
        tc filter add dev ${ethernet} ingress protocol ip pref 10 flower skip_hw src_ip ${lan} action pass
        tc filter add dev ${ethernet} ingress protocol ip pref 20 matchall skip_hw action mirred egress redirect dev ${ifb}
      '';
      # ExecStopPost runs even on partial startup. Only undo successful additions.
      postStop = ''
        failed=0
        if test -e "$RUNTIME_DIRECTORY/ingress" && tc qdisc show dev ${ethernet} | grep -q '^qdisc ingress ffff:'; then
          tc qdisc del dev ${ethernet} ingress || failed=1
        fi
        if test -e "$RUNTIME_DIRECTORY/root" && tc qdisc show dev ${ethernet} | grep -q '^qdisc prio ca1: root'; then
          tc qdisc del dev ${ethernet} root handle ca1: || failed=1
        fi
        if test -e "$RUNTIME_DIRECTORY/ifb" && ip link show ${ifb} >/dev/null 2>&1; then
          ip link del ${ifb} || failed=1
        fi
        exit "$failed"
      '';
    };
    services.tailscale.extraSetFlags = [ "--accept-dns=false" ];

    services = {
      dnsmasq = {
        enable = true;
        resolveLocalQueries = false;
        settings = {
          no-resolv = true;
          strict-order = true;
          listen-address = "127.0.0.1";
          bind-interfaces = true;
          cache-size = 4096;
          address = [
            "/${config.flake.meta.synology.domain}/${config.flake.meta.nas.ipAddress}"
          ];
          #
          # DNS flow (strict-order):
          #
          #   query 127.0.0.1:53
          #          │
          #          v
          #   ┌──────────────────┐   Synology zone
          #   │     dnsmasq      │──────────────────> 192.168.1.2 (local answer)
          #   └────────┬─────────┘
          #            │ everything else, in order
          #            v
          #   192.168.1.46 ──fail──> 192.168.1.202 ──fail──> 127.0.0.1:5553
          #                                                       │
          #                                                       v
          #                                                 NextDNS (DoH)
          #
          server = hostMeta.dnsServers ++ [ "127.0.0.1#5553" ];
        };
      };

      nextdns = {
        enable = true;
        listenAddress = "127.0.0.1:5553";
      };
    };
  };
}

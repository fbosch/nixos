{
  flake.modules.nixos."services/home-assistant" =
    { config
    , lib
    , pkgs
    , ...
    }:
    {
      config = {
        services = {
          exposedPorts = lib.mkAfter [
            {
              service = "home-assistant";
              tcpPorts = [ 8123 ];
            }
          ];

          startupPolicy.applications.home-assistant = {
            tier = lib.mkDefault "background";
            units = [
              {
                name = "home-assistant.service";
                provider = "nixos";
              }
            ];
          };

          home-assistant = {
            enable = lib.mkDefault true;

            # Configuration directory
            configDir = "/var/lib/hass";

            package = pkgs.home-assistant.override {
              packageOverrides = self: super: {
                pyicloud = super.pyicloud.overrideAttrs (old: {
                  nativeBuildInputs = (old.nativeBuildInputs or [ ]) ++ [ self.pytest-timeout ];
                  postPatch = (old.postPatch or "") + ''
                    substituteInPlace tests/test_cmdline.py \
                      --replace-fail '@pytest.mark.timeout(10)' '@pytest.mark.timeout(30)'
                  '';
                  # The upstream suite writes pytest cache files under the read-only source tree.
                  # Its reminders subgroup test also needs a longer per-test timeout on this host.
                  pytestFlags = (old.pytestFlags or [ ]) ++ [
                    "-p"
                    "no:cacheprovider"
                    "--timeout=30"
                  ];
                });
              };
            };

            extraPackages =
              python3Packages: with python3Packages; [
                # Common integrations
                aiohue # Philips Hue
                aiohomekit # HomeKit Controller
                pyatv # Apple TV
                pychromecast # Chromecast / Google Cast
                gtts # Google Text-to-Speech
                python-otbr-api # Thread support
                roombapy # iRobot Roomba
                isal
                zlib-ng
              ];

            # Extra components to enable
            extraComponents = [
              "default_config"
              "met"
              "esphome"
              "mqtt"
              "nest"
              "samsungtv"
              "cast"
              "wake_on_lan"
              "apple_tv"
              "tuya"
              "pi_hole"
              "synology_dsm"
              "roomba"
              "glances"
              "withings"
              "icloud"
            ];

            # Configuration.yaml content
            config = {
              default_config = { };

              http = {
                server_port = 8123;
                use_x_forwarded_for = true;
                # Loopback only: no on-host reverse proxy fronts HA directly.
                trusted_proxies = [
                  "127.0.0.1"
                  "::1"
                ];
              };

              homeassistant = {
                name = "Home";
              };

              frontend = { };

              automation = "!include automations.yaml";
            };
          };

          # Optional: Enable mDNS for .local domain discovery
          avahi = {
            enable = true;
            nssmdns4 = true;
            publish = {
              enable = true;
              addresses = true;
              domain = true;
              workstation = true;
            };
          };
        };

        # Open firewall for Home Assistant web interface
        networking.firewall.allowedTCPPorts = [ 8123 ];

        # Ensure the service starts after network is ready
        systemd.services.home-assistant = {
          after = [ "network-online.target" ];
          wants = [ "network-online.target" ];
        };
      };
    };
}

{
  flake.modules.nixos."hardware/fancontrol" =
    { config, lib, pkgs, ... }:
    let
      curve = config.hardware.krakenX3.pumpCurve;
      curveArgs = lib.concatMapStringsSep " "
        (point: "${toString point.temperature} ${toString point.duty}")
        curve;
      vendor = "1e71";
      product = "2007";
    in
    {
      options.hardware.krakenX3.pumpCurve = lib.mkOption {
        type = lib.types.listOf (lib.types.submodule {
          options = {
            temperature = lib.mkOption { type = lib.types.ints.between 20 59; };
            duty = lib.mkOption { type = lib.types.ints.between 20 100; };
          };
        });
        default = [ ];
        description = "Kraken X-series coolant temperature (°C) and pump duty (%) points. An empty list leaves the device unchanged.";
      };

      config = lib.mkMerge [
        {
          environment.systemPackages = with pkgs; [
            liquidctl
            lm_sensors
          ];
          services.udev.packages = [ pkgs.liquidctl ];
        }
        (lib.mkIf (curve != [ ]) {
          assertions = [
            {
              assertion = lib.all lib.id
                (lib.zipListsWith
                  (a: b: a.temperature < b.temperature && a.duty <= b.duty)
                  curve
                  (builtins.tail curve)) && (lib.last curve).duty == 100;
              message = "Kraken pump temperatures must increase, with nondecreasing duty ending at 100%.";
            }
          ];

          # Wait for the HID driver to initialize the cooler, not just USB enumeration.
          services.udev.extraRules = ''
            ACTION=="add", SUBSYSTEM=="hwmon", ATTR{name}=="x53", ATTRS{idVendor}=="${vendor}", ATTRS{idProduct}=="${product}", TAG+="systemd", ENV{SYSTEMD_WANTS}+="kraken-pump.service"
          '';

          systemd.services.kraken-pump = {
            description = "Apply NZXT Kraken X-series coolant-based pump curve";
            wantedBy = [ "multi-user.target" ];
            unitConfig.ConditionPathExistsGlob = "/sys/bus/hid/devices/0003:${lib.toUpper vendor}:${product}.*/hwmon/hwmon*/pwm1";
            serviceConfig = {
              Type = "oneshot";
              # Send the complete curve in one USB report rather than rewriting each hwmon point.
              ExecStart = "${pkgs.liquidctl}/bin/liquidctl --vendor 0x${vendor} --product 0x${product} --direct-access set pump speed ${curveArgs}";
              TimeoutStartSec = 15;
            };
          };

          powerManagement.resumeCommands = ''
            ${pkgs.systemd}/bin/systemctl --no-block start kraken-pump.service
          '';
        })
      ];
    };
}

{
  flake.modules.nixos.desktop =
    { config, pkgs, ... }:
    {
      security.rtkit.enable = true;

      environment.systemPackages = [
        pkgs.wiremix
        config.services.pipewire.package.jack
      ];
      services.pipewire = {
        enable = true;
        alsa.enable = true;
        alsa.support32Bit = true;
        pulse.enable = true;
      };
    };
}

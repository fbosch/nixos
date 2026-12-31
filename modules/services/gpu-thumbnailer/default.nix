{
  flake.modules.nixos."services/gpu-thumbnailer" =
    { pkgs, ... }:
    let
      worker = pkgs.stdenv.mkDerivation {
        pname = "gpu-thumbnailer";
        version = "1";
        dontUnpack = true;
        buildInputs = with pkgs; [ ffmpeg libexif libjpeg_turbo ];
        buildPhase = ''
          $CC -D_GNU_SOURCE -O2 -Wall -Werror ${./worker.c} -o gpu-thumbnailer \
            -lavfilter -lavformat -lavcodec -lavutil -lswscale -lexif -lturbojpeg
        '';
        installPhase = ''
          install -Dm755 gpu-thumbnailer "$out/bin/gpu-thumbnailer"
        '';
      };
      # Only the activation socket and read-only input FDs cross the sandbox.
      launch = pkgs.writeShellScript "gpu-thumbnailer-sandbox" ''
        exec ${pkgs.bubblewrap}/bin/bwrap \
          --unshare-all --unshare-user --disable-userns --die-with-parent \
          --clearenv --setenv LD_LIBRARY_PATH /run/opengl-driver/lib \
          --bind "$CACHE_DIRECTORY" /cuda-cache --setenv CUDA_CACHE_PATH /cuda-cache \
          --setenv FFMPEG ${pkgs.ffmpeg}/bin/ffmpeg \
          --ro-bind /nix/store /nix/store --proc /proc --dev /dev --tmpfs /tmp \
          --ro-bind-try /run/opengl-driver /run/opengl-driver \
          --dev-bind-try /dev/nvidiactl /dev/nvidiactl \
          --dev-bind-try /dev/nvidia0 /dev/nvidia0 \
          --dev-bind-try /dev/nvidia-uvm /dev/nvidia-uvm \
          ${worker}/bin/gpu-thumbnailer
      '';
    in
    {
      systemd.user = {
        sockets.gpu-thumbnailer = {
          description = "Nemo media thumbnail requests";
          wantedBy = [ "sockets.target" ];
          socketConfig = {
            ListenSequentialPacket = "%t/nemo-media.sock";
            SocketMode = "0600";
            Backlog = 8;
            RemoveOnStop = true;
          };
        };
        services.gpu-thumbnailer = {
          description = "On-demand Nemo media thumbnails";
          serviceConfig = {
            ExecStart = "${launch}";
            NoNewPrivileges = true;
            Nice = 10;
            MemoryMax = "768M";
            CacheDirectory = "gpu-thumbnailer";
            CacheDirectoryMode = "0700";
            TasksMax = 32;
            LimitCORE = 0;
            UMask = "0077";
          };
        };
      };
    };
}

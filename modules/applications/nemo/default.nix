{
  flake.modules.nixos.applications =
    { config, lib, pkgs, ... }:
    let
      nemo = pkgs.nemo.overrideAttrs (old: {
        buildInputs = old.buildInputs ++ [ pkgs.tinysparql ];
        mesonFlags = old.mesonFlags ++ [ "-Dtracker=true" ];
        patches = (old.patches or [ ]) ++ [ ./patches/vim-navigation.patch ];
        # Cinnamon probes PATH before sandboxing the fallback thumbnailers.
        preFixup = (old.preFixup or "") + lib.optionalString (config.systemd.user.sockets ? gpu-thumbnailer) ''
          gappsWrapperArgs+=(--prefix PATH : ${lib.makeBinPath [ pkgs.bubblewrap ]})
        '';
        # Nemo's Tracker backend otherwise treats filename searches as case-sensitive.
        postPatch = (old.postPatch or "") + ''
          substituteInPlace libnemo-private/nemo-search-engine-tracker.c \
            --replace-fail \
            ' FILTER (contains(?fileName,' \
            ' FILTER (contains(lcase(?fileName), lcase('
          sed -i '0,/g_string_append (sparql, ")");/s//g_string_append (sparql, "))");/' libnemo-private/nemo-search-engine-tracker.c
        '' + lib.optionalString (config.systemd.user.sockets ? gpu-thumbnailer) ''
          cp ${./media-thumbnail.h} libnemo-private/media-thumbnail.h
          substituteInPlace libnemo-private/nemo-thumbnails.c \
            --replace-fail '#include "nemo-file-private.h"' '#include "nemo-file-private.h"
          #include "media-thumbnail.h"' \
            --replace-fail 'pixbuf = gnome_desktop_thumbnail_factory_generate_thumbnail (' \
            'pixbuf = media_thumbnail (image_uri, info->mime_type);
              if (!pixbuf)
                  pixbuf = gnome_desktop_thumbnail_factory_generate_thumbnail ('
        '';
      });
    in
    {
      services.gnome.localsearch.enable = true;

      environment.systemPackages = with pkgs; [
        (nemo-with-extensions.override {
          inherit nemo;
          extensions = [
            local.nemo-image-converter
            pkgs.nemo-fileroller
          ];
        })

        file-roller
        zip
        p7zip
        unrar
      ];
    };

  flake.modules.homeManager.applications =
    { pkgs, ... }:
    {
      xdg.configFile."gtk-3.0/gtk.css".source = ./css/gtk.css;
      xdg.configFile."gtk-3.0/nemo-transparency.css".source = ./css/nemo-transparency.css;

      home.sessionVariables = {
        XDG_DATA_DIRS = "$XDG_DATA_DIRS:${pkgs.nemo-with-extensions}/share/gsettings-schemas";
      };
    };
}

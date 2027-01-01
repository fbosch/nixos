{ inputs, ... }:
{
  perSystem =
    { config
    , lib
    , pkgs
    , system
    , ...
    }:
    lib.optionalAttrs (system == "x86_64-linux") (
      let
        plugins = lib.filterAttrs (name: _: lib.hasPrefix "hyprland-plugins/" name) config.packages;
        hyprland = inputs.hyprland.packages.${system}.hyprland;
        hyprlandPkgs = import inputs.hyprland.inputs.nixpkgs { inherit system; };
      in
      {
        checks.hyprland-plugins = pkgs.linkFarm "hyprland-plugins" (
          lib.mapAttrsToList
            (_: plugin: {
              name = plugin.pname;
              path = plugin;
            })
            plugins
        );
        devShells.hyprland-plugins = (hyprlandPkgs.mkShell.override { inherit (hyprland) stdenv; }) {
          inputsFrom = lib.attrValues plugins;
        };
      }
    );

  flake.modules = {
    homeManager.desktop = {
      dconf.settings."org/gnome/desktop/interface".toolkit-accessibility = true;
    };

    nixos = {
      desktop =
        { config
        , lib
        , pkgs
        , ...
        }:
        let
          inherit (pkgs.stdenv.hostPlatform) system;

          adaptiveSoftShadowPlugin = pkgs.local."hyprland-plugins/adaptive-soft-shadow";
          anrTagIgnorePlugin = pkgs.local."hyprland-plugins/anr-tag-ignore";
          luaWithSocket = pkgs.luajit.withPackages (ps: [ ps.luasocket ]);
          hyprland = inputs.hyprland.packages.${system}.hyprland;
          # Keep the upstream watchdog and skip nixGL detection on NixOS.
          hyprlandPackage = lib.makeOverridable pkgs.symlinkJoin {
            name = "${hyprland.name}-native";
            paths = [ hyprland ];
            inherit (hyprland) version meta;
            passthru = {
              inherit (hyprland) man dev;
              providedSessions = [ "hyprland" ];
            };
            postBuild = ''
              entry=share/wayland-sessions/hyprland.desktop
              unlink "$out/$entry"
              rm -f "$out/share/wayland-sessions/hyprland-uwsm.desktop"
              substitute "${hyprland}/$entry" "$out/$entry" \
                --replace-fail 'Exec=${hyprland}/bin/start-hyprland' 'Exec=${hyprland}/bin/start-hyprland --no-nixgl'
            '';
          };
          cursorOutlinePlugin = pkgs.local."hyprland-plugins/cursor-outline";
          customLayoutResizePlugin = pkgs.local."hyprland-plugins/custom-layout-resize";
          focusAnimationPlugin = pkgs.local."hyprland-plugins/focus-animation";
          insetBorderPlugin = pkgs.local."hyprland-plugins/inset-border";
          pointerEdgeHooksPlugin = pkgs.local."hyprland-plugins/pointer-edge-hooks";
          persistentPositionPlugin = pkgs.local."hyprland-plugins/persistent-position";
          transientPlacementPlugin = pkgs.local."hyprland-plugins/transient-placement";
          windowInteractionHooksPlugin = pkgs.local."hyprland-plugins/window-interaction-hooks";
          xdgDesktopPortalHyprlandPackage =
            inputs.hyprland.packages.${system}.xdg-desktop-portal-hyprland;
        in
        {
          nix.settings = {
            extra-substituters = [ "https://hyprland.cachix.org" ];
            extra-trusted-public-keys = [
              "hyprland.cachix.org-1:a7pgxzMz7+chwVL3/pzj6jIBMioiJM7ypFP8PwtkuGc="
            ];
          };

          xdg.portal = {
            enable = true;
            xdgOpenUsePortal = true;
            extraPortals = [
              xdgDesktopPortalHyprlandPackage
              pkgs.xdg-desktop-portal-gtk
            ];
            config = {
              hyprland = {
                default = [
                  "hyprland"
                  "gtk"
                ];
                "org.freedesktop.impl.portal.Secret" = [ "gnome-keyring" ];
              };
            };
          };

          programs.hyprland = {
            enable = true;
            package = hyprlandPackage;
            portalPackage = xdgDesktopPortalHyprlandPackage;
            xwayland.enable = true;
          };

          # Expose semantic UI bounds (ags)
          services.gnome.at-spi2-core.enable = true;

          services.dbus.implementation = "broker";
          systemd = {
            packages = [ hyprlandPackage ];
            # Hyprland manages the graphical target but doesn't pull in XDG autostart.
            user.targets.hyprland-session = {
              overrideStrategy = "asDropin";
              wants = [ "xdg-desktop-autostart.target" ];
              before = [ "xdg-desktop-autostart.target" ];
              unitConfig.PropagatesStopTo = "xdg-desktop-autostart.target";
            };
            tmpfiles.rules = [
              "d /usr/share 0755 root root - -"
              "d /usr/share/hypr 0755 root root - -"
              "L+ /usr/share/hypr/stubs - - - - ${hyprlandPackage}/share/hypr/stubs"
            ];
          };

          environment = {
            sessionVariables = {
              EMOJI_FONT = "Apple Color Emoji";
              XCURSOR_THEME = "Win11OSX";
              XCURSOR_SIZE = "24";
              NIXOS_OZONE_WL = "1";
              GDK_BACKEND = "wayland,x11";
              GSK_RENDERER = "ngl";
              ADW_DEBUG_COLOR_SCHEME = "prefer-dark";
              WLR_NO_HARDWARE_CURSORS = "1";
              HYPR_ADAPTIVE_SOFT_SHADOW_PLUGIN = "${adaptiveSoftShadowPlugin}/lib/libadaptive-soft-shadow.so";
              HYPR_ANR_TAG_IGNORE_PLUGIN = "${anrTagIgnorePlugin}/lib/libanr-tag-ignore.so";
              HYPR_CURSOR_OUTLINE_PLUGIN = "${cursorOutlinePlugin}/lib/libcursor-outline.so";
              HYPR_CUSTOM_LAYOUT_RESIZE_PLUGIN = "${customLayoutResizePlugin}/lib/libcustom-layout-resize.so";
              HYPR_FOCUS_ANIMATION_PLUGIN = "${focusAnimationPlugin}/lib/libfocus-animation.so";
              HYPR_INSET_BORDER_PLUGIN = "${insetBorderPlugin}/lib/libinset-border.so";
              HYPR_POINTER_EDGE_HOOKS_PLUGIN = "${pointerEdgeHooksPlugin}/lib/libpointer-edge-hooks.so";
              HYPR_PERSISTENT_POSITION_PLUGIN = "${persistentPositionPlugin}/lib/libpersistent-position.so";
              HYPR_TRANSIENT_PLACEMENT_PLUGIN = "${transientPlacementPlugin}/lib/libtransient-placement.so";
              HYPR_PERSISTENT_POSITION_ENABLED = "1";
              HYPR_WINDOW_INTERACTION_HOOKS_PLUGIN = "${windowInteractionHooksPlugin}/lib/libwindow-interaction-hooks.so";
              __GL_GSYNC_ALLOWED = "1";
              __GL_VRR_ALLOWED = "1";
              QT_QPA_PLATFORM = "wayland;xcb";
              QT_IM_MODULE = "wayland";
              __JAVA_AWT_WM_NONREPARENTING = "1";
              MOZ_ENABLE_WAYLAND = "1";
              XDG_SESSION_TYPE = "wayland";
            };

            systemPackages = [
              adaptiveSoftShadowPlugin
              anrTagIgnorePlugin
              cursorOutlinePlugin
              customLayoutResizePlugin
              focusAnimationPlugin
              insetBorderPlugin
              pointerEdgeHooksPlugin
              persistentPositionPlugin
              transientPlacementPlugin
              windowInteractionHooksPlugin
              (if config.networking.hostName == "rvn-pc" then pkgs.swaybg else inputs.hyprpaper.packages.${system}.hyprpaper)
              pkgs.hyprprop
              pkgs.hyprpicker
              pkgs.grim
              # Atspi's GJS binding depends on the DBus typelib.
              pkgs.gobject-introspection-unwrapped
              pkgs.gsettings-desktop-schemas
              luaWithSocket
              inputs.hyprland-contrib.packages.${system}.grimblast
              inputs.hyprlock.packages.${system}.hyprlock
              inputs.hypridle.packages.${system}.hypridle
              inputs.hyprsunset.packages.${system}.hyprsunset
              pkgs.hyprshutdown
            ];
          };

          security.pam.services = {
            hyprland.enableGnomeKeyring = true;
            hyprlock = {
              enableGnomeKeyring = true;
            };
            hypridle = { };
          };
        };

      "desktop/hyprwhspr-rs" =
        { pkgs, ... }:
        {
          services.hyprwhspr-rs.enable = true;
          environment.systemPackages = [ pkgs.hyprwhspr-rs ];
        };
    };
  };
}

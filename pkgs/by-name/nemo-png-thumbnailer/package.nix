{ stdenv, pkg-config, libspng, gdk-pixbuf }:
stdenv.mkDerivation {
  pname = "nemo-png-thumbnailer";
  version = "1";
  dontUnpack = true;
  nativeBuildInputs = [ pkg-config ];
  buildInputs = [ libspng gdk-pixbuf ];
  buildPhase = ''
    $CC -D_GNU_SOURCE -O2 -Wall -Werror ${./worker.c} -o nemo-png-thumbnailer \
      $(pkg-config --cflags --libs spng gdk-pixbuf-2.0)
  '';
  installPhase = ''
    install -Dm755 nemo-png-thumbnailer "$out/bin/nemo-png-thumbnailer"
  '';
}

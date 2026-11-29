{ stdenv, pkg-config, glib, systemd, zenity, dbus }:
stdenv.mkDerivation (finalAttrs: {
  pname = "honk-tray";
  version = "0.2.0";
  src = ./.;
  nativeBuildInputs = [ pkg-config ];
  buildInputs = [ glib ];
  buildPhase = ''
    runHook preBuild
    $CC -std=c11 -Wall -O2 tray.c $(pkg-config --cflags --libs gio-2.0) \
      -DSYSTEMCTL='"${systemd}/bin/systemctl"' -DZENITY='"${zenity}/bin/zenity"' \
      "-DTRAY_XML=\"$out/share/honk-tray/tray.xml\"" \
      "-DICONS=\"$out/share/icons/hicolor/scalable/apps\"" \
      "-DLOG_VIEWER=\"$out/libexec/honk-tray-logs\"" -o honk-tray
    runHook postBuild
  '';
  installPhase = ''
    runHook preInstall
    install -Dm755 honk-tray "$out/bin/honk-tray"
    install -Dm644 tray.xml "$out/share/honk-tray/tray.xml"
    install -Dm755 logs.sh "$out/libexec/honk-tray-logs"
    substituteInPlace "$out/libexec/honk-tray-logs" \
      --replace-fail '@journalctl@' '${systemd}/bin/journalctl' \
      --replace-fail '@zenity@' '${zenity}/bin/zenity'
    install -Dm644 -t "$out/share/icons/hicolor/scalable/apps" icons/*.svg
    install -Dm644 honk-tray.desktop "$out/share/applications/honk-tray.desktop"
    substituteInPlace "$out/share/applications/honk-tray.desktop" \
      --replace-fail 'Exec=honk-tray' "Exec=$out/bin/honk-tray"
    runHook postInstall
  '';
  passthru.tests.smoke = stdenv.mkDerivation {
    name = "honk-tray-smoke";
    dontUnpack = true;
    nativeBuildInputs = [ dbus glib ];
    buildPhase = ''
      export HOME="$TMPDIR"
      export DBUS_SYSTEM_BUS_ADDRESS=unix:path="$TMPDIR/no-system-bus"
      dbus-run-session --config-file=${dbus}/share/dbus-1/session.conf -- \
        bash ${./smoke.sh} ${finalAttrs.finalPackage}/bin/honk-tray
    '';
    installPhase = "touch $out";
  };
  meta = {
    description = "Desktop tray controls for the honk system service";
    mainProgram = "honk-tray";
    platforms = [ "x86_64-linux" "aarch64-linux" ];
  };
})

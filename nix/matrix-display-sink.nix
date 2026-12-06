# The sink: the only process that touches the panels, through a ColorLight
# receiver card on an Ethernet port. It needs only libc.
{
  lib,
  stdenv,
}:

stdenv.mkDerivation {
  pname = "matrix-display-sink";
  version = "0-unstable";

  src = lib.fileset.toSource {
    root = ../sink;
    fileset = lib.fileset.unions [
      ../sink/Makefile
      (lib.fileset.fileFilter (f: f.hasExt "cc" || f.hasExt "h") ../sink)
    ];
  };

  makeFlags = [ "PREFIX=${placeholder "out"}" ];
  enableParallelBuilding = true;

  # The unit tests (sink/test.cc). Skipped when cross-compiling.
  doCheck = true;
  checkTarget = "check";

  meta = {
    description = "Puts frames from matrix-display on LED panels behind a ColorLight receiver card";
    homepage = "https://github.com/corygyarmathy/matrix-display";
    license = lib.licenses.gpl2Only;
    platforms = lib.platforms.linux;
    mainProgram = "matrix-display-sink";
  };
}

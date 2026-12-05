{
  lib,
  stdenv,
  fetchurl,
  makeWrapper,
  coreutils,
}:

stdenv.mkDerivation (finalAttrs: {
  pname = "wind-lang";
  version = "2.0.0";

  src = fetchurl {
    url = "https://github.com/dz-red/Wind-Lang/releases/download/v${finalAttrs.version}/wind-${finalAttrs.version}-source.tar.gz";
    hash = "sha256-9IKRraYWm7rF4nuQHnnaHGoAyWSe2yDSnNaLBVW7EJ8=";
  };

  nativeBuildInputs = [ makeWrapper ];
  makeFlags = [ "WIND_CLANG_INCLUDE=" ];
  enableParallelBuilding = true;

  preInstall = ''
    installFlagsArray+=("PREFIX=$out")
  '';
  postInstall = ''
    make -C ${../file-types/linux} install PREFIX="$out" UPDATE_DESKTOP_CACHES=no
    wrapProgram "$out/bin/wind" --prefix PATH : ${lib.makeBinPath [ stdenv.cc coreutils ]}
  '';

  doInstallCheck = true;
  installCheckPhase = ''
    runHook preInstallCheck
    work=$(mktemp -d)
    cd "$work"
    test "$("$out/bin/wind" --version)" = 'Wind ${finalAttrs.version}'
    printf 'terminal.paste -> "Wind from Nix"\n' > smoke.wnd
    test "$(PATH=/nonexistent "$out/bin/wind" run --wgc smoke.wnd)" = 'Wind from Nix'
    runHook postInstallCheck
  '';

  meta = {
    description = "Compiler for the Wind programming language";
    homepage = "https://github.com/dz-red/Wind-Lang";
    changelog = "https://github.com/dz-red/Wind-Lang/releases/tag/v${finalAttrs.version}";
    license = with lib.licenses; [
      gpl3Only
      mit
    ];
    mainProgram = "wind";
    platforms = [
      "x86_64-linux"
      "aarch64-linux"
    ];
  };
})

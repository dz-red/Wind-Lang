{
  description = "Wind compiler (Hosted/WGC)";
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = { self, nixpkgs }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" ];
      forSystems = nixpkgs.lib.genAttrs systems;
    in {
      packages = forSystems (system:
        let
          pkgs = import nixpkgs { inherit system; };
          wind = pkgs.stdenv.mkDerivation {
            pname = "wind";
            version = pkgs.lib.removeSuffix "\n" (builtins.readFile ./VERSION);
            src = self;
            nativeBuildInputs = [ pkgs.makeWrapper ];
            buildInputs = with pkgs; [ curl openssl libarchive cjson llvmPackages.libclang ];
            makeFlags = [ "UPDATE_DESKTOP_CACHES=no" ];
            enableParallelBuilding = true;
            preInstall = ''
              installFlagsArray+=("PREFIX=$out")
            '';
            postInstall = ''
              wrapProgram "$out/bin/wind" --prefix PATH : ${pkgs.lib.makeBinPath [ pkgs.stdenv.cc pkgs.coreutils ]}
            '';
            meta = {
              description = "Wind programming language compiler";
              mainProgram = "wind";
              license = with pkgs.lib.licenses; [ gpl3Only mit ];
            };
          };
        in { inherit wind; default = wind; });
      checks = forSystems (system:
        let pkgs = import nixpkgs { inherit system; };
        in {
          hosted = pkgs.runCommand "wind-hosted-check" { } ''
            mkdir work
            cd work
            printf 'console.print("Wind from Nix")\n' > smoke.wnd
            wind=${self.packages.${system}.wind}/bin/wind
            test "$("$wind" check smoke.wnd)" = ""
            test "$("$wind" run --wgc smoke.wnd)" = 'Wind from Nix'
            touch "$out"
          '';
        });
    };
}

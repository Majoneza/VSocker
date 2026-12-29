{
  description = "vsocker: host <-> guest communication manager";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
    flake-utils.url = "github:numtide/flake-utils";
  };

  outputs = { self, nixpkgs, flake-utils }:
    flake-utils.lib.eachDefaultSystem (system:
      let
        pkgs = import nixpkgs { inherit system; };
        staticPkgs = pkgs.pkgsStatic;
        solverBuildInputs = [
          staticPkgs.liburing
        ];
        solverNativeBuildInputs = [
          pkgs.cmake
          pkgs.ninja
          pkgs.pkg-config
        ];
        vsocker = staticPkgs.stdenv.mkDerivation {
          pname = "vsocker";
          version = "1.4.0";
          src = self;
          buildInputs = solverBuildInputs;
          nativeBuildInputs = solverNativeBuildInputs;
          cmakeFlags = [
            "-DCMAKE_BUILD_TYPE=Release"
          ];
          installPhase = "cmake --install .";
        };
      in
      {
        packages.default = vsocker;

        devShells.default = pkgs.mkShell {
          name = "vsocker-dev";
          buildInputs = [
            pkgs.gcc
            pkgs.clang-tools
          ] ++ solverNativeBuildInputs ++ solverBuildInputs;
        };
      });
}

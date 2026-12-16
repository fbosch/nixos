{ lib
, fetchFromGitHub
, python3
, rustPlatform
,
}:

rustPlatform.buildRustPackage rec {
  pname = "caliper";
  version = "0.27.5";

  src = fetchFromGitHub {
    owner = "edonadei";
    repo = "caliper";
    tag = "v${version}";
    hash = "sha256-Y+K8qoh9eXQ244qGTXOeoP+tsZKLenofMSgZGZiZEY4=";
  };

  cargoHash = "sha256-EymRexnZrRSQH8VHSs76qLDwrzcsDkUBxdcqf4zIjrA=";
  cargoBuildFlags = [ "-p" "caliper-cli" ];

  # shortcut: Integration fixtures generate scripts with host shebangs.
  # Run integration tests here once those fixtures support the Nix sandbox.
  cargoTestFlags = [ "--workspace" "--lib" ];
  nativeCheckInputs = [ python3 ];

  doInstallCheck = true;
  installCheckPhase = ''
    runHook preInstallCheck
    test "$("$out/bin/caliper" --version)" = "caliper ${version}"
    $out/bin/caliper --help >/dev/null
    runHook postInstallCheck
  '';

  meta = {
    description = "Lightweight evaluation harness for agent skills";
    homepage = "https://github.com/edonadei/caliper";
    license = lib.licenses.mit;
    mainProgram = "caliper";
    maintainers = [ ];
    platforms = lib.platforms.unix;
  };
}

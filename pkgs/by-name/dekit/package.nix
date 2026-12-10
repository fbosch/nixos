{ fetchFromGitHub
, curl
, lib
, rustPlatform
,
}:

rustPlatform.buildRustPackage rec {
  pname = "dekit";
  version = "0.11.0";

  src = fetchFromGitHub {
    owner = "pvolok";
    repo = "dekit";
    rev = "v${version}";
    hash = "sha256-QFC0yarqanw9+8uphxOEDM0+XNtZufUUxQPkWGO3Lyw=";
  };

  patches = [
    ./register-idle-tasks.patch
    ./inherit-terminal-theme.patch
  ];
  cargoHash = "sha256-DaqS4fdLL4KkbKtVk0WYR8hvaznf4BJp+R43euSqyEk=";

  nativeBuildInputs = [ curl ];

  # v0.11.0's API-doc test expects std.tui, which upstream registers only in debug builds.
  checkType = "debug";

  # shortcut: This upstream integration test passes outside the build sandbox but
  # times out inside it. Remove the skip when the test is sandbox-safe.
  checkFlags = [ "--skip=commands_that_cannot_run_are_reported" ];
  doInstallCheck = true;
  installCheckPhase = ''
    runHook preInstallCheck

    test "$("$out/bin/dekit" --version)" = "dekit ${version}"
    "$out/bin/dekit" --json --help >/dev/null
    "$out/bin/dekit" register --help >/dev/null

    runHook postInstallCheck
  '';

  meta = {
    description = "Process manager for dev and prod";
    homepage = "https://dekit.run";
    license = lib.licenses.mit;
    mainProgram = "dekit";
    maintainers = [ ];
    platforms = lib.platforms.unix;
  };
}

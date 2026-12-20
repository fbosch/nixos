#!/usr/bin/env bash

set +e
exit_code=0
log_dir=$(mktemp -d) || exit 1
trap 'rm -rf -- "$log_dir"' EXIT

gum style --foreground 244 "Linting..."

if gum spin --spinner dot --title "statix" -- statix check --ignore '.agents/**' --ignore '.opencode/skills/**' --ignore '.github/skills/**' . >"$log_dir/statix-output" 2>&1; then
  echo "$(gum style --foreground 2 '[OK]') statix"
else
  echo "$(gum style --foreground 1 '[FAIL]') statix"
  cat "$log_dir/statix-output"
  echo "  $(gum style --foreground 3 '[HINT]') Run 'statix fix .' to auto-fix issues"
  exit_code=1
fi

if gum spin --spinner dot --title "deadnix" -- deadnix --fail --no-lambda-pattern-names --exclude '.agents' '.opencode/skills' '.github/skills' . >"$log_dir/deadnix-output" 2>&1; then
  echo "$(gum style --foreground 2 '[OK]') deadnix"
else
  echo "$(gum style --foreground 1 '[FAIL]') deadnix"
  cat "$log_dir/deadnix-output"
  exit_code=1
fi

if gum spin --spinner dot --title "format" -- nix build --no-link --no-write-lock-file --print-build-logs ".#checks.${LINT_NIX_SYSTEM}.treefmt" >"$log_dir/fmt-output" 2>&1; then
  echo "$(gum style --foreground 2 '[OK]') format"
else
  echo "$(gum style --foreground 1 '[FAIL]') format"
  cat "$log_dir/fmt-output"
  echo "  $(gum style --foreground 3 '[HINT]') Run nix run .#fmt to fix"
  exit_code=1
fi

if gum spin --spinner dot --title "actionlint" -- actionlint -shellcheck= >"$log_dir/actionlint-output" 2>&1; then
  echo "$(gum style --foreground 2 '[OK]') actionlint"
else
  echo "$(gum style --foreground 1 '[FAIL]') actionlint"
  cat "$log_dir/actionlint-output"
  exit_code=1
fi

if gum spin --spinner dot --title "service ports" -- bash ./scripts/ci/check-service-ports.sh >"$log_dir/service-ports-output" 2>&1; then
  echo "$(gum style --foreground 2 '[OK]') service ports"
else
  echo "$(gum style --foreground 1 '[FAIL]') service ports"
  cat "$log_dir/service-ports-output"
  exit_code=1
fi

if gum spin --spinner dot --title "bootstrap machine" -- bash ./scripts/ci/check-bootstrap-machine.sh >"$log_dir/bootstrap-machine-output" 2>&1; then
  echo "$(gum style --foreground 2 '[OK]') bootstrap machine"
else
  echo "$(gum style --foreground 1 '[FAIL]') bootstrap machine"
  cat "$log_dir/bootstrap-machine-output"
  exit_code=1
fi

if gum spin --spinner dot --title "bootstrap installer" -- bash ./scripts/ci/check-bootstrap-install.sh >"$log_dir/bootstrap-install-output" 2>&1; then
  echo "$(gum style --foreground 2 '[OK]') bootstrap installer"
else
  echo "$(gum style --foreground 1 '[FAIL]') bootstrap installer"
  cat "$log_dir/bootstrap-install-output"
  exit_code=1
fi

if gum spin --spinner dot --title "encrypted installer" -- bash ./scripts/ci/check-encrypted-install.sh >"$log_dir/encrypted-install-output" 2>&1; then
  echo "$(gum style --foreground 2 '[OK]') encrypted installer"
else
  echo "$(gum style --foreground 1 '[FAIL]') encrypted installer"
  cat "$log_dir/encrypted-install-output"
  exit_code=1
fi

if gum spin --spinner dot --title "local host recovery" -- bash ./scripts/ci/check-local-host-recovery.sh >"$log_dir/local-host-recovery-output" 2>&1; then
  echo "$(gum style --foreground 2 '[OK]') local host recovery"
else
  echo "$(gum style --foreground 1 '[FAIL]') local host recovery"
  cat "$log_dir/local-host-recovery-output"
  exit_code=1
fi

shell_files=$(find scripts configs -type f -name '*.sh' 2>/dev/null || true)
if [ -n "$shell_files" ]; then
  if gum spin --spinner dot --title "shellcheck" -- sh -c "printf '%s\n' \"\$1\" | xargs -r shellcheck -S error" -- "$shell_files" >"$log_dir/shellcheck-output" 2>&1; then
    echo "$(gum style --foreground 2 '[OK]') shellcheck"
  else
    echo "$(gum style --foreground 1 '[FAIL]') shellcheck"
    cat "$log_dir/shellcheck-output"
    exit_code=1
  fi
else
  echo "$(gum style --foreground 244 '[SKIP]') shellcheck (no shell files found)"
fi

if [ "$exit_code" -ne 0 ]; then
  echo "$(gum style --foreground 1 '[ERROR]') Lint failed"
else
  echo "$(gum style --foreground 2 '[DONE]') All checks passed"
fi

exit "$exit_code"

#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"

find_python() {
  local candidates=(
    "${ATOM_TEST_PYTHON:-}"
    "$ROOT_DIR/tests/.venv/bin/python"
    "python3"
    "python3.14"
    "python3.13"
    "python3.12"
    "python3.11"
    "/opt/homebrew/bin/python3.11"
    "/usr/local/bin/python3.11"
  )

  if command -v playwright >/dev/null 2>&1; then
    local pw_bin
    pw_bin="$(command -v playwright)"
    local shebang
    shebang="$(head -n 1 "$pw_bin" 2>/dev/null | sed -n 's/^#!//p' | awk '{print $1}')"
    if [ -n "$shebang" ]; then
      candidates+=("$shebang")
    fi
  fi

  for py in "${candidates[@]}"; do
    [ -n "$py" ] || continue
    if command -v "$py" >/dev/null 2>&1 || [ -x "$py" ]; then
      if "$py" -c "import playwright.sync_api" >/dev/null 2>&1; then
        echo "$py"
        return 0
      fi
    fi
  done
  return 1
}

PYTHON_BIN="$(find_python || true)"
if [ -z "$PYTHON_BIN" ]; then
  echo "Brak interpretera Python z zainstalowanym pakietem 'playwright'." >&2
  echo "Zainstaluj: python3 -m pip install playwright && playwright install chromium" >&2
  exit 1
fi

echo "Używam Pythona: $PYTHON_BIN"
exec "$PYTHON_BIN" "$ROOT_DIR/tests/test_ide_integration.py" "$@"

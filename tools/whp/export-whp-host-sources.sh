#!/usr/bin/env bash
set -euo pipefail

# Export pinned Windows WHP host runtime sources (crosvm, minijail, gfxstream)
# from the local AOSP checkout using read-only `git archive`. Never modifies
# the AOSP tree.

AOSP_ROOT="${AOSP_SOURCE_ROOT:-$HOME/aosp/src}"
OUT_DIR="${1:-}"

if [[ -z "$OUT_DIR" ]]; then
  win_localappdata="$(cmd.exe /c echo %LOCALAPPDATA% 2>/dev/null | tr -d '\r')"
  if [[ -n "$win_localappdata" && "$win_localappdata" != "%LOCALAPPDATA%" ]]; then
    OUT_DIR="$(wslpath "$win_localappdata")/WsaWhp/src"
  else
    echo "usage: $0 <output-src-dir>" >&2
    exit 2
  fi
fi

EXPECTED_CROSVM="bf4364a7e23ef770fa980db2ba75d2fbb813414d"
EXPECTED_MINIJAIL="df6974cef5359787156993cfd9530fae604f0cc4"
EXPECTED_GFXSTREAM="84e9068946c804d3424dd0ddb4e1e211f7c19183"

check_commit() {
  local rel="$1"
  local expected="$2"
  local repo="$AOSP_ROOT/$rel"
  if [[ ! -d "$repo/.git" && ! -f "$repo/.git" ]]; then
    echo "ERROR: missing AOSP git repo: $repo" >&2
    exit 1
  fi
  local actual
  actual="$(git -C "$repo" rev-parse HEAD)"
  if [[ "$actual" != "$expected" ]]; then
    echo "ERROR: $rel HEAD mismatch: expected $expected, got $actual" >&2
    exit 1
  fi
  echo "OK    $rel @ $actual"
}

check_commit "external/crosvm" "$EXPECTED_CROSVM"
check_commit "external/minijail" "$EXPECTED_MINIJAIL"
check_commit "hardware/google/gfxstream" "$EXPECTED_GFXSTREAM"

mkdir -p "$OUT_DIR"
rm -rf "$OUT_DIR/crosvm" "$OUT_DIR/gfxstream"
mkdir -p "$OUT_DIR/crosvm" "$OUT_DIR/gfxstream"

echo "Exporting external/crosvm -> $OUT_DIR/crosvm ..."
git -C "$AOSP_ROOT/external/crosvm" archive "$EXPECTED_CROSVM" | tar -x -C "$OUT_DIR/crosvm"

echo "Exporting external/minijail -> $OUT_DIR/crosvm/third_party/minijail ..."
rm -rf "$OUT_DIR/crosvm/third_party/minijail"
mkdir -p "$OUT_DIR/crosvm/third_party/minijail"
git -C "$AOSP_ROOT/external/minijail" archive "$EXPECTED_MINIJAIL" | tar -x -C "$OUT_DIR/crosvm/third_party/minijail"

echo "Exporting hardware/google/gfxstream -> $OUT_DIR/gfxstream ..."
git -C "$AOSP_ROOT/hardware/google/gfxstream" archive "$EXPECTED_GFXSTREAM" | tar -x -C "$OUT_DIR/gfxstream"

cat >"$OUT_DIR/SOURCE_MANIFEST.txt" <<EOF
exported_utc=$(date -u +%Y-%m-%dT%H:%M:%SZ)
aosp_source_root=$AOSP_ROOT
external/crosvm=$EXPECTED_CROSVM
external/minijail=$EXPECTED_MINIJAIL
hardware/google/gfxstream=$EXPECTED_GFXSTREAM
EOF

echo "DONE  WHP host sources exported cleanly to $OUT_DIR"

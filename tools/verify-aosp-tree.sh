#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat >&2 <<'EOF'
usage: AOSP_SOURCE_ROOT=/path/to/aosp verify-aosp-tree.sh

Read-only check that the AOSP checkout can be recreated from this repository:
  1. `repo manifest -r` equals manifests/android-17.0.0_r2.lock.xml
  2. vendor/wsa and the Microdroid overlay equal aosp-overlays/, which uses LF
  3. every .find-ignore marker comes from prune-aosp-for-runtime.sh or upstream
  4. every modified AOSP file is reproduced byte-for-byte by running
     apply-aosp-runtime-patches.sh on its pristine Git HEAD content, and no other
     untracked files exist in AOSP projects
EOF
}

if [[ $# -ne 0 ]]; then
  usage
  exit 2
fi

project_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
aosp_root="${AOSP_SOURCE_ROOT:-$HOME/aosp/src}"
lock="$project_root/manifests/android-17.0.0_r2.lock.xml"
[[ -f "$aosp_root/build/envsetup.sh" && -d "$aosp_root/.repo" ]] || {
  echo "AOSP source root is invalid: $aosp_root" >&2
  exit 1
}

work="$(mktemp -d "${TMPDIR:-/tmp}/wsa-verify-aosp.XXXXXX")"
cleanup() {
  rm -rf -- "$work"
}
trap cleanup EXIT
failures=0
pass() { printf 'PASS  %s\n' "$1"; }
fail() { printf 'FAIL  %s\n' "$1"; failures=$((failures + 1)); }

cd "$aosp_root"

repo manifest -r -o "$work/manifest.xml" 2>/dev/null
if cmp -s "$work/manifest.xml" "$lock"; then
  pass "manifest matches $(basename "$lock") ($(sha256sum "$lock" | cut -d' ' -f1))"
else
  fail "repo manifest -r differs from $lock"
fi

overlay_diff="$(
  {
    diff -rq --exclude=kernel --exclude=wsa-runtime \
      --exclude=gpu-driver \
      "$project_root/aosp-overlays" "$aosp_root/vendor/wsa" 2>&1
    diff -rq --exclude=src "$project_root/aosp-overlays/wsa-runtime/microdroid-exit" \
      "$aosp_root/packages/modules/Virtualization/wsa_microdroid_exit" 2>&1
  } || true
)"
if [[ -z "$overlay_diff" ]]; then
  pass "staged overlays match aosp-overlays/"
else
  fail "staged overlays differ; rerun tools/stage-aosp-overlays.sh"
  printf '%s\n' "$overlay_diff" | head -n 20
fi

gpu_driver_dir="$aosp_root/vendor/wsa/wsa_hyperv_x86_64/gpu-driver"
if [[ -d "$gpu_driver_dir" ]]; then
  if AOSP_SOURCE_ROOT="$aosp_root" \
      bash "$project_root/tools/stage-hyperv-gpu-driver.sh" --verify \
      >"$work/gpu-driver.log" 2>&1; then
    pass "generated GPU-P driver inputs match pinned manifests"
  else
    fail "generated GPU-P driver inputs are not reproducible"
    tail -n 10 "$work/gpu-driver.log"
  fi
fi

# Git stores overlays as LF; CR here means a Windows working copy leaked CRLF
# into the build even when both copies match each other.
overlay_crlf="$(grep -rlI $'\r' "$project_root/aosp-overlays" || true)"
if [[ -z "$overlay_crlf" ]]; then
  pass "aosp-overlays/ has LF line endings"
else
  fail "aosp-overlays/ contains CR line endings; convert to LF, restage and rebuild"
  printf '%s\n' "$overlay_crlf" | head -n 20
fi

marker_list="$aosp_root/out/.wsa-find-ignore-created"
AOSP_SOURCE_ROOT="$aosp_root" bash "$project_root/tools/prune-aosp-for-runtime.sh" --list |
  sort -u >"$work/prune-expected"
if [[ -f "$marker_list" ]]; then
  sort -u "$marker_list" >"$work/prune-actual"
else
  : >"$work/prune-actual"
fi
repo forall -c 'git ls-files -- ".find-ignore" "*/.find-ignore" | sed "s#^#$REPO_PATH/#"' 2>/dev/null |
  sed 's#/\.find-ignore$##' | sort -u >"$work/prune-upstream"
find . -path ./out -prune -o -path ./.repo -prune -o -name .find-ignore -printf '%h\n' |
  sed 's#^\./##' | sort -u >"$work/prune-present"
sort -u "$work/prune-actual" "$work/prune-upstream" >"$work/prune-explained"
if [[ ! -s "$work/prune-actual" ]]; then
  pass "no WSA prune markers are present (unpruned checkout)"
elif cmp -s "$work/prune-expected" "$work/prune-actual"; then
  pass "prune markers match prune-aosp-for-runtime.sh ($(wc -l <"$work/prune-actual") markers)"
else
  fail "prune markers differ from prune-aosp-for-runtime.sh --list"
  diff "$work/prune-expected" "$work/prune-actual" | head -n 20
fi
unexplained="$(comm -23 "$work/prune-present" "$work/prune-explained")"
if [[ -z "$unexplained" ]]; then
  pass "every .find-ignore is a recorded WSA marker or tracked upstream"
else
  fail "untracked .find-ignore files were not created by the prune script"
  printf '%s\n' "$unexplained" | head -n 20
fi

mirror="$work/mirror"
mkdir -p "$mirror"
export WSA_MIRROR="$mirror" WSA_MODIFIED="$work/modified" WSA_UNTRACKED="$work/untracked"
: >"$WSA_MODIFIED"
: >"$WSA_UNTRACKED"
repo forall -c '
  git diff --name-only HEAD | while IFS= read -r file; do
    mkdir -p "$WSA_MIRROR/$REPO_PATH/$(dirname "$file")"
    git show "HEAD:$file" >"$WSA_MIRROR/$REPO_PATH/$file" 2>/dev/null || true
    printf "%s/%s\n" "$REPO_PATH" "$file" >>"$WSA_MODIFIED"
  done
  git ls-files --others --exclude-standard | while IFS= read -r file; do
    case "$REPO_PATH/$file" in
      .find-ignore|*/.find-ignore) continue ;;
      packages/modules/Virtualization/wsa_microdroid_exit/*) continue ;;
    esac
    printf "%s/%s\n" "$REPO_PATH" "$file" >>"$WSA_UNTRACKED"
  done
' 2>/dev/null
sort -o "$WSA_MODIFIED" "$WSA_MODIFIED"

if [[ -s "$WSA_UNTRACKED" ]]; then
  fail "AOSP projects contain untracked files not produced by repository scripts"
  head -n 20 "$WSA_UNTRACKED"
else
  pass "no unexpected untracked files in AOSP projects"
fi

if AOSP_SOURCE_ROOT="$mirror" bash "$project_root/tools/apply-aosp-runtime-patches.sh" \
    >"$work/patch.log" 2>&1; then
  different=0
  while IFS= read -r relative; do
    if ! cmp -s "$mirror/$relative" "$aosp_root/$relative"; then
      different=$((different + 1))
      echo "      not reproduced: $relative"
    fi
  done <"$WSA_MODIFIED"
  total="$(wc -l <"$WSA_MODIFIED")"
  if (( different == 0 )); then
    pass "all $total modified AOSP files are reproduced by apply-aosp-runtime-patches.sh"
  else
    fail "$different of $total modified AOSP files are not reproduced by the patch script"
  fi
else
  fail "apply-aosp-runtime-patches.sh failed on pristine copies of the modified files"
  tail -n 10 "$work/patch.log"
fi

if (( failures != 0 )); then
  printf '\n%d check(s) failed.\n' "$failures"
  exit 1
fi
printf '\nAOSP tree is reproducible from this repository.\n'

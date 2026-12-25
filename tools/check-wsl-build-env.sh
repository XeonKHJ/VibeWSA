#!/usr/bin/env bash
set -euo pipefail

failures=0

pass() {
  printf 'PASS  %s\n' "$1"
}

fail() {
  printf 'FAIL  %s\n' "$1" >&2
  failures=$((failures + 1))
}

check_command() {
  if command -v "$1" >/dev/null 2>&1; then
    pass "$1: $(command -v "$1")"
  else
    fail "missing command: $1"
  fi
}

arch="$(uname -m)"
if [[ "$arch" == "x86_64" ]]; then
  pass "architecture: $arch"
else
  fail "architecture is $arch; x86_64 is required"
fi

if [[ "$(findmnt -no TARGET "$HOME")" != "/mnt/"* ]]; then
  pass "HOME is on the WSL Linux filesystem: $(df -T "$HOME" | tail -n 1 | awk '{print $2}')"
else
  fail "HOME is on a Windows-mounted filesystem"
fi

available_kib="$(df -Pk "$HOME" | tail -n 1 | awk '{print $4}')"
available_gib=$((available_kib / 1024 / 1024))
if (( available_gib >= 500 )); then
  pass "space for source and build output: ${available_gib} GiB available"
else
  fail "only ${available_gib} GiB available; reserve at least 500 GiB"
fi

for command in repo git curl python3 g++ gcc make ninja rsync zip unzip; do
  check_command "$command"
done

if [[ -r /dev/kvm && -w /dev/kvm ]]; then
  pass "Cuttlefish prerequisite: /dev/kvm is readable and writable"
else
  fail "Cuttlefish prerequisite: /dev/kvm is unavailable to this user"
fi

if [[ -z "${AOSP_PROXY:-}" ]]; then
  printf 'SKIP  source reachability (set AOSP_PROXY=http://host:port to check a restricted network)\n'
else
  if curl --fail --silent --show-error --max-time 15 \
      --proxy "$AOSP_PROXY" -o /dev/null \
      https://android.googlesource.com/platform/manifest; then
    pass "AOSP source reachable through AOSP_PROXY"
  else
    fail "AOSP source is not reachable through AOSP_PROXY"
  fi
fi

printf '\nOS: %s\n' "$(grep '^PRETTY_NAME=' /etc/os-release | cut -d= -f2- | tr -d '"')"
printf 'RAM: %s\n' "$(free -h | awk '/^Mem:/ {print $2}')"

if (( failures != 0 )); then
  printf '\n%d prerequisite check(s) failed.\n' "$failures" >&2
  exit 1
fi

printf '\nA1 WSL prerequisites passed.\n'

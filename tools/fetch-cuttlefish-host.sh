#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat >&2 <<'EOF'
usage: fetch-cuttlefish-host.sh

Downloads the official cuttlefish-base 1.60.2 package, verifies its SHA-256 and
extracts it (without installing it system-wide) for launch-aosp-cuttlefish.sh.

Optional environment:
  AOSP_PROXY                   HTTP proxy for the download
  WSA_CUTTLEFISH_PACKAGE_ROOT  Extraction directory
                               (default: ~/.local/share/wsa/cuttlefish-host-1.60.2)
EOF
}

if [[ $# -ne 0 ]]; then
  usage
  exit 2
fi

package_root="${WSA_CUTTLEFISH_PACKAGE_ROOT:-$HOME/.local/share/wsa/cuttlefish-host-1.60.2}"
url="https://us-apt.pkg.dev/projects/android-cuttlefish-artifacts/pool/android-cuttlefish/cuttlefish-base_1.60.2_amd64_d3b6a41685c5266fc2753a96c03ff31f.deb"
sha256="d41ca0ff782708d7c98032eea1cb749ca86335e5139a403b848aeb0e6503d671"
deb="$package_root/cuttlefish-base.deb"

case "$package_root" in
  /|"$HOME")
    echo "Refusing unsafe package root: $package_root" >&2
    exit 1
    ;;
esac

mkdir -p "$package_root"
if [[ ! -f "$deb" ]] || ! echo "$sha256  $deb" | sha256sum -c --status -; then
  curl_args=(-fL --retry 3 --connect-timeout 20)
  if [[ -n "${AOSP_PROXY:-}" ]]; then
    curl_args+=(--proxy "$AOSP_PROXY")
  fi
  curl "${curl_args[@]}" "$url" -o "$deb.partial"
  mv -- "$deb.partial" "$deb"
fi
echo "$sha256  $deb" | sha256sum -c -

rm -rf -- "$package_root/root"
mkdir -p "$package_root/root"
dpkg-deb -x "$deb" "$package_root/root"

for binary in cvd; do
  [[ -x "$package_root/root/usr/bin/$binary" ]] || {
    echo "cuttlefish-base is missing usr/bin/$binary" >&2
    exit 1
  }
done
for binary in cf_vhost_user_input adb_connector cvd_import_locations \
              console_forwarder casimir_control_server tcp_connector; do
  [[ -x "$package_root/root/usr/lib/cuttlefish-common/bin/$binary" ]] || {
    echo "cuttlefish-base is missing usr/lib/cuttlefish-common/bin/$binary" >&2
    exit 1
  }
done

echo "cuttlefish-base 1.60.2 extracted at $package_root/root"

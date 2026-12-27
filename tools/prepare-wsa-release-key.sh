#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat >&2 <<'EOF'
usage: WSA_RELEASE_KEY_DIR=/path/to/directory prepare-wsa-release-key.sh

Creates unencrypted AOSP role signing key pairs under an external/ignored
directory. The output is for D1 validation; production signing keys must come
from the release owner's protected key service. The default certificate is
the generated platform key.
EOF
}

if [[ $# -ne 0 ]]; then
  usage
  exit 2
fi

aosp_root="${AOSP_SOURCE_ROOT:-$HOME/aosp/src}"
directory="${WSA_RELEASE_KEY_DIR:-$aosp_root/out/wsa-release}"
subject="${WSA_RELEASE_KEY_SUBJECT:-/CN=VibeWSA D1 Validation/O=VibeWSA/C=US}"
make_key="$aosp_root/development/tools/make_key"

[[ -x "$make_key" ]] || {
  echo "AOSP key tool is missing: $make_key" >&2
  exit 1
}
case "$directory" in
  "$aosp_root"/out/*|"$HOME"/aosp/*)
    ;;
  *)
    echo "Release key base must remain outside git under AOSP out/ or ~/aosp/" >&2
    exit 1
    ;;
esac

umask 077
mkdir -p "$directory"
for name in platform media shared networkstack nfc bluetooth sdk_sandbox testkey; do
  base="$directory/$name"
  if [[ -e "$base.pk8" || -e "$base.x509.pem" ]]; then
    echo "Refusing to replace existing release key: $base" >&2
    exit 1
  fi
  set +e
  printf '\n' | bash "$make_key" "$base" "$subject" rsa
  key_status=$?
  set -e
  [[ -s "$base.pk8" && -s "$base.x509.pem" ]] || {
    echo "AOSP key tool did not produce $base (status=$key_status)" >&2
    exit 1
  }
  chmod 600 "$base.pk8"
  chmod 644 "$base.x509.pem"
done

openssl x509 -in "$directory/platform.x509.pem" -noout \
  -subject -serial -fingerprint -sha256
echo "WSA_RELEASE_CERTIFICATE=$directory/platform"

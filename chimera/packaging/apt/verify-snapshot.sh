#!/usr/bin/env bash
# Authenticate the retained site before uploading it for deployment.
set -euo pipefail
[[ $# == 3 ]] || { echo 'usage: verify-snapshot.sh SITE FINGERPRINT VERSION' >&2; exit 1; }
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
site=$(cd "$1" && pwd)
fingerprint=${2^^}
version=$3
if [[ -n $(find "$site" -type l -print -quit) ]]; then
  echo 'The retained site contains a symlink.' >&2
  exit 1
fi
keyring="$site/apt/chimeradb-archive-keyring.gpg"
bash "$here/../deb/verify-keyring.sh" "$keyring" "$fingerprint"
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
verify=(gpgv --homedir "$work" --keyring "$keyring")
"${verify[@]}" "$site/apt/setup-repository.sh.sig" "$site/apt/setup-repository.sh"
for suite in bookworm trixie; do
  cd "$site/apt/dists/$suite"
  "${verify[@]}" --output "$work/$suite.release" InRelease
  cmp "$work/$suite.release" Release
  "${verify[@]}" Release.gpg Release
  indices=main/binary-amd64
  awk '/^[^ ]/ { sha = ($0 == "SHA256:"); next } sha { print $1 "  " $3 }' Release > "$work/checksums"
  diff -u <(printf '%s\n' chimeradb.json "$indices/Packages" "$indices/Packages.gz") \
          <(awk '{ print $2 }' "$work/checksums" | LC_ALL=C sort)
  sha256sum --strict --check "$work/checksums"
  for index in "$indices/Packages" "$indices/Packages.gz"; do
    digest=$(sha256sum "$index")
    cmp "$index" "$indices/by-hash/SHA256/${digest%% *}"
  done
  python3 - "$suite" "$version" "$indices/by-hash/SHA256" > "$work/packages" <<'PY'
import hashlib
import json
import sys
from pathlib import Path

suite, version, by_hash = sys.argv[1:]
for path in Path(by_hash).iterdir():
    if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != path.name:
        sys.exit(f"Invalid retained by-hash index for {suite}: {path}")
metadata = json.loads(Path("chimeradb.json").read_bytes())
if metadata["suite"] != suite or metadata["package_sets"][-1]["version"] != version:
    sys.exit(f"The signed {suite} snapshot does not contain {version} as its latest version.")
for package_set in metadata["package_sets"]:
    for package in package_set["packages"]:
        print(f"{package['sha256']}  {package['filename']}")
PY
  (cd "$site/apt" && sha256sum --strict --check "$work/packages")
done

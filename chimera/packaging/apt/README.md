# Signed Debian APT repository

This directory supplies the publishing and installation tooling for a public APT
repository. **It has not been published yet.** The commands below become an
installation route only after the first successful deployment and publication of
the real signing-key fingerprint. No Homebrew tap or Docker image is published
by this workflow.

The initial repository serves native **amd64** packages:

| Debian release | Suite | MariaDB dependency |
|---|---|---|
| Debian 12 | `bookworm` | Debian's MariaDB 10.11 |
| Debian 13 | `trixie` | Debian's MariaDB 11.8 |

Each suite has its own `main` component and package pool. The existing Debian
build recipes still support other documented combinations; Debian 12 with
MariaDB.org 11.8 and native arm64 are outside this first public APT repository.
The helper rejects unsupported operating systems and architectures before
changing APT configuration.

## Install after publication

Use the install instructions and full 40-character archive-key fingerprint from
the project's trusted release announcement, obtained independently of the APT
site. Replace `PUBLISHED_FINGERPRINT` below. For a custom Pages domain, set
`repository_url` to the HTTPS URL listed in that announcement.

Run this block in Bash. It verifies the helper as your current user before
asking `sudo` to run it.

```bash
(
  set -euo pipefail
  fingerprint='PUBLISHED_FINGERPRINT'
  repository_url='https://mieweb.github.io/chimeraDB/apt'
  [[ $fingerprint =~ ^[0-9A-Fa-f]{40}$ ]] || { echo 'Set the release fingerprint first.' >&2; exit 1; }

  sudo apt-get update
  sudo apt-get install -y ca-certificates curl gnupg
  work=$(mktemp -d)
  trap 'rm -rf -- "$work"' EXIT
  export GNUPGHOME="$work/gnupg"
  install -d -m 0700 "$GNUPGHOME"
  for file in chimeradb-archive-keyring.gpg setup-repository.sh setup-repository.sh.sig; do
    curl --fail --silent --show-error --location --proto '=https' --proto-redir '=https' \
      --output "$work/$file" "$repository_url/$file"
  done
  gpg --no-options --batch --import "$work/chimeradb-archive-keyring.gpg"
  primary=$(gpg --no-options --batch --with-colons --fingerprint --list-keys |
    awk -F: '$1 == "pub" { want = 1 } $1 == "fpr" && want { print $10; want = 0 }')
  [[ $primary == "${fingerprint^^}" ]] || { echo 'Archive signing key mismatch.' >&2; exit 1; }
  gpg --no-options --batch --export-options export-minimal --export "0x$fingerprint" > "$work/pinned.gpg"
  test -s "$work/pinned.gpg"
  gpgv --keyring "$work/pinned.gpg" "$work/setup-repository.sh.sig" "$work/setup-repository.sh"
  sudo bash "$work/setup-repository.sh" --key-fingerprint "$fingerprint" --repository-url "$repository_url"

  sudo apt-get install chimeradb
  sudo systemctl restart mariadb
  sudo chimeradb setup
  sudo chimeradb status
)
```

The helper verifies the downloaded public key, installs it under
`/etc/apt/keyrings/`, creates a distribution-specific deb822 source with
`Signed-By`, and updates APT's index. It does not install packages or restart an
existing database. APT verifies the signed repository metadata and package
checksums. Do not use `apt-key` or `trusted=yes`.

Package installation preserves existing MariaDB accounts and data. Restart and
setup are explicit because an existing server needs a maintenance window. The
Mongo listener remains on `127.0.0.1:27017`. Later compatible releases arrive
through the normal APT upgrade process.

## One-time publisher setup

1. Choose a dedicated OpenPGP signing key owned by ChimeraDB's maintainers. Keep
   a recoverable offline copy. The private key never belongs in this repository,
   a release attachment, an issue, or a chat message.
2. In repository or `github-pages` environment settings, add the ASCII-armored
   private key as the GitHub Actions secret **`APT_SIGNING_KEY`**. Add its
   passphrase as **`APT_SIGNING_PASSPHRASE`** if it has one. Add its full primary
   fingerprint as the Actions variable **`APT_SIGNING_FINGERPRINT`**.
3. Enable GitHub Pages for this repository, selecting **GitHub Actions** as the
   build source. If `github-pages` has branch restrictions, allow deployments
   from `main`. Environment reviewers can protect production publication.
4. Merge the publishing tooling, then tag a reviewed commit reachable from
   `main`. APT publication accepts stable tags of the form `vMAJOR.MINOR.PATCH`
   such as `v0.1.0`. The version after `v` must match `chimera/VERSION`.
5. Run **publish APT repository** from `main`, supplying the tag and a positive
   Debian packaging revision, for example `3`. Select `first_publication` only
   when creating the archive for the first time. Once the workflow has pushed
   the `apt-repository` branch, leave that option off. If the branch goes
   missing, restore its last published commit before retrying. A new rebuild
   must use a larger revision, even if only MariaDB changed.
6. Check the deployment URL, then perform a fresh installation on each supported
   Debian release through HTTPS. Publish the full archive-key fingerprint and
   verified install commands in the project's source repository and release
   announcement after those checks pass.

The workflow resolves the tag once to a full commit, builds both package sets
from that commit, and runs their existing package lifecycle tests. The signing
job validates package manifests and identities again, signs both suite indexes,
and installs from the resulting repository in fresh Debian containers. It then
retains the complete repository on the `apt-repository` branch and deploys the
same files to GitHub Pages. Publications are serialized. PR runs exercise the
repository and bootstrap regressions without access to a production key.

If Pages deployment fails after retention, run **deploy retained APT repository**
from `main` with the full current `apt-repository` commit SHA and its Debian
package version. It verifies the signed snapshot, uploads it, and checks fresh
installs from the public URL. The Pages deployment job can also be rerun
individually while its artifact is available.

The retained branch is distribution output, not a source branch. Existing
signed metadata, package checksums and identities are revalidated before reuse.
Previous package versions remain available. A publication refuses a downgrade
or different bytes under an existing package identity/version. Debug-symbol
packages are validated as build inputs but excluded from the public runtime
repository. Signed provenance records identify the source commit and exact
MariaDB package used for every package set.

## MariaDB updates and signing-key rotation

The plugin uses MariaDB internals, so its dependency remains pinned to the exact
server package used at build time. Re-run publication with a higher packaging
revision after a MariaDB update. APT must be able to resolve the exact server
dependency from Debian's configured repositories; the workflow's fresh-container
installation checks this before deployment. Holding back a MariaDB update until
a matching plugin is available is preferable to loading an incompatible binary.
This workflow does not schedule unattended publications or change that ABI rule.

Each publication checks that the exported public certificate is byte-for-byte
identical to the one in the retained snapshot. Adding or rotating a signing
subkey changes that certificate even when the primary fingerprint stays the
same. A separately reviewed migration must distribute the updated certificate
to installed clients and verify the old snapshot before switching signers.

## Local verification

On Debian with `apt-utils`, `dpkg-dev`, `gnupg` and Python 3 installed:

```sh
python3 chimera/packaging/apt/test-repository.py
python3 chimera/packaging/apt/test-setup.py
bash chimera/packaging/apt/test-restore-snapshot.sh
```

The tests generate disposable signing keys and real Debian package fixtures;
they do not use production signing credentials. Build the actual packages using
the [Debian recipes](../deb/README.md), then generate a repository with an
isolated test key:

```sh
python3 chimera/packaging/apt/generate-repository.py \
  --package-set bookworm=/absolute/path/to/bookworm/10.11/amd64 \
  --package-set trixie=/absolute/path/to/trixie/11.8/amd64 \
  --source-ref "$(git rev-parse HEAD)" --signing-key FULL_TEST_KEY_FINGERPRINT \
  --output /tmp/chimeradb-apt
./chimera/packaging/apt/test-install.sh --repository /tmp/chimeradb-apt --suite bookworm
./chimera/packaging/apt/test-install.sh --repository /tmp/chimeradb-apt --suite trixie
```

The install tests mount the repository read-only into disposable amd64 Docker
containers and use APT's signature validation and dependency resolver. They
initialize private test databases, verify readiness, and exercise an SQL/Mongo
write. They never install software or modify databases on the host.

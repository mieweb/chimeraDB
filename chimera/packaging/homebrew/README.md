# Homebrew packaging

`chimeradb` uses Homebrew's `mariadb@11.8` server keg; `chimeradb@10.11`
uses `mariadb@10.11`. Only one ChimeraDB formula can be linked at a time.
The formula does **not** rebuild MariaDB. It downloads the dependency's exact
source version/checksum, configures the server CMake and builds only its
`chimera_mongo` target (D11). Source-only installation is intentional: no bottles.

The plugin, CLI and SQL live in ChimeraDB's own keg. Its launchd service owns a
separate data directory and config, keeping the normal MariaDB service independent.
It initializes the catalog automatically and defaults both protocols to loopback.
The defaults are SQL `3306` and Mongo `27017`; change the dedicated config if those
ports are already occupied. Never start both services on the same ports.
The service initializes its dedicated `var/chimeradb` (or `var/chimeradb@10.11`)
directory. Keep `datadir` at that generated path; changing only the config cannot
relocate initialization. Ports and listener settings can be customized.
The installed `chimeradb-mongo-user` helper reads this formula's dedicated config
by default, so provisioning targets its SQL socket. Connection options after `--`,
such as `--socket=/other/mysql.sock`, override config values. An explicit
`--defaults-file=/path/my.cnf` or `--defaults-extra-file=/path/extra.cnf` replaces
the formula's default config selection; `--no-defaults` disables config files.
`--no-defaults` cannot be combined with either file option. The helper places these
options first for the MariaDB client and preserves paths containing spaces.
An interrupted first initialization leaves `.chimera-initializing` in that
directory, and subsequent starts refuse to use the incomplete database. Preserve
the directory for inspection, then restore a known-good backup or move it aside
before retrying with an empty directory. The marker is removed only after the
server starts and the ChimeraDB catalog setup succeeds.

## Install and start

Add the [public ChimeraDB tap](https://github.com/mieweb/homebrew-chimeradb).

```sh
brew tap mieweb/chimeradb
```

If Homebrew requires trust, review both formulae in the tap and authorize them
before installation. Homebrew can load the sibling formula when checking conflicts.

```sh
brew trust --formula mieweb/chimeradb/chimeradb mieweb/chimeradb/chimeradb@10.11
```

Install, start and test the MariaDB 11.8 formula. Check the configured ports
before starting the service if another database is already running.

```sh
brew install mieweb/chimeradb/chimeradb
brew services start mieweb/chimeradb/chimeradb
```

The start command returns while launchd initializes the database. Give it a
few seconds, then check readiness. If the server is unreachable or setup is
still in progress, wait a few seconds and rerun `chimeradb status`.

```sh
chimeradb status
brew test mieweb/chimeradb/chimeradb
```

For MariaDB 10.11, use `mieweb/chimeradb/chimeradb@10.11` in the install,
service and test commands. After a MariaDB upgrade, reinstall the selected
ChimeraDB formula and restart its service to rebuild the plugin against the
new server keg. Configuration and data are preserved. The service checks the
exact MariaDB keg, including its Homebrew revision, before loading the plugin.

## Prepare the tap

To render the two source formulae manually, use the release archive and its
published SHA-256. [Source archive, checksum and commit record](https://github.com/mieweb/chimeraDB/releases/tag/v0.1.0)

```sh
python3 chimera/packaging/homebrew/render-formula.py \
  --url https://github.com/mieweb/chimeraDB/releases/download/v0.1.0/chimeradb-0.1.0.tar.gz \
  --source-archive /path/to/chimeradb-0.1.0.tar.gz \
  --sha256 32e5100a220b5329d5a9f4505878043d5a734e2524c25f07d9110276ecbba919 \
  --output /path/to/homebrew-chimeradb/Formula
```

The generator verifies the archive's SHA-256 and reads its embedded
`chimera/VERSION`. The MariaDB source resource uses the dependency formula's
URL and checksum. The build script checks the source version against the
installed server.

## Tag-driven publication

On a stable GitHub release, **publish Homebrew release source** attaches the
archive produced by `chimera/packaging/source.sh`, its SHA-256 checksum, and
the source commit record. The tag must match `chimera/VERSION` and point to a
commit reachable from `main`. To backfill an existing release, dispatch the
same workflow from `main` with its tag. Existing assets are checked before
missing files are uploaded. If the published gzip compression differs, the
workflow keeps its bytes after verifying the uncompressed archive against Git.

The [tap update workflow](https://github.com/mieweb/homebrew-chimeradb/actions/workflows/update-formulae.yml)
checks the latest published release every six hours. Maintainers can also run
**update released formulae** from the tap's `main` branch with a release tag. It verifies the archive, checksum,
and commit record using public downloads, and uses the tagged renderer and
template to generate both formulae. Two macOS runners install and test them
before the tap commits the update. A rerun at the same version verifies the
existing formulae. A newer version is required to replace them.

Each workflow uses its own repository's `GITHUB_TOKEN`. The tap's final job
requires permission to fast-forward `main` under its branch rules. A concurrent
branch change causes the push to fail safely. Rerun the workflow to use the
new tip. The upstream [workflow template](tap/.github/workflows/update-formulae.yml)
tracks the workflow installed in the tap.

## Development validation without installing another server

Existing supported MariaDB source builds can validate the identical build and
service scripts in an isolated prefix:

```sh
chimera/packaging/homebrew/build.sh --server 11.8 \
  --mariadb-source "$PWD/mariadb-server" \
  --mariadb-prefix "$PWD/mariadb-server/dist" \
  --prefix /tmp/chimeradb-stage-11.8 --build-dir /tmp/chimeradb-build-11.8
chimera/packaging/homebrew/smoke.sh --server 11.8 \
  --mariadb-prefix "$PWD/mariadb-server/dist" \
  --prefix /tmp/chimeradb-stage-11.8 --work-dir /tmp/chimeradb-smoke-11.8
```

Use `mariadb-10.11` and distinct directories for `--server 10.11`. The smoke test
starts a private server, checks setup, loopback, SQL↔Mongo gateway, oplog and
real Mongo C driver writes, restart persistence, and shuts down on completion. This validates packaging
staging; it does **not** replace testing `brew install`, `brew services` and
upgrades against real versioned Homebrew kegs.

For the complete formula installation test against the current working tree:

```sh
chimera/packaging/homebrew/local-test.sh --server 11.8
chimera/packaging/homebrew/local-test.sh --server 10.11
```

This creates the private local tap `chimera-local/release-validation`, generates
formulae with a checksum of the current sources, trusts those two generated
formulae when Homebrew requires it, installs each formula without
changing command links, and runs `brew test` with isolated state. It does not
publish a tap or start a global service. Add `--reinstall` after source changes
to rebuild an already installed test formula.

If Homebrew's host toolchain checks prevent a formula build but a current full
Xcode is installed, `stage-with-keg.sh --server 11.8` (or `10.11`) builds and tests
the same scripts against an installed versioned MariaDB keg and its verified
source archive. This gives useful runtime coverage while the host's Command
Line Tools are repaired, without claiming that `brew install` passed.

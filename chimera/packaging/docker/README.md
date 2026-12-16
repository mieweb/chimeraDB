# Runnable Docker image

This is the release image recipe for Docker on an Apple Silicon Mac and
`linux/amd64` in a Linux guest on Intel Proxmox. It installs the same Debian packages
as a native installation. It is separate from `dev-debian.Dockerfile` (compiler
environment) and `build-wcdb-chimera.sh` (seeded WebChart development database).

**Validation status:** both server-series images pass the full runtime smoke
test on Apple Silicon using OrbStack and natively on an Intel Proxmox LXC running
Debian 13 with Docker Engine. Tests include initialization readiness, SQL/Mongo
drivers, change streams and container replacement with persistent data. Details
are tracked in the [release plan](../../../release-plan.md).

## Pull a release

Each published tag includes Linux images for both Apple Silicon (`arm64`) and
Intel/AMD (`amd64`). Choose the MariaDB series for your data volume. The
[GHCR package page](https://github.com/mieweb/chimeraDB/pkgs/container/chimeradb)
lists published versions.

## Start with Docker Compose

On Linux, use Docker Engine 28.0.0 or later when relying on loopback port
isolation. With older engines, other hosts on the same network segment can
reach ports published to localhost. [Docker port publishing](https://docs.docker.com/engine/network/port-publishing/)

From the repository root, open Bash with Docker running. On a Mac using zsh,
run `bash` first. Choose **one** image for this Compose project in that shell.

| MariaDB series | Image selection |
|---|---|
| 11.8 | `export CHIMERA_IMAGE=ghcr.io/mieweb/chimeradb:0.1.0-11.8` |
| 10.11 | `export CHIMERA_IMAGE=ghcr.io/mieweb/chimeradb:0.1.0-10.11` |

If you already exported a locally built image, skip the release-image table.
Use `up -d --wait --pull never` in the startup block to use only that local image.
When restarting an existing
volume, select its original project and MariaDB series. Both images use the
project's `data` volume.

To try the other series alongside that database, use a
[separate project and host ports](#run-a-second-series).

```bash
{
  : "${CHIMERA_IMAGE:?Select and export the image for your MariaDB series first}"
  IFS= read -r -s -p 'SQL root password: ' MARIADB_ROOT_PASSWORD
  printf '\n'
  IFS= read -r -s -p 'Mongo root password: ' MONGO_INITDB_ROOT_PASSWORD
  printf '\n'
  export MARIADB_ROOT_PASSWORD MONGO_INITDB_ROOT_PASSWORD
  docker compose -f chimera/packaging/docker/compose.yaml up -d --wait
}
```

Compose pulls the selected release image on first use and waits for the
database health check. The two passwords initialize a fresh data volume.
When restarting an existing volume, use its existing credentials.

### Run a second series

To try 10.11 alongside 11.8, choose a new Compose project name for a fresh
volume and two unused host ports. For example, set the following in a
separate Bash shell, then run the [startup block](#start-with-docker-compose)
there. Keep these settings for future Compose commands for that instance.

```bash
export COMPOSE_PROJECT_NAME=chimeradb-test-1011
export CHIMERA_IMAGE=ghcr.io/mieweb/chimeradb:0.1.0-10.11
export CHIMERA_SQL_PORT=13307 CHIMERA_MONGO_PORT=37018
```

## Publish a release

The [Publish Docker images workflow](../../../.github/workflows/publish-docker.yml)
runs when a stable GitHub release is published. To publish an existing release,
run the workflow from `main` with the release tag and its full reviewed commit SHA.
The tag must resolve to that commit on `main`, and match the tagged `chimera/VERSION`.

Each architecture builds and runs the Docker smoke test on a native GitHub runner.
The publisher assembles the two tested images for each MariaDB series and writes
its versioned tag to GHCR with the repository's `GITHUB_TOKEN`. For an existing
package, grant this repository write access under its Actions access settings.
On first publication, make the container package public in its GitHub package
settings so users can pull anonymously. If the final anonymous check fails
while the package is private, change its visibility and rerun the failed jobs.

The workflow records the published digest in the run summary. A retry accepts
a tag already at that digest and stops on a different digest. Rerun failed
jobs within seven days to reuse their tested image archives.

## Build, test and run on a Mac

From the repository root with OrbStack (or another Docker engine) running:

```sh
export DOCKER_CONTEXT=orbstack
./chimera/packaging/docker/build.sh --server 10.11 --arch arm64
export CHIMERA_IMAGE="chimeradb:$(cat chimera/VERSION)-10.11-arm64"
./chimera/packaging/docker/test.sh --image "$CHIMERA_IMAGE"
```

After the smoke test passes, use [Start with Docker Compose](#start-with-docker-compose)
in the same shell. It retains the local `CHIMERA_IMAGE` set above.
Use your engine's context instead of `orbstack` when running elsewhere.
Use `--server 11.8` and a matching image tag for that series. Build both series
before calling a release verified. `--packages DIR` reuses previously built
packages from `chimera/packaging/dist/debian/<series>/<arch>/`.

Once Compose reports the service healthy, use the shell where you started
that project to connect to its published ports. Choose the client you want.

```sh
mongosh "mongodb://root@127.0.0.1:${CHIMERA_MONGO_PORT:-27017}/appdb?authSource=admin" --password
```

```sh
mariadb --skip-ssl -h127.0.0.1 --port="${CHIMERA_SQL_PORT:-3306}" -uroot -p
```

For remote access, use the SSH tunnel below. For administrative SQL inside
the container, use `docker compose -f chimera/packaging/docker/compose.yaml exec db mariadb`.
The local root account authenticates through the Unix socket; the password
initializes `root@'%'` for TCP connections. Changing the environment variable
later does not reset an existing volume's password. `_FILE` is supported by the
entrypoint for deployments that provide a mounted secret.

The entrypoint initializes an empty volume once, runs `chimeradb setup`, then
runs MariaDB as `mysql`. An atomic marker claim prevents competing first starts
from initializing the same volume; interrupted initialization is preserved and
refused on the next start. The volume survives `docker compose down`; `down -v`
deletes it. Back up data before upgrading, and do not switch MariaDB series on an
existing volume without a separately tested migration. Replacing a container
with the same series must preserve data; `test.sh` checks this using a fresh
throwaway volume, plus graceful shutdown, driver CRUD, SQL visibility, oplog,
SQL-triggered change streams and the `mongo()` SQL function. It also runs
`test-initialization.sh`, which deterministically tests competing and delayed
initializers with disposable containers and volumes.

## Intel Proxmox

Use a Debian Linux guest on Proxmox with Docker Engine and Compose installed.
The verified deployment is a Debian 13 **LXC** with working Docker nesting;
its Proxmox host was not modified. A VM remains an alternative, but has not been
separately tested in this deployment. Run the same build/test commands inside
the guest with `--arch amd64` and
`CHIMERA_IMAGE="chimeradb:$(cat chimera/VERSION)-10.11-amd64"`.
The images retain their Debian 12 userland on a Debian 13 host. Native amd64
acceptance matters; emulation on a Mac alone does not establish it.

To move an already built Intel image from the Mac without rebuilding on the guest:

```sh
./chimera/packaging/docker/export.sh --server 10.11 --arch amd64
```

Copy the resulting `.tar.gz` and `.sha256` from `chimera/packaging/dist/images/`
to the guest. Verify with `sha256sum -c <image>.tar.gz.sha256`, then
`docker load -i <image>.tar.gz`. Use that image tag with the same Compose file.
These archives contain the image only; they do not contain any database volume
or the local runtime password.

Compose publishes SQL and Mongo on the guest's loopback. Reach them from a Mac
using SSH forwarding, substituting the real guest host:

```sh
ssh -N -L 3306:127.0.0.1:3306 -L 27017:127.0.0.1:27017 user@debian-vm
```

## Listener configuration

Inside the container, the listeners bind `0.0.0.0` so Docker forwarding works.
Compose explicitly publishes to **host** `127.0.0.1`; Docker otherwise publishes
on all interfaces ([Docker documentation](https://docs.docker.com/get-started/docker-concepts/running-containers/publishing-ports/)).
The Mongo listener requires SCRAM-SHA-256. Fresh volumes provision Mongo `root`
against the existing SQL `root@localhost` account. `MONGO_INITDB_ROOT_PASSWORD`
(or `_FILE`) supplies its password; a direct `docker run` falls back to
`MARIADB_ROOT_PASSWORD` if omitted. Compose requires a separate Mongo password.
These initialization variables apply only to new volumes. Existing volumes must
provision credentials with `docker exec -it CONTAINER chimeradb-mongo-user --user root --
--protocol=socket --socket=/run/mysqld/mysqld.sock --user=root` before Mongo data access.
Use application accounts with limited grants for ordinary clients.

The container's explicit insecure-bind opt-in permits plaintext SCRAM over its bridge
network. For encrypted traffic, mount a server certificate/key and configure the TLS
options described in [authentication and TLS](../../README.md#mongo-authentication-and-tls).
Containers sharing the bridge can reach the port; host publishing remains loopback-only.
Authenticated Mongo-to-SQL gateway statements run under the mapped SQL account.

Native Debian and Homebrew installations keep the Mongo listener itself on
loopback. The container override is shipped only in the Docker image.

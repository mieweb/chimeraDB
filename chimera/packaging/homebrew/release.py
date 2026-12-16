#!/usr/bin/env python3
"""Attach source to a published release, or render its formulae for the public tap."""
import argparse
import gzip
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
from urllib.error import HTTPError
from urllib.request import urlopen

PROJECT = "mieweb/chimeraDB"
ROOT = Path(__file__).resolve().parents[3]
FORMULAE = ("chimeradb.rb", "chimeradb@10.11.rb")
VERSION = r"(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)"


def git(*args):
    return subprocess.check_output(["git", "-C", ROOT, *args], text=True).strip()


def public_release(tag):
    endpoint = f"tags/{tag}" if tag else "latest"
    with urlopen(f"https://api.github.com/repos/{PROJECT}/releases/{endpoint}", timeout=30) as response:
        release = json.load(response)
    actual = release["tag_name"]
    if (release["draft"] or release["prerelease"] or not re.fullmatch("v" + VERSION, actual)
            or (tag and tag != actual)):
        raise ValueError("expected a published stable vMAJOR.MINOR.PATCH release")
    return actual


def checksum(stream):
    digest = hashlib.sha256()
    for chunk in iter(lambda: stream.read(1024 * 1024), b""):
        digest.update(chunk)
    return digest.hexdigest()


def download(url, destination):
    try:
        with urlopen(url, timeout=60) as response, destination.open("wb") as target:
            shutil.copyfileobj(response, target)
    except HTTPError as error:
        if error.code == 404:
            return False
        raise
    return True


def release_assets(tag, work, publish):
    """Reuse the published gzip stream if it contains the exact archive for this commit."""
    version = tag[1:]
    commit = git("rev-parse", "--verify", f"refs/tags/{tag}^{{commit}}")
    subprocess.run(["git", "-C", ROOT, "merge-base", "--is-ancestor", commit, "origin/main"], check=True)
    if git("show", f"{commit}:chimera/VERSION") != version:
        raise ValueError("tag and committed chimera/VERSION differ")
    subprocess.run([ROOT / "chimera/packaging/source.sh", "--ref", commit, "--output", work], check=True)
    archive = work / f"chimeradb-{version}.tar.gz"
    base = f"https://github.com/{PROJECT}/releases/download/{tag}"
    existing = work / "download"
    missing = []
    if download(f"{base}/{archive.name}", existing):
        with gzip.open(archive, "rb") as expected, gzip.open(existing, "rb") as actual:
            if checksum(expected) != checksum(actual):
                raise ValueError(f"published {archive.name} differs from Git tag {commit}")
        existing.replace(archive)
    else:
        missing.append(archive)
    with archive.open("rb") as source:
        sha = checksum(source)
    digest_file = work / f"{archive.name}.sha256"
    digest_file.write_text(f"{sha}  {archive.name}\n")
    for sidecar in (digest_file, work / f"{archive.name}.build-info.txt"):
        if not download(f"{base}/{sidecar.name}", existing):
            missing.append(sidecar)
        elif existing.read_bytes() != sidecar.read_bytes():
            raise ValueError(f"published {sidecar.name} conflicts with release {tag}")
    if missing:
        if not publish:
            raise ValueError(f"missing public release assets: {', '.join(f.name for f in missing)}")
        # No --clobber. A concurrent upload fails and is verified on retry.
        subprocess.run(["gh", "release", "upload", tag, "--repo", PROJECT, *missing], check=True)
    return commit, archive, f"{base}/{archive.name}", sha


def render(tag, commit, archive, url, sha, tap, work):
    destination = tap / "Formula"
    version = tag[1:]
    existing = [destination / file for file in FORMULAE]
    if any(path.exists() for path in existing):
        versions = []
        for path in existing:
            if path.is_symlink() or not path.is_file():
                raise ValueError(f"missing or invalid existing tap formula {path}")
            match = re.search(r'^  version "(' + VERSION + r')"$', path.read_text(), re.MULTILINE)
            if not match:
                raise ValueError(f"cannot identify version in {path}")
            versions.append(match.group(1))
        if versions[0] != versions[1]:
            raise ValueError("the published formula versions differ")
        if tuple(map(int, versions[0].split("."))) > tuple(map(int, version.split("."))):
            raise ValueError(f"refusing tap downgrade from {versions[0]} to {version}")
    else:
        versions = []
    # Use the exact template and renderer from the tagged release.
    renderer = work / "render-formula.py"
    for path in (renderer, work / "formula.rb.in"):
        path.write_bytes(subprocess.check_output(["git", "-C", ROOT, "show",
                         f"{commit}:chimera/packaging/homebrew/{path.name}"]))
    rendered = work / "Formula"
    subprocess.run([sys.executable, renderer, "--url", url, "--source-archive", archive,
                    "--sha256", sha, "--output", rendered], check=True)
    if versions and versions[0] == version:
        if any(path.read_bytes() != (rendered / path.name).read_bytes() for path in existing):
            raise ValueError(f"refusing to replace different formulae at the same version {version}")
        print(f"{tag} is already in the tap")
        return
    destination.mkdir(parents=True, exist_ok=True)
    for path in existing:
        shutil.copyfile(rendered / path.name, path)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("publish-source").add_argument("--tag", required=True)
    tap_parser = commands.add_parser("prepare-tap")
    tap_parser.add_argument("--tag", help="defaults to the latest published non-prerelease")
    tap_parser.add_argument("--tap", type=Path, required=True, help="tap checkout or staging directory")
    options = parser.parse_args()
    if options.tag and not re.fullmatch("v" + VERSION, options.tag):
        parser.error("expected vMAJOR.MINOR.PATCH")
    try:
        selected = public_release(options.tag)
        with TemporaryDirectory() as temporary:
            work = Path(temporary)
            publish = options.command == "publish-source"
            values = release_assets(selected, work, publish)
            if not publish:
                render(selected, *values, options.tap.resolve(), work)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(f"Homebrew release: {error}")

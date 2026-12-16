#!/usr/bin/env python3
"""Exercise immutable release retries against a temporary Git repo and in-memory assets."""
import gzip
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import release


class ReleaseTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.repo = self.root / "repo"
        brew = self.repo / "chimera/packaging/homebrew"
        brew.mkdir(parents=True)
        here = Path(__file__).resolve().parent
        shutil.copy2(here.parent / "source.sh", brew.parent / "source.sh")
        for name in ("formula.rb.in", "render-formula.py"):
            shutil.copy2(here / name, brew / name)
        (self.repo / "chimera/VERSION").write_text("1.0.0\n")
        (self.repo / "README.md").write_text("# Fixture\n")
        self.git("init", "-q", "-b", "main")
        self.git("add", ".")
        self.git("-c", "user.name=test", "-c", "user.email=test@example.invalid", "commit", "-qm", "source")
        self.git("tag", "v1.0.0")
        self.git("update-ref", "refs/remotes/origin/main", "HEAD")
        self.assets = {}
        self.uploads = []
        root_patch = patch.object(release, "ROOT", self.repo)
        download_patch = patch.object(release, "download", self.download)
        run = subprocess.run

        def simulate_upload(command, **kwargs):
            if command[0] != "gh":
                return run(command, **kwargs)
            self.assertEqual(command[:6], ["gh", "release", "upload", "v1.0.0", "--repo", "mieweb/chimeraDB"])
            for path in command[6:]:
                self.assertNotIn(path.name, self.assets)
                self.uploads.append(path.name)
                self.assets[path.name] = path.read_bytes()

        run_patch = patch.object(release.subprocess, "run", side_effect=simulate_upload)
        for item in (root_patch, download_patch, run_patch):
            item.start()
            self.addCleanup(item.stop)
        self.work = self.root / "work"
        self.work.mkdir()
        self.archive = "chimeradb-1.0.0.tar.gz"

    def git(self, *args):
        subprocess.run(["git", "-C", self.repo, *args], check=True)

    def download(self, url, path):
        asset = url.rsplit("/", 1)[1]
        if asset not in self.assets:
            return False
        path.write_bytes(self.assets[asset])
        return True

    def prepare(self, publish=True):
        return release.release_assets("v1.0.0", self.work, publish)

    def test_partial_upload_reuses_the_published_compression(self):
        self.prepare()
        data = gzip.decompress(self.assets[self.archive])
        self.assets = {self.archive: gzip.compress(data, compresslevel=1, mtime=0)}
        self.uploads.clear()
        self.prepare()
        self.assertCountEqual(self.uploads, [self.archive + ".sha256", self.archive + ".build-info.txt"])
        self.uploads.clear()
        self.prepare()
        self.assertEqual(self.uploads, [])

    def test_existing_conflicts_block_other_uploads(self):
        self.prepare()
        del self.assets[self.archive + ".sha256"]
        self.assets[self.archive + ".build-info.txt"] = b"previous source commit"
        self.uploads.clear()
        with self.assertRaisesRegex(ValueError, "conflicts"):
            self.prepare()
        self.assertEqual(self.uploads, [])
        self.assets[self.archive] = gzip.compress(b"different tagged source")
        with self.assertRaisesRegex(ValueError, "differs from Git"):
            self.prepare()

    def test_tap_refuses_downgrades_and_same_version_changes(self):
        self.prepare()
        args = self.prepare(publish=False)
        tap = self.root / "tap"
        def render():
            release.render("v1.0.0", *args, tap, self.work)
        render()
        render()
        formulae = [tap / "Formula" / name for name in release.FORMULAE]
        formulae[0].write_text(formulae[0].read_text() + "# local edit\n")
        with self.assertRaisesRegex(ValueError, "same version"):
            render()
        for file in formulae:
            file.write_text(file.read_text().replace('version "1.0.0"', 'version "2.0.0"'))
        with self.assertRaisesRegex(ValueError, "downgrade"):
            render()


if __name__ == "__main__":
    unittest.main()

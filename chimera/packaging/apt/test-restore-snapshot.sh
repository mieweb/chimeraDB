#!/usr/bin/env bash
# Exercise snapshot restoration against disposable local Git repositories.
set -euo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
work=$(cd "$work" && pwd -P)
source_repo="$work/source"
remote="$work/origin.git"
snapshot_ref=refs/heads/apt-repository

# All Git operations, including those in the helper, stay inside the fixtures.
unset GIT_DIR GIT_WORK_TREE GIT_COMMON_DIR GIT_INDEX_FILE
export GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1 GIT_ALLOW_PROTOCOL=file
export GIT_CEILING_DIRECTORIES="$work"
export GIT_AUTHOR_NAME=Fixture GIT_AUTHOR_EMAIL=fixture@example.invalid
export GIT_COMMITTER_NAME="$GIT_AUTHOR_NAME" GIT_COMMITTER_EMAIL="$GIT_AUTHOR_EMAIL"
git init -q --bare --initial-branch=main "$remote"
git init -q --initial-branch=main "$source_repo"
git -C "$source_repo" remote add origin "$remote"
printf 'source tree only\n' > "$source_repo/source.txt"
git -C "$source_repo" add source.txt
git -C "$source_repo" commit -qm 'Initial source'
git -C "$source_repo" push -q origin HEAD:refs/heads/main

restore() (
  cd "$source_repo"
  bash "$here/restore-snapshot.sh" "$1" "$2"
)
fail() { echo "FAIL: $*" >&2; exit 1; }
reject() {
  local initialize=$1 target="$work/$2"
  if restore "$initialize" "$target"; then fail "unexpected success: $2"; fi
  [[ ! -e "$target/.git" ]] || fail "left a usable Git worktree: $target"
  if git -C "$source_repo" worktree list --porcelain | grep -Fxq "worktree $target"; then
    fail "registered a worktree for a rejected operation: $target"
  fi
}

reject false missing-initial-history
first="$work/first"
restore true "$first"
[[ $(git -C "$first" rev-parse --is-inside-work-tree) == true ]] || fail 'missing initial worktree'
if git -C "$first" rev-parse --verify -q HEAD >/dev/null; then fail 'first publication has a parent'; fi
[[ -z $(git -C "$first" ls-files --cached --others) ]] || fail 'initial worktree contains source files'
printf 'published bytes\n' > "$first/snapshot.txt"
git -C "$first" add snapshot.txt
git -C "$first" commit -qm 'First snapshot'
published=$(git -C "$first" rev-parse HEAD)
git -C "$first" push -q origin "HEAD:$snapshot_ref"
git -C "$source_repo" worktree remove "$first"

git -C "$source_repo" update-ref -d refs/remotes/origin/apt-repository "$published"
reject true already-published
restored="$work/restored"
restore false "$restored"
[[ $(git -C "$restored" rev-parse HEAD) == "$published" ]] || fail 'wrong retained commit'
printf 'published bytes\n' | cmp - "$restored/snapshot.txt"
git -C "$restored" commit -qm 'Next snapshot' --allow-empty
[[ $(git -C "$restored" rev-parse HEAD^) == "$published" ]] || fail 'publication lost its parent'
git -C "$source_repo" worktree remove "$restored"

# A cached remote-tracking ref must not conceal deletion from the live remote.
git -C "$source_repo" fetch -q origin "$snapshot_ref:refs/remotes/origin/apt-repository"
git -C "$remote" update-ref -d "$snapshot_ref" "$published"
reject false deleted-history

git -C "$source_repo" remote set-url origin "$work/unavailable.git"
reject true unavailable-remote
printf 'PASS: initial publication, retained history, and unavailable remote\n'

#!/usr/bin/env bash
# Prepare the worktree that will hold the next signed APT repository.
set -euo pipefail
if [[ $# != 2 || ( $1 != false && $1 != true ) ]]; then
  echo 'usage: restore-snapshot.sh true|false WORKTREE' >&2
  exit 1
fi
first_publication=$1
worktree=$2
ref=refs/heads/apt-repository

if [[ "$first_publication" == false ]]; then
  if ! git fetch --no-tags origin "$ref"; then
    echo 'Cannot fetch the retained APT snapshot. Restore the original apt-repository branch before publishing.' >&2
    exit 1
  fi
  git worktree add --detach "$worktree" FETCH_HEAD
else
  status=0
  git ls-remote --exit-code --refs origin "$ref" >/dev/null || status=$?
  case $status in
    0) echo 'An APT snapshot already exists. Clear first_publication to use its signed history.' >&2; exit 1 ;;
    2) ;; # Git reached the remote and found no matching ref.
    *) echo 'Cannot confirm that the remote APT snapshot is absent.' >&2; exit "$status" ;;
  esac
  git worktree add --detach --no-checkout "$worktree" HEAD
  git -C "$worktree" switch --orphan apt-repository
fi

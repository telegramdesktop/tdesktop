#!/usr/bin/env bash
# Usage: sync_upstream.sh {tag}
# Applies everything released in telegramdesktop/tdesktop up to {tag} on top
# of HEAD as one commit, and checks it out. Nothing changes on a conflict.
#
# A squashed commit is used instead of a merge, and .github/workflows is
# always kept as it is in the fork, because the Actions token is not allowed
# to push upstream commits that touch workflow files.
set -euo pipefail

TAG=$1
UPSTREAM=${UPSTREAM:-https://github.com/telegramdesktop/tdesktop.git}
WORKFLOWS=.github/workflows

current=v$(sed -n 's/^AppVersionStrSmall *//p' Telegram/build/version | tr -d '\r')
git fetch --quiet --no-tags "$UPSTREAM" \
  "+refs/tags/$current:refs/upstream/current" \
  "+refs/tags/$TAG:refs/upstream/next"
base=$(git rev-parse 'refs/upstream/current^{commit}')
next=$(git rev-parse 'refs/upstream/next^{commit}')

# The fork may already have newer upstream commits than its version says.
merged=$(git merge-base HEAD "$next" || true)
if [ -n "$merged" ] && git merge-base --is-ancestor "$base" "$merged"; then
  base=$merged
fi

with_fork_workflows() {
  local index tree
  index=$(mktemp -u)
  GIT_INDEX_FILE=$index git read-tree "$1"
  GIT_INDEX_FILE=$index git rm -r -q --cached --ignore-unmatch "$WORKFLOWS"
  GIT_INDEX_FILE=$index git read-tree --prefix="$WORKFLOWS/" "HEAD:$WORKFLOWS"
  tree=$(GIT_INDEX_FILE=$index git write-tree)
  rm -f "$index"
  git commit-tree "$tree" -m "$1"
}

if ! result=$(git merge-tree --write-tree --name-only --no-messages \
    --merge-base="$(with_fork_workflows "$base")" \
    HEAD "$(with_fork_workflows "$next")"); then
  echo "Conflicts between the fork changes and $TAG:"
  tail -n +2 <<< "$result"
  exit 1
fi

commit=$(git commit-tree "$result" -p HEAD \
  -m "Update to Telegram Desktop ${TAG#v}." \
  -m "Upstream-commit: $next")
git checkout --quiet --detach "$commit"

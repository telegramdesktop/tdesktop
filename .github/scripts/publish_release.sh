#!/usr/bin/env bash
# Usage: publish_release.sh {version} {commit} {files}
# Publishes {files} as the v{version} release and deletes all other releases
# of the repository in GH_REPO, together with their tags.
set -euo pipefail

VERSION=$1
COMMIT=$2
shift 2

releases() {
  gh api "repos/$GH_REPO/releases?per_page=100" --jq "$1"
}

# Drafts are left by a run that failed here.
for id in $(releases '.[] | select(.draft) | .id'); do
  gh api -X DELETE "repos/$GH_REPO/releases/$id"
done
old=$(releases '.[] | select(.draft | not) | .tag_name')

sed "s/{version}/$VERSION/g" .github/release_notes.md > notes.txt
gh release create "draft-$COMMIT" "$@" \
  --repo "$GH_REPO" \
  --draft \
  --target "$COMMIT" \
  --title "Telegram Desktop $VERSION" \
  --notes-file notes.txt
id=$(releases ".[] | select(.draft and .tag_name == \"draft-$COMMIT\") | .id")
[ -n "$id" ]

for tag in $old; do
  gh release delete "$tag" --repo "$GH_REPO" --yes --cleanup-tag
done

gh api -X PATCH "repos/$GH_REPO/releases/$id" \
  -f tag_name="v$VERSION" \
  -f target_commitish="$COMMIT" \
  -F draft=false \
  -f make_latest=true \
  --jq .html_url

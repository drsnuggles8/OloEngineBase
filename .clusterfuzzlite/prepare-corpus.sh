#!/usr/bin/env bash
set -euo pipefail

store="$GITHUB_WORKSPACE/olo-cflite-corpus.git"
remote="$GITHUB_SERVER_URL/$GITHUB_REPOSITORY.git"
corpus_ref=refs/heads/fuzz-corpus

# Give ClusterFuzzLite a local mirror so its full clone fetches only corpus
# history. PR runs use checked-in seeds until the first nightly publishes.
git init --bare --initial-branch=fuzz-corpus "$store"
git -C "$store" remote add origin "$remote"
branch=$(git -C "$store" ls-remote origin "$corpus_ref")
if [[ -n "$branch" ]]; then
    git -C "$store" fetch --no-tags origin "$corpus_ref:$corpus_ref"
else
    tree=$(git -C "$store" mktree </dev/null)
    commit=$(git -C "$store" -c user.name='ClusterFuzzLite' \
        -c user.email='41898282+github-actions[bot]@users.noreply.github.com' \
        commit-tree "$tree" -m 'Initialize ClusterFuzzLite corpus')
    git -C "$store" update-ref "$corpus_ref" "$commit"
fi

# Git in the Docker action checks ownership of its local remote.
sudo chown -R root:root "$store"

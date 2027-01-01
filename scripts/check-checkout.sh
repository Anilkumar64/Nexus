#!/bin/sh
set -eu

root=$(git -C "$(dirname "$0")" rev-parse --show-toplevel)
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT

git clone --quiet --no-local -- "$root" "$tmp/nexus"
cd "$tmp/nexus"
git ls-files --error-unmatch README.md .gitignore >/dev/null

for dir in include/nexus src apps tests benchmarks configs scripts docs; do
    if [ ! -d "$dir" ]; then
        echo "Missing directory in fresh clone: $dir" >&2
        exit 1
    fi
done

mkdir -p build logs .cache/clangd/index .vscode/ipch
touch build/dummy-artifact logs/run.txt nexus.log .cache/clangd/index/example.idx .vscode/ipch/example.ipch

# A contributor's global ignore rules could hide a missing project rule.
changes=$(git -c core.excludesFile=/dev/null status --porcelain --untracked-files=all)
if [ -n "$changes" ]; then
    printf 'Unexpected changes in fresh clone:\n%s\n' "$changes" >&2
    exit 1
fi
echo "PASS: All eight directories exist and git status is clean."

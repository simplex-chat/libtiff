#!/bin/sh
# Run the extended GoogleTest suite with a verified libtiff-pics snapshot.
# The dedicated CI job serializes updates to its persistent cache.
set -eu

executable=${1:?Pass the path to the system_tiff_corpus test executable}
: "${TIFF_CORPUS_CACHE:?Set TIFF_CORPUS_CACHE to the jail-visible image archive root}"

manifest=test/system/libtiff-pics.sha256
revision=99da18e065f52254d334bbe1d9912d639092a041
manifest_hash=$(cmake -E sha256sum "$manifest")
pics_cache="$TIFF_CORPUS_CACHE/libtiff-pics"
snapshot="$pics_cache/libtiff-pics-$revision-${manifest_hash%% *}"

verify_snapshot()
{
    while read -r expected filename; do
        if ! actual=$(cd "$1" && cmake -E sha256sum "$filename") ||
            [ "$actual" != "$expected  $filename" ]; then
            echo "Checksum verification failed for libtiff-pics/$filename" >&2
            return 1
        fi
    done < "$manifest"
}

if [ ! -d "$snapshot" ]; then
    mkdir -p "$pics_cache"
    staging=$(mktemp -d "$pics_cache/.libtiff-pics.XXXXXXXX")
    trap 'rm -rf "$staging"' EXIT
    trap 'exit 1' HUP INT TERM
    git -C "$staging" init --quiet
    git -C "$staging" remote add origin https://gitlab.com/libtiff/libtiff-pics.git
    git -C "$staging" fetch --quiet --depth=1 origin "$revision"
    GIT_LFS_SKIP_SMUDGE=1 git -C "$staging" checkout --quiet --detach "$revision"
    paths=$(awk '{print $2}' "$manifest" | paste -sd , -)
    git -C "$staging" lfs pull --include="$paths" --exclude="" origin
    verify_snapshot "$staging"
    mv "$staging" "$snapshot"
else
    verify_snapshot "$snapshot"
fi

echo "Using libtiff-pics revision $revision from $snapshot"
export TIFF_CORPUS_PICS_DIR="$snapshot"
"$executable" '--gtest_filter=ExtendedTiffCorpus.*'

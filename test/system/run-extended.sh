#!/bin/sh
# Run the extended GoogleTest suite against the mounted archive.
set -eu

executable=${1:?Pass the path to the system_tiff_corpus test executable}
: "${TIFF_CORPUS_CACHE:?Set TIFF_CORPUS_CACHE to the jail-visible image archive root}"

export TIFF_CORPUS_OPENSLIDE_DIR="$TIFF_CORPUS_CACHE/openslide"
export TIFF_CORPUS_OPENSLIDE_REFERENCE="$TIFF_CORPUS_CACHE/libtiff-test-data/openslide/openslide-reference.tsv"
export TIFF_CORPUS_PICS_DIR="$TIFF_CORPUS_CACHE/libtiff-pics"
export TIFF_CORPUS_PICS_REFERENCE="$TIFF_CORPUS_CACHE/libtiff-test-data/libtiff-pics/libtiff-pics-reference.tsv"
pics_checksums="$TIFF_CORPUS_CACHE/libtiff-test-data/libtiff-pics/libtiff-pics.sha256"

for reference in "$TIFF_CORPUS_OPENSLIDE_REFERENCE" "$TIFF_CORPUS_PICS_REFERENCE" "$pics_checksums"; do
    if [ ! -s "$reference" ]; then
        echo "Missing or empty corpus data: $reference" >&2
        exit 1
    fi
done

# LFS object IDs pin the archive bytes and detect unhydrated pointer files.
have_checksum=false
while IFS= read -r entry || [ -n "$entry" ]; do
    [ -n "$entry" ] || continue
    have_checksum=true
    expected=${entry%%  *}
    filename=${entry#*  }
    if ! actual=$(cd "$TIFF_CORPUS_PICS_DIR" && cmake -E sha256sum "$filename") ||
        [ "$actual" != "$expected  $filename" ]; then
        echo "Checksum verification failed for libtiff-pics/$filename" >&2
        exit 1
    fi
done < "$pics_checksums"
if ! "$have_checksum"; then
    echo "No libtiff-pics checksums in $pics_checksums" >&2
    exit 1
fi

extracted=
cleanup()
{
    if [ -n "$extracted" ]; then
        rm -rf "$extracted"
    fi
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

# Some TIFF images are stored in ZIP files. Extract just the referenced
# members into writable, per-run scratch space.
zip_members=$(awk -F '\t' '$1 == "file" && $2 ~ /!/ {print $2}' "$TIFF_CORPUS_OPENSLIDE_REFERENCE")
if [ -n "$zip_members" ]; then
    extracted=$(mktemp -d "${TMPDIR:-/tmp}/libtiff-openslide.XXXXXXXX")
    export TIFF_CORPUS_OPENSLIDE_UNPACKED="$extracted"
    while IFS= read -r source; do
        archive=${source%%!*}
        member=${source#*!}
        destination="$extracted/$archive/$member"
        mkdir -p "$(dirname "$destination")"
        unzip -p "$TIFF_CORPUS_OPENSLIDE_DIR/$archive" "$member" > "$destination"
    done <<EOF
$zip_members
EOF
fi
"$executable" '--gtest_filter=ExtendedTiffCorpus.*'

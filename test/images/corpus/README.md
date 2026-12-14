# TIFF corpus fixtures

The routine GoogleTest suite uses these fixtures through the public libtiff
API. With GoogleTest enabled, run `ctest --test-dir build -L system` or
`make -C test/system check` from a configured Autotools build. Normal test
runs include the routine corpus.

## Fixture sources

- `gdal/` holds nine unmodified GDAL Autotest TIFFs from commit
  `b5a9fab4df12cb9e2d1b7db95a5d9902f1cc4720` (v3.12.0). The
  [fixture directory][gdal] contains the originals. Find
  `byte_little_endian_golden.tif` in its `cog/` subdirectory. The GDAL project
  describes the test data as intended to be freely redistributable in the
  [Autotest README][gdaldist]. See [GDAL's general licence notice](gdal/LICENSE.txt).
- `tubhiswt-2D/` contains the two unmodified TIFF members of
  [tubhiswt-2D.zip][omezip]. Josh Bembenek prepared and imaged the
  *C. elegans* embryos on a WiscScan multiphoton workstation. The OME
  Consortium publishes the Bio-Formats 5.2.0-m4 exports in its
  [OME-TIFF sample-data collection][ome] under [CC BY 4.0][ccby].
  The archive SHA-256 is
  `1c7442a455a9382c5a2f166a61f6481b29d67a7338b70a5470b5f7f060b75127`.
- `generate.py` regenerates the project-original big-endian complex,
  orientation, alpha, pyramid, sidecar, and packed-bit fixtures. It serializes TIFF bytes independently of
  libtiff. The expected pixel values are derived from the specified patterns.
  Run `python3 test/images/corpus/generate.py` to regenerate them.

The [SHA-256 manifest](SHA256SUMS) records the distributed image bytes.
For the authentic fixtures, the raster oracles were calculated independently
from uncompressed source pixels. The tiled LZW file shares the uncompressed
GDAL raster. Standard GeoTIFF projection and COG conformance checks belong
to the corresponding geospatial tools.

## Extended suite

The GitLab job `freebsd-tiff-corpus` targets the FreeBSD runner jail
tagged `freebsd15` and `tiff-corpus`. Set `TIFF_CORPUS_CACHE` in the
`environment` array of each eligible runner's `[[runners]]` block in
`config.toml`. Use the shared image archive root visible inside that
runner's jail. For an image archive mounted at `/images`:

```toml
environment = ["TIFF_CORPUS_CACHE=/images"]
```

The job runs on protected refs and merge request pipelines in the upstream
libtiff project. It uses the Debug executable and shared libtiff from the
`freebsd15` build, so the corpus runner must have compatible system and codec
libraries. The job checks which libtiff the loader resolves before running the
tests. Stage a hydrated `libtiff-pics/` checkout and the
`openslide/` archive under that root, alongside the `libtiff-test-data/`
reference repository. The job verifies fixture checksums and reads the mounted
archive directly. It needs writable scratch space for selected ZIP members.

Very large files can be staged on the host and mounted read-only into the
jail when corresponding tests are added. Keep restricted fixtures on a
separate mount exposed only to jobs authorized to read them.

[gdal]: https://github.com/OSGeo/gdal/tree/b5a9fab4df12cb9e2d1b7db95a5d9902f1cc4720/autotest/gcore/data
[gdaldist]: https://github.com/OSGeo/gdal/blob/b5a9fab4df12cb9e2d1b7db95a5d9902f1cc4720/autotest/README.md
[omezip]: https://downloads.openmicroscopy.org/images/OME-TIFF/2016-06/tubhiswt-2D.zip
[ome]: https://docs.openmicroscopy.org/ome-model/6.2.2/ome-tiff/data.html
[ccby]: https://creativecommons.org/licenses/by/4.0/

## libtiff-pics checkout

The extended suite checks all tracked TIFFs in the staged checkout. The
references in `$TIFF_CORPUS_CACHE/libtiff-test-data/libtiff-pics/` identify
the checkout revision and pin each file with its Git LFS SHA-256 object ID.

The reference checks each main IFD and probes encoded strips and tiles.
Decoded comparisons include packed samples, separate planes, floating-point
samples, CCITT fax, and JPEG. TIFF-FX JBIG, SGILog, and old JPEG directories
without an independent decoded reference still get metadata and file
checksum checks. The old-JPEG codec does not expose raw striles. Where it
has a standalone JPEG interchange stream, the generator samples luminance.

Regenerate the reference with tifffile and imagecodecs from a hydrated
libtiff-pics checkout:

```sh
python3 test/system/generate-corpus-reference.py --libtiff-pics \
  /zarchive/images/libtiff-pics > /tmp/libtiff-pics-reference.tsv
```

Review the output before updating the archive reference and the
corresponding checksum list.

## OpenSlide archive

The extended suite reads the public [OpenSlide test-data archive][oscatalogue]
under `$TIFF_CORPUS_CACHE/openslide/`. Reference metadata lives in the sibling
archive repository `$TIFF_CORPUS_CACHE/libtiff-test-data/openslide/`. Its
`openslide-inventory.json` accounts for all 66 entries on bair and records
publisher checksums and reuse terms. Its `openslide-reference.tsv` covers 43
images, including the TIFF view of dual-format DICOM members, the TIFF
directories in Olympus VSI, and six readable NDPI files. The largest NDPI uses vendor-specific
offsets above 4 GiB. Its TIFF view could not be opened. The inventory
records that file and the collections with no standalone TIFF view.

The reference file is tab-separated with one `file` record per tested asset,
one `directory` record for each main IFD, and up to two `strile` records per
directory. It pins geometry, directory and strile offsets, sample format,
photometric interpretation, compression, plane layout and other TIFF tag
values. The strile checks include an exact hash of the encoded bytes and
point samples of decoded pixels. JPEG comparisons allow a difference of
three values per 8-bit channel. The probes include the centre and a candidate
with more detail, chosen by compressed size. Proprietary JPEG 2000 codes in
Aperio images get TIFF metadata and encoded-strile comparisons. Their
decodable associated images still get pixel comparisons.

The job opens mounted images in place. It extracts only the referenced
ZIP members into writable scratch space, about 875 MiB in total, and
removes the temporary files on exit. The archive mount can be read-only.
The job reads selected strips and tiles from each image.

Generate expectations with `tifffile` and `imagecodecs`. They parse the TIFF
and decode its individual compressed segments independently of libtiff.
The OpenSlide library's TIFF backends use libtiff, so the tests use the
OpenSlide project's image bytes and provenance as inputs to separate
readers. Run the generator against a mounted archive to regenerate all
entries marked `tested` in the inventory:

```sh
python3 test/system/generate-corpus-reference.py /zarchive/images/openslide \
  > /tmp/openslide-reference.tsv
```

The generator reads the inventory from the sibling metadata repository.
Pass `--inventory` to use another copy, or pass image paths, including
`archive.zip!member`, to regenerate a subset. Review the generated reference
before replacing the one on the host. The reference records the package
versions used.

To run the extended checks locally, point `TIFF_CORPUS_CACHE` at the shared
root and use `sh test/system/run-extended.sh` with the path to the built
`system_tiff_corpus` program.

[oscatalogue]: https://openslide.cs.cmu.edu/download/openslide-testdata/index.json

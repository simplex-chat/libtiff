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
libtiff project. The script checks that the selected runner
supplied the archive root and looks for the pinned snapshot in its
`libtiff-pics/` subdirectory. Keep collections such as `openslide/`
alongside it. Pre-stage the snapshot for a read-only mount. A cache miss
requires write access to populate `libtiff-pics/` and Git LFS to fetch the
two selected camera TIFFs. The script checks the SHA-256 values in
`test/system/libtiff-pics.sha256` on each run.

For local development, set `TIFF_CORPUS_PICS_DIR` to an already hydrated
libtiff-pics checkout and run the `system_tiff_corpus` binary with
`--gtest_filter=ExtendedTiffCorpus.*`.

Very large files can be staged on the host and mounted read-only into the
jail when corresponding tests are added. Keep restricted fixtures on a
separate mount exposed only to jobs authorized to read them.

[gdal]: https://github.com/OSGeo/gdal/tree/b5a9fab4df12cb9e2d1b7db95a5d9902f1cc4720/autotest/gcore/data
[gdaldist]: https://github.com/OSGeo/gdal/blob/b5a9fab4df12cb9e2d1b7db95a5d9902f1cc4720/autotest/README.md
[omezip]: https://downloads.openmicroscopy.org/images/OME-TIFF/2016-06/tubhiswt-2D.zip
[ome]: https://docs.openmicroscopy.org/ome-model/6.2.2/ome-tiff/data.html
[ccby]: https://creativecommons.org/licenses/by/4.0/

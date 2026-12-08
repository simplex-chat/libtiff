#!/usr/bin/env python3
"""Generate bounded TIFF references with tifffile and imagecodecs, independently of libtiff."""

import argparse
import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import zipfile

import imagecodecs
import numpy
import tifffile

LIMIT = 16 * 1024 * 1024
FNV_OFFSET = 0xCBF29CE484222325
FNV_PRIME = 0x100000001B3
PIXEL_CODECS = {1, 5, 7, 8, 32773, 32946}


def fnv_bytes(data):
    value = FNV_OFFSET
    for byte in data:
        value = ((value ^ byte) * FNV_PRIME) & ((1 << 64) - 1)
    return value


def choose_striles(page, counts, tiled, all_planes):
    """Select the centre and a likely detailed strile, with bounded reads."""
    if tiled:
        across = (page.imagewidth + page.tilewidth - 1) // page.tilewidth
        centre = (page.imagelength // 2 // page.tilelength) * across
        centre += page.imagewidth // 2 // page.tilewidth
    else:
        centre = page.imagelength // 2 // page.rowsperstrip
    eligible = [i for i, size in enumerate(counts) if 0 < size <= LIMIT]
    planes = page.samplesperpixel if all_planes and int(page.planarconfig) == 2 else 1
    for plane in range(planes):
        per_plane = len(counts) // planes
        candidates = [i for i in eligible if i // per_plane == plane]
        if not candidates:
            continue
        nearest = min(candidates, key=lambda i: abs(i - plane * per_plane - centre))
        yield nearest
        # Prefer a second candidate with greater compressed detail.
        if int(page.compression) != 1:
            largest = max(candidates, key=counts.__getitem__)
            if largest != nearest:
                yield largest


def pixels(page, index, raw):
    """Return valid-region probes as byte offsets and expected sample values."""
    compression = int(page.compression)
    if (
        compression not in PIXEL_CODECS
        or page.dtype.name != "uint8"
        or int(page.planarconfig) != 1
        or page.samplesperpixel not in (1, 3)
        or page.imagedepth != 1
        or int(page.photometric) not in (0, 1, 2, 6)
    ):
        return []
    if compression == 7 and page.samplesperpixel != 3:
        return []
    if int(page.photometric) == 6 and compression != 7:
        return []
    width = page.tilewidth if page.is_tiled else page.imagewidth
    height = page.tilelength if page.is_tiled else min(page.rowsperstrip, page.imagelength)
    if width * height * page.samplesperpixel > LIMIT:
        return []
    decoded, position, shape = page.decode(raw, index, jpegtables=page.jpegtables)
    samples = page.samplesperpixel
    valid_width = min(shape[2], page.imagewidth - position[3])
    valid_height = min(shape[1], page.imagelength - position[2])
    if valid_width <= 0 or valid_height <= 0 or shape[2] != width:
        return []
    return sample_points(decoded[0], width, valid_width, valid_height, samples,
                         3 if compression == 7 else 0)


def sample_points(decoded, stride, width, height, channels, tolerance):
    probes = []
    for x, y in [
        (width // 4, height // 4),
        (width // 2, height // 2),
        (width * 3 // 4, height * 3 // 4),
    ]:
        for c in range(channels):
            probes.append(((y * stride + x) * channels + c,
                           int(decoded[y, x, c]), tolerance))
    return probes


def pics_pixels(page, index, raw):
    """Sample the native decoded strile layout, including packed and planar data."""
    compression = int(page.compression)
    photo = int(page.photometric)
    bits = page.bitspersample
    width = page.tilewidth if page.is_tiled else page.imagewidth
    height = page.tilelength if page.is_tiled else min(page.rowsperstrip, page.imagelength)
    channels = page.samplesperpixel if int(page.planarconfig) == 1 else 1
    row_bytes = (width * channels * bits + 7) // 8
    if row_bytes * height > LIMIT:
        return []
    if photo == 6 and compression in (1, 5):
        # TIFF stores subsampled YCbCr as clumps of Y values followed by Cb and Cr.
        clumps = raw if compression == 1 else imagecodecs.lzw_decode(raw)
        return [(i, clumps[i], 0) for i in (len(clumps) // 4, len(clumps) // 2,
                                            len(clumps) * 3 // 4) if i < len(clumps)]
    if compression not in PIXEL_CODECS | {2, 3, 4} or (
        photo == 6 and compression != 7
    ):
        return []
    if compression == 7 and photo == 6:
        return pixels(page, index, raw)
    if compression == 7 and photo == 10:
        # The ITULAB JPEG carries Lab channels in the JPEG YCbCr layout.
        lab = imagecodecs.jpeg_decode(raw, tables=page.jpegtables,
                                      colorspace="YCbCr", outcolorspace="YCbCr")
        row = index * page.rowsperstrip
        return sample_points(lab, width, width, min(lab.shape[0], page.imagelength - row),
                             channels, 3)
    decoded, position, shape = page.decode(raw, index, jpegtables=page.jpegtables)
    valid_width = min(shape[2], page.imagewidth - position[3])
    valid_height = min(shape[1], page.imagelength - position[2])
    if valid_width <= 0 or valid_height <= 0 or shape[2] != width:
        return []

    probes = []
    for fraction in (1, 2, 3):
        x = valid_width * fraction // 4
        y = valid_height * fraction // 4
        for channel in range(channels):
            sample = x * channels + channel
            # The reference stores byte offsets in little-endian sample order.
            # Packed rows always use MSB-first bit order after libtiff decoding.
            row = decoded[0, y].reshape(-1)
            if bits % 8:
                # Compare complete bytes in the valid portion of the row.
                byte = min(sample * bits // 8, valid_width * channels * bits // 8 - 1)
                if byte < 0:
                    continue
                covered = range(byte * 8, byte * 8 + 8)
                value = 0
                for bit in covered:
                    value = value * 2 + ((int(row[bit // bits]) >> (bits - 1 - bit % bits)) & 1)
                probes.append((y * row_bytes + byte, value, 0))
                continue
            sample_bytes = bits // 8
            if decoded.dtype.kind == "f":
                value = numpy.asarray(row[sample], dtype=decoded.dtype.newbyteorder("<")).tobytes()
            else:
                value = int(row[sample]).to_bytes(sample_bytes, "little",
                                                  signed=decoded.dtype.kind == "i")
            # JPEG with more than 12 bits per sample can only be lossless.
            lossy = compression == 7 and bits <= 12
            probes.extend((y * row_bytes + sample * sample_bytes + i, byte,
                           3 if lossy else 0) for i, byte in enumerate(value))
    return probes


def ndpi_pixels(page, raw):
    # NDPI's main JPEG may need vendor-specific restart-marker handling.
    # A standalone JPEG in a small physical strip can be compared directly.
    width, height = page.imagewidth, page.imagelength
    if (int(page.compression) != 7 or page.samplesperpixel != 3
            or width * height * 3 > LIMIT):
        return []
    try:
        decoded = imagecodecs.jpeg_decode(raw, outcolorspace="RGB")
    except imagecodecs.JpegError:
        return []
    if decoded.shape != (height, width, 3):
        return []
    return sample_points(decoded, width, width, height, 3, 3)


def old_jpeg_pixels(tiff, page):
    # Some old-JPEG files have a complete JPEG interchange stream in addition
    # to the TIFF strile offsets. Sample Y on its native subsampling grid.
    if 513 not in page.tags or 514 not in page.tags or len(page.dataoffsets) != 1:
        return []
    offset, size = (page.tags[tag].value[0] for tag in (513, 514))
    width, height = page.imagewidth, page.imagelength
    if size > LIMIT or width * height * 3 > LIMIT or int(page.photometric) != 6:
        return []
    tiff.filehandle.seek(offset)
    data = tiff.filehandle.read(size)
    decoded = imagecodecs.jpeg_decode(data, outcolorspace="YCbCr")
    if decoded.shape != (height, width, 3):
        return []
    horizontal, vertical = page.tags.valueof(530, default=(2, 2))
    clumps_per_row = (width + horizontal - 1) // horizontal
    clump_bytes = horizontal * vertical + 2
    probes = []
    for fraction in (1, 2, 3):
        x, y = width * fraction // 4, height * fraction // 4
        clump = (y // vertical) * clumps_per_row + x // horizontal
        offset = clump * clump_bytes + (y % vertical) * horizontal + x % horizontal
        probes.append((offset, int(decoded[y, x, 0]), 3))
    return probes


def sample_format(page):
    # The obsolete DataType tag uses zero for unspecified samples.
    datatype = page.tags.valueof(32996)
    if datatype is None or 339 in page.tags:
        return int(page.sampleformat)
    if isinstance(datatype, tuple):
        datatype = datatype[0]
    return {0: 4, 1: 2, 2: 1, 3: 3}[datatype]


def records(source, stream, filename, pics):
    # Capture physical TIFF IFDs and strips. The NDPI backend otherwise
    # rewrites large JPEG strips as virtual tiles indexed by restart markers.
    with tifffile.TiffFile(stream, name=filename, is_ndpi=False) as tiff:
        yield ("file", source, tiff.filehandle.size, int(tiff.is_bigtiff),
               int(tiff.byteorder == ">"), len(tiff.pages))
        for page in tiff.pages:
            tiled = 322 in page.tags
            if page.is_ndpi:
                offsets = page.tags.valueof(273)
                sizes = page.tags.valueof(279)
                offsets = (offsets,) if isinstance(offsets, int) else offsets
                sizes = (sizes,) if isinstance(sizes, int) else sizes
            else:
                offsets, sizes = page.dataoffsets, page.databytecounts
            yield (
                "directory", page.index, page.offset, page.imagewidth,
                page.imagelength, page.bitspersample, page.samplesperpixel,
                sample_format(page), int(page.photometric), int(page.compression),
                int(page.planarconfig), int(page.subfiletype),
                page.tilewidth if tiled else 0,
                page.tilelength if tiled else page.tags.valueof(278, default=0xFFFFFFFF),
                len(offsets), len(page.subifds or ()),
            )
            for index in choose_striles(page, sizes, tiled, pics):
                offset, size = offsets[index], sizes[index]
                tiff.filehandle.seek(offset)
                raw = tiff.filehandle.read(size)
                if len(raw) != size:
                    raise ValueError(f"{source}, IFD {page.index}: truncated strile {index}")
                if page.is_ndpi:
                    expected = ndpi_pixels(page, raw)
                elif pics and int(page.compression) == 6:
                    expected = old_jpeg_pixels(tiff, page)
                else:
                    probes = pics_pixels if pics else pixels
                    expected = probes(page, index, raw)
                yield ("strile", index, offset, size, fnv_bytes(raw), len(expected),
                       *(value for pixel in expected for value in pixel))


def file_records(root, source, pics):
    archive, separator, member = source.partition("!")
    if separator:
        with zipfile.ZipFile(root / archive) as file, file.open(member) as compressed:
            # IFDs and tiles are read out of order. A temporary seekable copy
            # avoids reinflating the ZIP member after every backwards seek.
            with tempfile.TemporaryFile() as stream:
                shutil.copyfileobj(compressed, stream)
                stream.seek(0)
                yield from records(source, stream, member, pics)
    else:
        with (root / source).open("rb") as stream:
            yield from records(source, stream, source, pics)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path, help="corpus directory")
    parser.add_argument("sources", nargs="*",
                        help="corpus paths or archive.zip!member; defaults to the inventory")
    parser.add_argument("--inventory", type=Path,
                        help="inventory JSON (default: sibling libtiff-test-data repository)")
    parser.add_argument("--libtiff-pics", action="store_true",
                        help="include native sample probes and default to tracked TIFF files")
    args = parser.parse_args()
    sources = args.sources
    if not sources and args.libtiff_pics:
        files = subprocess.check_output(["git", "-C", str(args.root), "ls-files", "-z"])
        sources = [path for path in files.decode().split("\0")
                   if Path(path).suffix.lower() in (".tif", ".tiff")]
    if not sources:
        inventory = args.inventory or (
            args.root.parent / "libtiff-test-data" / "openslide" / "openslide-inventory.json"
        )
        sources = []
        for asset in json.loads(inventory.read_text())["assets"]:
            if asset["status"] == "tested":
                path = asset["path"]
                members = asset.get("tiff_members")
                if members:
                    sources.extend(f"{path}!{member}" for member in members)
                else:
                    sources.append(path)
    print(f"# v1, tifffile {tifffile.__version__}, imagecodecs {imagecodecs.__version__}")
    print(
        '# file: path, file_bytes, bigtiff, big_endian, main_ifds\n'
        '# directory: index, offset, width, height, bits, samples, sample_format, photometric,\n'
        '#            compression, planar, subfile_type, tile_width_or_zero, rows, striles, subifds\n'
        '# strile: index, offset, encoded_bytes, fnv1a64, sample_count, (decoded_byte_offset, value, tolerance)...'
    )
    for source in sorted(sources):
        for row in file_records(args.root, source, args.libtiff_pics):
            print(*row, sep="\t")


if __name__ == "__main__":
    main()

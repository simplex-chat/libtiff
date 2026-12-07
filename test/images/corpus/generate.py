"""Regenerate the small Classic TIFF reference images using only Python."""

from pathlib import Path
from struct import pack

HERE = Path(__file__).resolve().parent
SHORT = 3
LONG = 4
DATA_TYPES = {SHORT: "H", LONG: "I"}


def shorts(*values):
    return SHORT, values


def longs(*values):
    return LONG, values


def image(width, height, bits, payloads, *, samples=1, photo=1,
          compression=1, tile=None):
    tags = {
        256: longs(width), 257: longs(height),
        258: shorts(*([bits] * samples)), 259: shorts(compression),
        262: shorts(photo), 277: shorts(samples), 284: shorts(1),
    }
    if tile:
        tags.update({322: longs(tile), 323: longs(tile)})
    else:
        tags[278] = longs(height)
    return tags, payloads, tile is not None


def write_tiff(name, images, next_ifds, children=None, *, order="<"):
    """Write sample payloads and IFDs, then resolve their directory links."""
    marker = b"II" if order == "<" else b"MM"
    data = bytearray(marker + pack(order + "HI", 42, 0))

    def append(value):
        if len(data) % 2:
            data.append(0)
        offset = len(data)
        data.extend(value)
        return offset

    directories = []
    pointers = {}
    children = children or {}
    for index, (tags, payloads, tiled) in enumerate(images):
        offsets, sizes = (324, 325) if tiled else (273, 279)
        tags[offsets] = longs(*(append(p) for p in payloads))
        tags[sizes] = longs(*(len(p) for p in payloads))
        if index in children:
            tags[330] = longs(*([0] * len(children[index])))
        entries = bytearray()
        child_pointer = None
        for tag, (kind, values) in sorted(tags.items()):
            encoded = pack(order + DATA_TYPES[kind] * len(values), *values)
            entries.extend(pack(order + "HHI", tag, kind, len(values)))
            if len(encoded) > 4:
                location = append(encoded)
                entries.extend(pack(order + "I", location))
            else:
                location = None
                entries.extend(encoded.ljust(4, b"\x00"))
            if tag == 330:
                child_pointer = (location, len(entries) - 4)
        offset = append(pack(order + "H", len(tags)) + entries + b"\x00" * 4)
        directories.append(offset)
        if child_pointer:
            location, inline = child_pointer
            pointers[index] = location if location is not None else offset + 2 + inline

    for index, (tags, _, _) in enumerate(images):
        target = next_ifds.get(index)
        end = directories[index] + 2 + len(tags) * 12
        if target is not None:
            data[end:end + 4] = pack(order + "I", directories[target])
        if index in children:
            position = pointers[index]
            encoded = b"".join(pack(order + "I", directories[i]) for i in children[index])
            data[position:position + len(encoded)] = encoded
    data[4:8] = pack(order + "I", directories[0])
    (HERE / name).write_bytes(data)


def orientation():
    pages = []
    for value in range(1, 9):
        tags, payloads, tiled = image(
            3, 2, 8, [bytes(range(1, 19))], samples=3, photo=2
        )
        tags[274] = shorts(value)
        pages.append((tags, payloads, tiled))

    for extra in range(3):
        reds = [0, 64, 128] if extra == 1 else [128, 128, 128]
        pixels = bytes(v for red, alpha in zip(reds, [0, 128, 255])
                       for v in (red, 0, 0, alpha))
        tags, payloads, tiled = image(3, 1, 8, [pixels], samples=4, photo=2)
        tags[338] = shorts(extra)
        pages.append((tags, payloads, tiled))
    write_tiff("orientation-alpha.tif", pages, {i: i + 1 for i in range(10)})


def level(width, height, level_index, *, tiled):
    def value(x, y):
        return (x + 3 * y + 17 * level_index) & 255

    if tiled:
        pixels = [bytes(value(x, y) if x < width and y < height else 0
                        for y in range(top, top + 16)
                        for x in range(left, left + 16))
                  for top in range(0, height, 16)
                  for left in range(0, width, 16)]
    else:
        pixels = [bytes(value(x, y) for y in range(height) for x in range(width))]
    page = image(width, height, 8, pixels, tile=16 if tiled else None)
    if level_index:
        page[0][254] = longs(1)
    return page


def pyramid():
    mask = bytes(int("".join(str((x + y) % 2) for x in range(35)
                             ).ljust(40, "0")[i:i + 8], 2)
                 for y in range(21) for i in range(0, 40, 8))
    mask_page = image(35, 21, 1, [mask], photo=4)
    mask_page[0][254] = longs(4)
    write_tiff("pyramid-mask.tif",
               [level(35, 21, 0, tiled=True), level(7, 4, 3, tiled=False),
                mask_page, level(17, 10, 1, tiled=True),
                level(8, 5, 2, tiled=True)],
               {0: 1, 1: 2}, {0: [3, 4]})
    write_tiff("external-overview.tif", [level(35, 21, 0, tiled=False)], {})
    write_tiff("external-overview.tif.ovr",
               [level(17, 10, 1, tiled=False), level(8, 5, 2, tiled=False)], {0: 1})


def pack_bits(bits, fill_order):
    return bytes(int(chunk if fill_order == 1 else chunk[::-1], 2)
                 for chunk in (bits[i:i + 8].ljust(8, "0")
                               for i in range(0, len(bits), 8)))


def fax():
    row = "0001100001000"
    # TIFF 6 Modified Huffman run lengths: W3, B2, W4, B1, W3.
    mh = "1000" "11" "1011" "010" "1000"
    pages = []
    for compression, bit_string in [(1, row), (2, mh)]:
        for fill_order in (1, 2):
            tags, payloads, tiled = image(
                13, 3, 1, [pack_bits(bit_string, fill_order) * 3],
                compression=compression, photo=0)
            tags[266] = shorts(fill_order)
            pages.append((tags, payloads, tiled))
    write_tiff("packed-fax.tif", pages, {i: i + 1 for i in range(3)})


def complex_samples():
    integer = image(1, 1, 32, [pack(">hh", 0x1234, -0x1234)])
    integer[0][339] = shorts(5)  # SAMPLEFORMAT_COMPLEXINT
    floating = image(1, 1, 64, [pack(">ff", 1.25, -13.5)])
    floating[0][339] = shorts(6)  # SAMPLEFORMAT_COMPLEXIEEEFP
    write_tiff("complex-big-endian.tif", [integer, floating], {0: 1}, order=">")


if __name__ == "__main__":
    complex_samples()
    orientation()
    pyramid()
    fax()

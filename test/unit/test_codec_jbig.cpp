/*
 * Copyright (c) 2026, libtiff contributors
 *
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that (i) the above copyright notices and this permission notice appear in
 * all copies of the software and related documentation, and (ii) the names of
 * Sam Leffler and Silicon Graphics may not be used in any advertising or
 * publicity relating to the software without the specific, prior written
 * permission of Sam Leffler and Silicon Graphics.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY
 * WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 *
 * IN NO EVENT SHALL SAM LEFFLER OR SILICON GRAPHICS BE LIABLE FOR
 * ANY SPECIAL, INCIDENTAL, INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND,
 * OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
 * WHETHER OR NOT ADVISED OF THE POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF
 * LIABILITY, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
 * OF THIS SOFTWARE.
 */

/* Behavioural tests for the JBIG codec (tif_jbig.c). */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "raw_tiff.h"
#include "tiff_test_support.h"
#include "tiffio.h"

extern "C"
{
#include "jbig.h"
}

using tifftest::ErrorCapture;
using tifftest::isDiag;
using tifftest::MemoryTiff;
using tifftest::RawTiff;

namespace
{

// Every test skips when the codec is not compiled in.
class Jbig : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        if (!TIFFIsCODECConfigured(COMPRESSION_JBIG))
        {
            GTEST_SKIP() << "JBIG codec not configured";
        }
    }
};

constexpr uint32_t kJbigWidth = 32;
constexpr uint32_t kJbigHeight = 32;

/* Write a one-strip bilevel JBIG image holding `data`. */
void writeJbigFile(MemoryTiff &mem, const unsigned char *data, size_t size)
{
    ErrorCapture cap;
    TIFF *tif = mem.open("w", cap.options());
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kJbigWidth), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kJbigHeight), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISWHITE),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_JBIG), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, kJbigHeight), 1);
    ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0, const_cast<unsigned char *>(data),
                                    (tmsize_t)size),
              (tmsize_t)size);
    TIFFClose(tif);
}

/* Read strip 0 back; returns the byte count or -1. */
tmsize_t readJbigStrip(MemoryTiff &mem, unsigned char *buffer, tmsize_t size)
{
    ErrorCapture cap;
    TIFF *tif = mem.open("r", cap.options());
    EXPECT_NE(tif, nullptr);
    if (tif == nullptr)
    {
        return -1;
    }
    const tmsize_t n = TIFFReadEncodedStrip(tif, 0, buffer, size);
    TIFFClose(tif);
    return n;
}

} // namespace

TEST_F(Jbig, BilevelStripRoundTrips)
{
    unsigned char data[kJbigWidth * kJbigHeight / 8];
    for (size_t i = 0; i < sizeof(data); i++)
    {
        data[i] = (unsigned char)(i * 29u + (i >> 4));
    }
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeJbigFile(mem, data, sizeof(data)));
    unsigned char out[sizeof(data)];
    memset(out, 0x5A, sizeof(out));
    ASSERT_EQ(readJbigStrip(mem, out, (tmsize_t)sizeof(out)),
              (tmsize_t)sizeof(out));
    EXPECT_EQ(memcmp(out, data, sizeof(data)), 0)
        << "the decoded strip differs from the encoded data";
}

/* ===================================================================== */
/* ported from test/test_jbig_decoded_size.c                             */
/*                                                                       */
/* jbg_dec_getsize() reports the decoded plane size as unsigned long     */
/* while the destination buffer size is tmsize_t.  A decoded size above  */
/* TIFF_TMSIZE_T_MAX must be rejected before any copy or tail-zeroing is */
/* performed: narrowing it to tmsize_t first would turn it negative,     */
/* bypass the bounds compare and drive an out-of-bounds write into the   */
/* decode buffer.                                                        */
/*                                                                       */
/* The oversize decoded size is injected by interposing                  */
/* jbg_dec_getsize() with a weak definition; the real JBIG               */
/* encode/decode path through TIFFReadEncodedStrip() is exercised with   */
/* only the reported decoded size altered.  Where the platform or        */
/* linkage resolves jbg_dec_getsize() to the real jbig-kit definition    */
/* instead (macOS two-level namespace, PE/DLL, stock static archives),   */
/* the gate cannot be exercised and the test skips after checking the    */
/* control path.                                                         */
/* ===================================================================== */

/* A compiler without weak symbols (MSVC) cannot define the interposer at
 * all: a strong definition collides with the jbig library's at link time
 * now that the suite links the static internals archive. */
#if defined(__GNUC__) || defined(__clang__)

extern "C" unsigned long jbg_dec_getsize(const struct jbg_dec_state *s);

namespace
{
volatile int g_interposedCalls = 0;
volatile int g_injectOversize = 0;
} // namespace

/* Unless injecting, report the real size of a fully decoded single-layer
 * plane, so that tests of other image sizes work where this definition
 * takes effect (for example with a shared jbig-kit on ELF). */
extern "C" __attribute__((weak)) unsigned long
jbg_dec_getsize(const struct jbg_dec_state *s)
{
    g_interposedCalls = g_interposedCalls + 1;
    if (g_injectOversize)
    {
        return (unsigned long)-1; /* larger than TIFF_TMSIZE_T_MAX */
    }
    return ((jbg_dec_getwidth(s) + 7) / 8) * jbg_dec_getheight(s);
}

#endif /* weak symbols */

TEST_F(Jbig, OversizeDecodedSizeIsRejected)
{
#if !defined(__GNUC__) && !defined(__clang__)
    GTEST_SKIP() << "no weak-symbol interposition with this compiler; "
                    "size gate not exercised";
#else
    unsigned char data[kJbigWidth * kJbigHeight / 8];
    memset(data, 0xa5, sizeof(data));
    MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeJbigFile(mem, data, sizeof(data)));

    /* Control: the true decoded size must decode normally. */
    unsigned char buffer[sizeof(data)];
    g_injectOversize = 0;
    ASSERT_GT(readJbigStrip(mem, buffer, (tmsize_t)sizeof(buffer)), 0)
        << "control decode failed";

    /* The weak jbg_dec_getsize() override takes effect only where libtiff
     * resolves the symbol to this image's definition (for example ELF
     * shared builds). */
    if (g_interposedCalls == 0)
    {
        GTEST_SKIP() << "jbg_dec_getsize() interposition unavailable with "
                        "this linkage; size gate not exercised";
    }

    /* Trigger: an oversize decoded size must be rejected without any
     * out-of-bounds access; an unpatched decoder accepts it and writes
     * past the destination buffer. */
    g_injectOversize = 1;
    const tmsize_t trigger =
        readJbigStrip(mem, buffer, (tmsize_t)sizeof(buffer));
    g_injectOversize = 0;
    EXPECT_LT(trigger, 0) << "oversize decoded size accepted";
#endif /* weak symbols */
}

/* ===================================================================== */
/* TIFF-FX: Compression=9 (T.85) and Compression=10 (T.43), and the bit  */
/* order of JBIG data (issue #894).                                      */
/*                                                                       */
/* The compressed data is produced with jbig-kit's own encoder and       */
/* wrapped in hand-built files, so the decoder is checked against        */
/* canonical streams rather than against libtiff's encoder.              */
/* ===================================================================== */

namespace
{

/* One bit plane: ceil(width / 8) bytes per row, leftmost pixel in the
 * most significant bit, as jbig-kit expects. */
using Plane = std::vector<unsigned char>;

void appendBytes(unsigned char *start, size_t len, void *file)
{
    auto *out = static_cast<std::vector<uint8_t> *>(file);
    out->insert(out->end(), start, start + len);
}

/* Encode `planes` as one sequential, single-layer BIE with interleaved
 * planes and stripes (the T.85 and T.43 profile of T.82). */
std::vector<uint8_t> encodeBie(uint32_t width, uint32_t height,
                               std::vector<Plane> planes)
{
    std::vector<unsigned char *> pointers;
    pointers.reserve(planes.size());
    for (Plane &p : planes)
    {
        pointers.push_back(p.data());
    }
    std::vector<uint8_t> bie;
    struct jbg_enc_state enc;
    jbg_enc_init(&enc, width, height, (int)planes.size(), pointers.data(),
                 appendBytes, &bie);
    jbg_enc_layers(&enc, 0);
    jbg_enc_options(&enc, JBG_ILEAVE | JBG_SMID, JBG_TPBON, 128, 8, 0);
    jbg_enc_out(&enc);
    jbg_enc_free(&enc);
    return bie;
}

/* A test pattern of `count` values below 2^bits for each pixel. */
uint32_t patternValue(uint32_t x, uint32_t y, uint32_t c, uint32_t bits)
{
    return (x * 7u + y * 13u + c * 101u + ((x ^ y) & 5u)) & ((1u << bits) - 1u);
}

/* Split per-pixel component values into bit planes, most significant bit
 * of the first component first; Gray-code each component if asked. */
std::vector<Plane> splitPlanes(uint32_t width, uint32_t height,
                               uint32_t samples, uint32_t bits, bool gray)
{
    const size_t rowbytes = (width + 7) / 8;
    std::vector<Plane> planes(static_cast<size_t>(samples) * bits,
                              Plane(rowbytes * height, 0));
    for (uint32_t y = 0; y < height; y++)
    {
        for (uint32_t x = 0; x < width; x++)
        {
            for (uint32_t c = 0; c < samples; c++)
            {
                uint32_t v = patternValue(x, y, c, bits);
                if (gray)
                {
                    v ^= v >> 1;
                }
                for (uint32_t b = 0; b < bits; b++)
                {
                    if ((v >> (bits - 1 - b)) & 1)
                    {
                        planes[c * bits + b][y * rowbytes + x / 8] |=
                            (unsigned char)(0x80 >> (x % 8));
                    }
                }
            }
        }
    }
    return planes;
}

/* The pattern as TIFF pixel-interleaved samples of `bits` bits, rows
 * padded to whole bytes. */
std::vector<uint8_t> packedPattern(uint32_t width, uint32_t height,
                                   uint32_t samples, uint32_t bits)
{
    const size_t rowbytes = ((size_t)width * samples * bits + 7) / 8;
    std::vector<uint8_t> out(rowbytes * height, 0);
    for (uint32_t y = 0; y < height; y++)
    {
        uint64_t bit = 0;
        for (uint32_t x = 0; x < width; x++)
        {
            for (uint32_t c = 0; c < samples; c++)
            {
                const uint32_t v = patternValue(x, y, c, bits);
                for (uint32_t b = bits; b-- > 0; bit++)
                {
                    if ((v >> b) & 1)
                    {
                        out[y * rowbytes + bit / 8] |=
                            (uint8_t)(0x80 >> (bit % 8));
                    }
                }
            }
        }
    }
    return out;
}

/* A BCIE entry: marker, length counting itself, "G3FAX" and number. */
void appendEntry(std::vector<uint8_t> &out, uint8_t number,
                 const std::vector<uint8_t> &data, bool longLength = false)
{
    const size_t lengthSize = longLength ? 4 : 2;
    const size_t length = lengthSize + 6 + data.size();
    out.push_back(0xFF);
    out.push_back(longLength ? 0xE3 : 0xE1);
    for (size_t i = lengthSize; i-- > 0;)
    {
        out.push_back((uint8_t)(length >> (8 * i)));
    }
    for (char ch : {'G', '3', 'F', 'A', 'X'})
    {
        out.push_back((uint8_t)ch);
    }
    out.push_back(number);
    out.insert(out.end(), data.begin(), data.end());
}

/* A T.43 BCIE: BCIH with G3FAX0, a gamut entry and (for palettes) a
 * long-length colour table entry, which the decoder skips; the ECIH; the
 * BIE; and the end marker. */
std::vector<uint8_t> makeBcie(uint8_t imageType,
                              const std::vector<uint8_t> &bitCounts,
                              const std::vector<uint8_t> &bie)
{
    std::vector<uint8_t> out = {0xFF, 0xA8};
    /* Built at its final size, with the four bit counts last: GCC 15 at -O3
     * reports a false -Wstringop-overflow in libstdc++ when a copy of
     * bitCounts is resized and appended instead. */
    std::vector<uint8_t> g3fax0 = {0x07,      0xCD, 0x00, 0xC8, 0x00,
                                   imageType, 0,    0,    0,    0};
    std::copy_n(bitCounts.begin(), std::min<size_t>(bitCounts.size(), 4),
                g3fax0.begin() + 6);
    appendEntry(out, 0, g3fax0);
    appendEntry(out, 1, {0, 0, 0, 0x64, 0, 0x80, 0, 1, 0, 0x60, 0, 1});
    if (imageType == 16)
    {
        std::vector<uint8_t> table = {0, 0, 0, 0, 1, 0};
        table.resize(table.size() + 256 * 3, 0x80);
        appendEntry(out, 3, table, true);
    }
    appendEntry(out, 255, {});
    out.insert(out.end(), bie.begin(), bie.end());
    out.push_back(0xFF);
    out.push_back(0xA9);
    return out;
}

RawTiff::Entry shorts(uint16_t tag, const std::vector<uint16_t> &values)
{
    std::vector<uint8_t> bytes;
    for (uint16_t v : values)
    {
        bytes.push_back((uint8_t)(v & 0xff));
        bytes.push_back((uint8_t)(v >> 8));
    }
    return RawTiff::entryRaw(tag, 3 /* SHORT */, values.size(),
                             std::move(bytes));
}

struct ImageDesc
{
    uint16_t compression;
    uint32_t width;
    uint32_t height;
    uint16_t samples;
    uint16_t bits;
    uint16_t photometric;
    uint16_t fillOrder; /* 0: no FillOrder entry */
    uint32_t rowsPerStrip;
};

/* A little-endian file whose strips hold the given compressed data. */
void buildFile(MemoryTiff &mem, const ImageDesc &d,
               const std::vector<std::vector<uint8_t>> &strips)
{
    RawTiff raw(RawTiff::ByteOrder::little, RawTiff::Variant::classic);
    std::vector<uint8_t> offsets;
    std::vector<uint8_t> counts;
    for (const auto &strip : strips)
    {
        const uint32_t off = (uint32_t)raw.addData(strip.data(), strip.size());
        const uint32_t cnt = (uint32_t)strip.size();
        for (int i = 0; i < 4; i++)
        {
            offsets.push_back((uint8_t)(off >> (8 * i)));
            counts.push_back((uint8_t)(cnt >> (8 * i)));
        }
    }
    std::vector<RawTiff::Entry> entries = {
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {d.width}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {d.height}),
        shorts(TIFFTAG_BITSPERSAMPLE, std::vector<uint16_t>(d.samples, d.bits)),
        raw.entryShort(TIFFTAG_COMPRESSION, {d.compression}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {d.photometric}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {d.samples}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {d.rowsPerStrip}),
        RawTiff::entryRaw(TIFFTAG_STRIPOFFSETS, 4 /* LONG */, strips.size(),
                          std::move(offsets)),
        RawTiff::entryRaw(TIFFTAG_STRIPBYTECOUNTS, 4 /* LONG */, strips.size(),
                          std::move(counts)),
    };
    if (d.fillOrder != 0)
    {
        entries.push_back(raw.entryShort(TIFFTAG_FILLORDER, {d.fillOrder}));
    }
    raw.addIfd(std::move(entries));
    mem.data() = raw.bytes();
}

std::vector<uint8_t> reversed(std::vector<uint8_t> v)
{
    TIFFReverseBits(v.data(), (tmsize_t)v.size());
    return v;
}

/* Decode every strip, expecting no diagnostics. */
std::vector<uint8_t> decodeAll(MemoryTiff &mem)
{
    ErrorCapture cap;
    TIFF *tif = mem.open("r", cap.options());
    EXPECT_NE(tif, nullptr);
    if (tif == nullptr)
    {
        return {};
    }
    std::vector<uint8_t> out;
    std::vector<uint8_t> buf((size_t)TIFFStripSize(tif));
    for (uint32_t s = 0; s < TIFFNumberOfStrips(tif); s++)
    {
        const tmsize_t n =
            TIFFReadEncodedStrip(tif, s, buf.data(), (tmsize_t)buf.size());
        EXPECT_GT(n, 0) << "strip " << s;
        if (n <= 0)
        {
            break;
        }
        out.insert(out.end(), buf.begin(), buf.begin() + n);
    }
    for (const auto &e : cap.errors())
    {
        ADD_FAILURE() << "unexpected error: " << e;
    }
    for (const auto &w : cap.warnings())
    {
        ADD_FAILURE() << "unexpected warning: " << w;
    }
    TIFFClose(tif);
    return out;
}

/* Decode strip 0 expecting failure; return the first error. */
std::string decodeError(MemoryTiff &mem)
{
    ErrorCapture cap;
    TIFF *tif = mem.open("r", cap.options());
    EXPECT_NE(tif, nullptr);
    if (tif == nullptr)
    {
        return {};
    }
    std::vector<uint8_t> buf((size_t)TIFFStripSize(tif));
    EXPECT_EQ(TIFFReadEncodedStrip(tif, 0, buf.data(), (tmsize_t)buf.size()),
              -1);
    TIFFClose(tif);
    return cap.errors().empty() ? std::string() : cap.errors()[0];
}

constexpr uint32_t kW = 40; /* not a multiple of 8 */
constexpr uint32_t kH = 24;

class TiffFx : public Jbig
{
};

/* Bilevel T.85 data and its expected decoding. */
struct Bilevel
{
    std::vector<uint8_t> bie;
    std::vector<uint8_t> pixels;
};

Bilevel bilevel(uint32_t height = kH)
{
    return {encodeBie(kW, height, splitPlanes(kW, height, 1, 1, false)),
            packedPattern(kW, height, 1, 1)};
}

} // namespace

TEST_F(TiffFx, CodecsAreConfiguredWithJbig)
{
    EXPECT_TRUE(TIFFIsCODECConfigured(COMPRESSION_T85));
    EXPECT_TRUE(TIFFIsCODECConfigured(COMPRESSION_T43));
}

TEST_F(TiffFx, T85CanonicalBieWithFillOrder1Decodes)
{
    /* Profile J as in the TIFF-FX image j01x_02x.tif. */
    const Bilevel b = bilevel();
    ASSERT_EQ(b.bie[2], 0x01); /* P = 1 */
    MemoryTiff mem;
    buildFile(mem,
              {COMPRESSION_T85, kW, kH, 1, 1, PHOTOMETRIC_MINISWHITE, 0, kH},
              {b.bie});
    EXPECT_EQ(decodeAll(mem), b.pixels);
}

TEST_F(TiffFx, T85BitReversedBieWithFillOrder2Decodes)
{
    /* As in the mask layers of m11x_02x.tif. */
    const Bilevel b = bilevel();
    MemoryTiff mem;
    buildFile(mem,
              {COMPRESSION_T85, kW, kH, 1, 1, PHOTOMETRIC_MINISWHITE,
               FILLORDER_LSB2MSB, kH},
              {reversed(b.bie)});
    EXPECT_EQ(decodeAll(mem), b.pixels);
}

TEST_F(TiffFx, T85StripsAreIndependentBies)
{
    const Bilevel top = bilevel(16);
    const Bilevel all = bilevel(kH);
    /* The second strip is the last 8 rows of the pattern. */
    std::vector<Plane> rest(
        1, Plane(all.pixels.begin() + 16 * static_cast<ptrdiff_t>(kW / 8),
                 all.pixels.end()));
    const std::vector<uint8_t> bottom = encodeBie(kW, kH - 16, std::move(rest));
    MemoryTiff mem;
    buildFile(mem,
              {COMPRESSION_T85, kW, kH, 1, 1, PHOTOMETRIC_MINISWHITE, 0, 16},
              {top.bie, bottom});
    EXPECT_EQ(decodeAll(mem), all.pixels);
}

TEST_F(TiffFx, T85ImageLargerThanTheStripIsRejectedBeforeDecoding)
{
    /* A 24-row BIE in a 16-row strip: the BIH size is checked before
     * jbig-kit allocates the image. */
    const Bilevel b = bilevel(kH);
    MemoryTiff mem;
    buildFile(mem,
              {COMPRESSION_T85, kW, 16, 1, 1, PHOTOMETRIC_MINISWHITE, 0, 16},
              {b.bie});
    EXPECT_TRUE(isDiag(decodeError(mem), "JBIG", {"does not fit"}));
}

TEST_F(TiffFx, T85MultiPlaneBieIsRejectedBeforeDecoding)
{
    /* jbig-kit would allocate every plane, but T.85 has one and only
     * plane 0 would be returned. */
    const std::vector<uint8_t> bie =
        encodeBie(kW, kH, splitPlanes(kW, kH, 1, 2, false));
    ASSERT_EQ(bie[2], 2); /* P */
    MemoryTiff mem;
    buildFile(mem,
              {COMPRESSION_T85, kW, kH, 1, 1, PHOTOMETRIC_MINISWHITE, 0, kH},
              {bie});
    EXPECT_TRUE(isDiag(decodeError(mem), "JBIG", {"2 bit planes"}));
}

TEST_F(TiffFx, T85EncodingIsRejected)
{
    MemoryTiff mem;
    ErrorCapture cap;
    TIFF *tif = mem.open("w", cap.options());
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kW), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kH), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 1), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_T85), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, kH), 1);
    std::vector<uint8_t> pixels = packedPattern(kW, kH, 1, 1);
    EXPECT_EQ(
        TIFFWriteEncodedStrip(tif, 0, pixels.data(), (tmsize_t)pixels.size()),
        -1);
    ASSERT_FALSE(cap.errors().empty());
    EXPECT_TRUE(isDiag(cap.errors()[0], "JBIG", {"T.85", "not supported"}));
    TIFFClose(tif);
}

TEST_F(TiffFx, JbigConformantBieWithFillOrder1Decodes)
{
    /* Issue #894: a canonical BIE under FillOrder=1 used to be
     * bit-reversed before decoding and failed. */
    const Bilevel b = bilevel();
    MemoryTiff mem;
    buildFile(mem,
              {COMPRESSION_JBIG, kW, kH, 1, 1, PHOTOMETRIC_MINISWHITE, 0, kH},
              {b.bie});
    EXPECT_EQ(decodeAll(mem), b.pixels);
}

TEST_F(TiffFx, JbigLegacyLibtiffFilesStillDecode)
{
    /* libtiff's encoder writes the BIE bit-reversed under FillOrder=1 and
     * in normal order under FillOrder=2; both keep decoding. */
    const std::vector<uint8_t> pixels = packedPattern(32, 32, 1, 1);
    for (const uint16_t fillOrder :
         {(uint16_t)FILLORDER_MSB2LSB, (uint16_t)FILLORDER_LSB2MSB})
    {
        MemoryTiff mem;
        {
            TIFF *tif = mem.open("w");
            ASSERT_NE(tif, nullptr);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 32), 1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 32), 1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 1), 1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_JBIG),
                      1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_FILLORDER, fillOrder), 1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 32), 1);
            std::vector<uint8_t> in = pixels;
            ASSERT_EQ(
                TIFFWriteEncodedStrip(tif, 0, in.data(), (tmsize_t)in.size()),
                (tmsize_t)in.size());
            TIFFClose(tif);
        }
        EXPECT_EQ(decodeAll(mem), pixels) << "FillOrder " << fillOrder;
    }
}

namespace
{

struct T43Case
{
    const char *name;
    uint8_t imageType;
    std::vector<uint8_t> bitCounts;
    uint16_t samples;
    uint16_t bits;
    uint16_t photometric;
    bool gray;
};

class T43Decode : public TiffFx, public ::testing::WithParamInterface<T43Case>
{
};

std::vector<uint8_t> t43Strip(const T43Case &c, uint32_t height = kH)
{
    const std::vector<uint8_t> bie = encodeBie(
        kW, height, splitPlanes(kW, height, c.samples, c.bits, c.gray));
    return makeBcie(c.imageType, c.bitCounts, bie);
}

} // namespace

TEST_P(T43Decode, PlanesBecomeSamples)
{
    const T43Case &c = GetParam();
    MemoryTiff mem;
    buildFile(
        mem, {COMPRESSION_T43, kW, kH, c.samples, c.bits, c.photometric, 0, kH},
        {t43Strip(c)});
    EXPECT_EQ(decodeAll(mem), packedPattern(kW, kH, c.samples, c.bits));
}

INSTANTIATE_TEST_SUITE_P(
    ImageTypes, T43Decode,
    ::testing::Values(
        T43Case{"Rgb", 0, {3}, 3, 1, PHOTOMETRIC_RGB, false},
        T43Case{"Cmy", 1, {3}, 3, 1, PHOTOMETRIC_SEPARATED, false},
        T43Case{"Cmyk", 2, {4}, 4, 1, PHOTOMETRIC_SEPARATED, false},
        T43Case{"Palette8", 16, {8}, 1, 8, PHOTOMETRIC_ITULAB, false},
        T43Case{"Grey4", 32, {4}, 1, 4, PHOTOMETRIC_ITULAB, true},
        T43Case{"Grey12", 32, {12}, 1, 12, PHOTOMETRIC_ITULAB, true},
        T43Case{"Lab8", 48, {8, 8, 8}, 3, 8, PHOTOMETRIC_ITULAB, true}),
    [](const ::testing::TestParamInfo<T43Case> &info)
    { return std::string(info.param.name); });

TEST_F(TiffFx, T43BitReversedBcieWithFillOrder2Decodes)
{
    const T43Case c{"Lab8", 48, {8, 8, 8}, 3, 8, PHOTOMETRIC_ITULAB, true};
    MemoryTiff mem;
    buildFile(mem,
              {COMPRESSION_T43, kW, kH, 3, 8, PHOTOMETRIC_ITULAB,
               FILLORDER_LSB2MSB, kH},
              {reversed(t43Strip(c))});
    EXPECT_EQ(decodeAll(mem), packedPattern(kW, kH, 3, 8));
}

TEST_F(TiffFx, T43LayoutMustMatchTheDirectory)
{
    /* A CMY stream in a directory that declares four samples. */
    const T43Case c{"Cmy", 1, {3}, 3, 1, PHOTOMETRIC_SEPARATED, false};
    MemoryTiff mem;
    buildFile(mem,
              {COMPRESSION_T43, kW, kH, 4, 1, PHOTOMETRIC_SEPARATED, 0, kH},
              {t43Strip(c)});
    EXPECT_TRUE(isDiag(decodeError(mem), "T.43", {"does not match"}));
}

TEST_F(TiffFx, T43MoreThan12BitsAreRejected)
{
    /* RFC 3949 allows at most 12 bits per sample in Profile L. */
    const T43Case c{"Grey16", 32, {16}, 1, 16, PHOTOMETRIC_ITULAB, true};
    MemoryTiff mem;
    buildFile(mem, {COMPRESSION_T43, kW, kH, 1, 16, PHOTOMETRIC_ITULAB, 0, kH},
              {t43Strip(c)});
    EXPECT_TRUE(isDiag(decodeError(mem), "T.43", {"16 bits per component"}));
}

TEST_F(TiffFx, T43UnequalComponentBitsAreRejected)
{
    const T43Case c{"Lab", 48, {8, 4, 4}, 3, 8, PHOTOMETRIC_ITULAB, true};
    MemoryTiff mem;
    buildFile(mem, {COMPRESSION_T43, kW, kH, 3, 8, PHOTOMETRIC_ITULAB, 0, kH},
              {t43Strip(c)});
    EXPECT_TRUE(
        isDiag(decodeError(mem), "T.43", {"different numbers of bits"}));
}

TEST_F(TiffFx, T43MalformedHeadersAreRejected)
{
    const T43Case c{"Grey4", 32, {4}, 1, 4, PHOTOMETRIC_ITULAB, true};
    const std::vector<uint8_t> good = t43Strip(c);
    struct Mutation
    {
        const char *what;
        std::vector<uint8_t> strip;
        const char *phrase;
    };
    std::vector<uint8_t> noMarker = good;
    noMarker[1] = 0xA9;
    std::vector<uint8_t> badEntry = good;
    badEntry[3] = 0xE2;
    std::vector<uint8_t> longLength = good;
    longLength[4] = 0xFF; /* G3FAX0 length runs past the strip */
    std::vector<uint8_t> badId = good;
    badId[6] = 'X';
    /* FF A8, FF E1, length(2), "G3FAX" 0, version(2), resolution(2),
     * coding method, image type, bit counts(4) */
    std::vector<uint8_t> badCoding = good;
    badCoding[16] = 1;
    std::vector<uint8_t> badType = good;
    badType[17] = 99;
    std::vector<uint8_t> truncated(good.begin(), good.begin() + 20);
    const std::vector<Mutation> mutations = {
        {"no BCIH marker", std::move(noMarker), "Missing BCIH marker"},
        {"bad entry marker", std::move(badEntry), "Malformed BCIH entry"},
        {"entry past the end", std::move(longLength), "Truncated BCIH entry"},
        {"bad identifier", std::move(badId), "Unknown BCIH entry identifier"},
        {"coding method", std::move(badCoding), "Unsupported coding method"},
        {"image type", std::move(badType), "Unsupported image type"},
        {"truncated header", std::move(truncated), "Truncated BCIH entry"},
    };
    for (const Mutation &m : mutations)
    {
        MemoryTiff mem;
        buildFile(mem,
                  {COMPRESSION_T43, kW, kH, 1, 4, PHOTOMETRIC_ITULAB, 0, kH},
                  {m.strip});
        EXPECT_TRUE(isDiag(decodeError(mem), "T.43", {m.phrase})) << m.what;
    }
}

TEST_F(TiffFx, T43ImageMustFitTheStrip)
{
    /* A 40-row image in a 24-row strip. */
    const T43Case c{"Grey4", 32, {4}, 1, 4, PHOTOMETRIC_ITULAB, true};
    MemoryTiff mem;
    buildFile(mem, {COMPRESSION_T43, kW, kH, 1, 4, PHOTOMETRIC_ITULAB, 0, kH},
              {t43Strip(c, 40)});
    EXPECT_TRUE(isDiag(decodeError(mem), "T.43", {"does not fit"}));
}

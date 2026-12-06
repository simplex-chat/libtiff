/*
 * Black-box tests for tag get and set (tif_dir.c, tif_aux.c): TIFFGetField,
 * TIFFVGetField, TIFFGetFieldDefaulted, TIFFVGetFieldDefaulted,
 * TIFFSetField, TIFFVSetField and TIFFUnsetField.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * All I/O goes through the in-memory MemoryTiff fixture, and every handle is
 * opened with an ErrorCapture so that no diagnostic reaches stderr.
 *
 * Values are passed to the variadic setters with the types documented in
 * doc/functions/TIFFSetField.rst, written as typed literals or casts.  Tags
 * documented as taking a float are passed a double: a float argument is
 * promoted to double by the variadic call anyway, and the library reads it
 * back with va_arg(ap, double).
 *
 * Not tested, because neither tiffio.h nor the manual pages document the
 * behaviour: TIFFUnsetField() on an unknown tag, TIFFUnsetField() after
 * writing has started, and setting non-pseudo tags on a read-only handle.
 */

#include <climits>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <ostream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_test_support.h"
#include "tiffio.h"

namespace
{

using tifftest::ErrorCapture;
using tifftest::MemoryTiff;

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

/* va_list wrappers, so that the V* entry points are called as documented. */
int vSetField(TIFF *tif, uint32_t tag, ...)
{
    va_list ap;
    va_start(ap, tag);
    int ret = TIFFVSetField(tif, tag, ap);
    va_end(ap);
    return ret;
}

int vGetField(TIFF *tif, uint32_t tag, ...)
{
    va_list ap;
    va_start(ap, tag);
    int ret = TIFFVGetField(tif, tag, ap);
    va_end(ap);
    return ret;
}

int vGetFieldDefaulted(TIFF *tif, uint32_t tag, ...)
{
    va_list ap;
    va_start(ap, tag);
    int ret = TIFFVGetFieldDefaulted(tif, tag, ap);
    va_end(ap);
    return ret;
}

/*
 * A tag id that libtiff does not know.  It lies in the reusable range
 * (65000-65535) but is not among libtiff's pseudo-tags (65536 and above) or
 * its registered private tags; the tests assert that with TIFFFindField().
 */
constexpr uint32_t kUnknownTag = 65111;

/* Sentinels used to show that a getter left its output untouched. */
constexpr uint16_t kPoison16 = 0xBEEF;
constexpr uint32_t kPoison32 = 0xDEADBEEF;
constexpr float kPoisonFloat = -12345.0f;
constexpr double kPoisonDouble = -98765.0;
const char *const kPoisonString = "poison";

/* Image layout for the directory under test. */
struct Layout
{
    uint32_t width;
    uint32_t length;
    uint16_t bitsPerSample;
    uint16_t samplesPerPixel;
    uint16_t photometric;
    uint16_t sampleFormat;
};

constexpr Layout kGrey8 = {
    4, 2, 8, 1, PHOTOMETRIC_MINISBLACK, SAMPLEFORMAT_UINT};

/* Set the layout tags for an image in the current directory. */
void setImage(TIFF *tif, const Layout &l)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, l.width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, l.length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, l.bitsPerSample), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, l.samplesPerPixel), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, l.photometric), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, l.sampleFormat), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG,
                           static_cast<uint16_t>(PLANARCONFIG_CONTIG)),
              1);
}

/* Write the whole image as strip 0, filled with zeros. */
void writeStrip(TIFF *tif, const Layout &l)
{
    const size_t rowBytes =
        (static_cast<size_t>(l.width) * l.samplesPerPixel * l.bitsPerSample +
         7) /
        8;
    std::vector<uint8_t> buf(rowBytes * l.length, 0);
    ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0, buf.data(),
                                    static_cast<tmsize_t>(buf.size())),
              static_cast<tmsize_t>(buf.size()));
}

/*
 * Round-trip fixture, parameterised over the write mode: classic and
 * BigTIFF, little- and big-endian.
 */
struct Variant
{
    const char *name;
    const char *mode;
    bool bigTiff;
    bool bigEndian;
};

const Variant kVariants[] = {
    {"ClassicLE", "wl", false, false},
    {"ClassicBE", "wb", false, true},
    {"BigTiffLE", "w8l", true, false},
    {"BigTiffBE", "w8b", true, true},
};

/* Name the variant in failure messages rather than dumping its bytes. */
void PrintTo(const Variant &v, std::ostream *os) { *os << v.name; }

class GetSetRoundTrip : public ::testing::TestWithParam<Variant>
{
  protected:
    using Step = std::function<void(TIFF *)>;

    /*
     * Write an image with the given layout, applying `set` after the
     * layout tags and checking with `check` on the write handle before the
     * strip is written; then reopen for reading and run `check` again.
     * Each test calls it as its last statement, so a fatal failure inside
     * it ends the test without an ASSERT_NO_FATAL_FAILURE wrapper (which
     * the lambda arguments' top-level commas would break).
     */
    void roundTrip(const Layout &l, const Step &set, const Step &check)
    {
        {
            TiffPtr tif = adopt(mem_.open(GetParam().mode, cap_.options()));
            ASSERT_NE(tif, nullptr);
            ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), l));
            ASSERT_NO_FATAL_FAILURE(set(tif.get()));
            {
                SCOPED_TRACE("write handle");
                ASSERT_NO_FATAL_FAILURE(check(tif.get()));
            }
            ASSERT_NO_FATAL_FAILURE(writeStrip(tif.get(), l));
        }
        {
            TiffPtr tif = adopt(mem_.open("r", cap_.options()));
            ASSERT_NE(tif, nullptr);
            SCOPED_TRACE("read handle");
            ASSERT_NO_FATAL_FAILURE(check(tif.get()));
        }
        EXPECT_TRUE(cap_.errors().empty());
        EXPECT_TRUE(cap_.warnings().empty());
    }

    MemoryTiff mem_;
    ErrorCapture cap_;
};

TEST_P(GetSetRoundTrip, ModeSelectsFormatAndByteOrder)
{
    ASSERT_NO_FATAL_FAILURE(roundTrip(kGrey8, [](TIFF *) {}, [](TIFF *) {}));
    ASSERT_GE(mem_.data().size(), 4u);
    EXPECT_EQ(mem_.data()[0], GetParam().bigEndian ? 'M' : 'I');
    TiffPtr tif = adopt(mem_.open("r", cap_.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFIsBigTIFF(tif.get()) != 0, GetParam().bigTiff);
}

TEST_P(GetSetRoundTrip, Uint16Compression)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_PACKBITS))
    {
        GTEST_SKIP() << "PackBits codec not configured";
    }
    roundTrip(
        kGrey8,
        [](TIFF *tif)
        {
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION,
                                   static_cast<uint16_t>(COMPRESSION_PACKBITS)),
                      1);
        },
        [](TIFF *tif)
        {
            uint16_t v = kPoison16;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_COMPRESSION, &v), 1);
            EXPECT_EQ(v, COMPRESSION_PACKBITS);
        });
}

TEST_P(GetSetRoundTrip, Uint32ImageWidth)
{
    /* A width above 65535 needs the full uint32 range. */
    const Layout wide = {
        70000, 2, 8, 1, PHOTOMETRIC_MINISBLACK, SAMPLEFORMAT_UINT};
    roundTrip(
        wide, [](TIFF *) {},
        [](TIFF *tif)
        {
            uint32_t w = kPoison32;
            uint32_t h = kPoison32;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w), 1);
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h), 1);
            EXPECT_EQ(w, 70000u);
            EXPECT_EQ(h, 2u);
        });
}

TEST_P(GetSetRoundTrip, FloatResolution)
{
    roundTrip(
        kGrey8,
        [](TIFF *tif)
        {
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_XRESOLUTION, 300.0), 1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_YRESOLUTION, 150.5), 1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_RESOLUTIONUNIT,
                                   static_cast<uint16_t>(RESUNIT_CENTIMETER)),
                      1);
        },
        [](TIFF *tif)
        {
            float x = kPoisonFloat;
            float y = kPoisonFloat;
            uint16_t unit = kPoison16;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_XRESOLUTION, &x), 1);
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_YRESOLUTION, &y), 1);
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_RESOLUTIONUNIT, &unit), 1);
            EXPECT_EQ(x, 300.0f);
            EXPECT_EQ(y, 150.5f);
            EXPECT_EQ(unit, RESUNIT_CENTIMETER);
        });
}

TEST_P(GetSetRoundTrip, RationalAsFloatPosition)
{
    /*
     * XPosition is a RATIONAL tag presented as a float.  0.1 is not exactly
     * representable: the write handle returns the double narrowed to float,
     * and the rational written to the file reads back as the same float.
     */
    roundTrip(
        kGrey8,
        [](TIFF *tif)
        {
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_XPOSITION, 1.25), 1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_YPOSITION, 0.1), 1);
        },
        [](TIFF *tif)
        {
            float x = kPoisonFloat;
            float y = kPoisonFloat;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_XPOSITION, &x), 1);
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_YPOSITION, &y), 1);
            EXPECT_EQ(x, 1.25f);
            EXPECT_EQ(y, 0.1f);
        });
}

TEST_P(GetSetRoundTrip, AsciiStrings)
{
    roundTrip(
        kGrey8,
        [](TIFF *tif)
        {
            /* The library copies the strings: the sources are temporaries. */
            std::string desc = "an image description";
            std::string artist = "an artist";
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEDESCRIPTION, desc.c_str()),
                      1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ARTIST, artist.c_str()), 1);
            desc.assign(desc.size(), 'x');
            artist.assign(artist.size(), 'x');
        },
        [](TIFF *tif)
        {
            const char *desc = kPoisonString;
            const char *artist = kPoisonString;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_IMAGEDESCRIPTION, &desc), 1);
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_ARTIST, &artist), 1);
            ASSERT_NE(desc, nullptr);
            ASSERT_NE(artist, nullptr);
            EXPECT_STREQ(desc, "an image description");
            EXPECT_STREQ(artist, "an artist");
        });
}

TEST_P(GetSetRoundTrip, Uint16PairPageNumber)
{
    roundTrip(
        kGrey8,
        [](TIFF *tif)
        {
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PAGENUMBER, uint16_t{3},
                                   uint16_t{10}),
                      1);
        },
        [](TIFF *tif)
        {
            uint16_t page = kPoison16;
            uint16_t pages = kPoison16;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_PAGENUMBER, &page, &pages), 1);
            EXPECT_EQ(page, 3u);
            EXPECT_EQ(pages, 10u);
        });
}

TEST_P(GetSetRoundTrip, ColorMapArrays)
{
    /* 4 bits per sample: three arrays of 1 << 4 = 16 entries. */
    const Layout palette = {4, 2, 4, 1, PHOTOMETRIC_PALETTE, SAMPLEFORMAT_UINT};
    constexpr size_t kEntries = 16;
    auto expected = [](int channel, size_t i)
    { return static_cast<uint16_t>(channel * 0x1000 + i * 0x0101); };
    roundTrip(
        palette,
        [&](TIFF *tif)
        {
            /* The library copies the arrays: the sources are temporaries. */
            std::vector<uint16_t> r(kEntries), g(kEntries), b(kEntries);
            for (size_t i = 0; i < kEntries; i++)
            {
                r[i] = expected(0, i);
                g[i] = expected(1, i);
                b[i] = expected(2, i);
            }
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COLORMAP, r.data(), g.data(),
                                   b.data()),
                      1);
        },
        [&](TIFF *tif)
        {
            const uint16_t *r = nullptr;
            const uint16_t *g = nullptr;
            const uint16_t *b = nullptr;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_COLORMAP, &r, &g, &b), 1);
            ASSERT_NE(r, nullptr);
            ASSERT_NE(g, nullptr);
            ASSERT_NE(b, nullptr);
            for (size_t i = 0; i < kEntries; i++)
            {
                EXPECT_EQ(r[i], expected(0, i)) << "index " << i;
                EXPECT_EQ(g[i], expected(1, i)) << "index " << i;
                EXPECT_EQ(b[i], expected(2, i)) << "index " << i;
            }
        });
}

TEST_P(GetSetRoundTrip, PerSampleBitsPerSample)
{
    /*
     * BitsPerSample is stored once per sample in the file but is set and
     * returned as a single uint16 value.
     */
    const Layout rgb16 = {4, 2, 16, 3, PHOTOMETRIC_RGB, SAMPLEFORMAT_UINT};
    roundTrip(
        rgb16, [](TIFF *) {},
        [](TIFF *tif)
        {
            uint16_t bps = kPoison16;
            uint16_t spp = kPoison16;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_BITSPERSAMPLE, &bps), 1);
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_SAMPLESPERPIXEL, &spp), 1);
            EXPECT_EQ(bps, 16u);
            EXPECT_EQ(spp, 3u);
        });
}

TEST_P(GetSetRoundTrip, DoubleSampleValueRange)
{
    const Layout float32 = {
        4, 2, 32, 1, PHOTOMETRIC_MINISBLACK, SAMPLEFORMAT_IEEEFP};
    roundTrip(
        float32,
        [](TIFF *tif)
        {
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SMINSAMPLEVALUE, -1.5), 1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SMAXSAMPLEVALUE, 2.25), 1);
        },
        [](TIFF *tif)
        {
            uint16_t format = kPoison16;
            double lo = kPoisonDouble;
            double hi = kPoisonDouble;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_SAMPLEFORMAT, &format), 1);
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_SMINSAMPLEVALUE, &lo), 1);
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_SMAXSAMPLEVALUE, &hi), 1);
            EXPECT_EQ(format, SAMPLEFORMAT_IEEEFP);
            EXPECT_EQ(lo, -1.5);
            EXPECT_EQ(hi, 2.25);
        });
}

TEST_P(GetSetRoundTrip, VaListSetAndGet)
{
    /* The V* entry points behave as the variadic ones for each shape. */
    roundTrip(
        kGrey8,
        [](TIFF *tif)
        {
            ASSERT_EQ(vSetField(tif, TIFFTAG_ORIENTATION,
                                static_cast<uint16_t>(ORIENTATION_BOTRIGHT)),
                      1);
            ASSERT_EQ(vSetField(tif, TIFFTAG_ARTIST, "via va_list"), 1);
            ASSERT_EQ(
                vSetField(tif, TIFFTAG_PAGENUMBER, uint16_t{1}, uint16_t{2}),
                1);
            ASSERT_EQ(vSetField(tif, TIFFTAG_XRESOLUTION, 72.0), 1);
        },
        [](TIFF *tif)
        {
            uint16_t orient = kPoison16;
            uint16_t orientDefaulted = kPoison16;
            const char *artist = kPoisonString;
            uint16_t page = kPoison16;
            uint16_t pages = kPoison16;
            float xres = kPoisonFloat;
            ASSERT_EQ(vGetField(tif, TIFFTAG_ORIENTATION, &orient), 1);
            ASSERT_EQ(
                vGetFieldDefaulted(tif, TIFFTAG_ORIENTATION, &orientDefaulted),
                1);
            ASSERT_EQ(vGetField(tif, TIFFTAG_ARTIST, &artist), 1);
            ASSERT_EQ(vGetField(tif, TIFFTAG_PAGENUMBER, &page, &pages), 1);
            ASSERT_EQ(vGetField(tif, TIFFTAG_XRESOLUTION, &xres), 1);
            EXPECT_EQ(orient, ORIENTATION_BOTRIGHT);
            EXPECT_EQ(orientDefaulted, ORIENTATION_BOTRIGHT);
            ASSERT_NE(artist, nullptr);
            EXPECT_STREQ(artist, "via va_list");
            EXPECT_EQ(page, 1u);
            EXPECT_EQ(pages, 2u);
            EXPECT_EQ(xres, 72.0f);

            /* And agree with the variadic getters. */
            uint16_t orient2 = kPoison16;
            const char *artist2 = kPoisonString;
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_ORIENTATION, &orient2), 1);
            ASSERT_EQ(TIFFGetField(tif, TIFFTAG_ARTIST, &artist2), 1);
            EXPECT_EQ(orient2, orient);
            EXPECT_EQ(artist2, artist);
        });
}

TEST_P(GetSetRoundTrip, UnsetTagIsNotWritten)
{
    roundTrip(
        kGrey8,
        [](TIFF *tif)
        {
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ARTIST, "removed"), 1);
            ASSERT_EQ(
                TIFFSetField(tif, TIFFTAG_PAGENUMBER, uint16_t{1}, uint16_t{1}),
                1);
            ASSERT_EQ(TIFFUnsetField(tif, TIFFTAG_ARTIST), 1);
            ASSERT_EQ(TIFFUnsetField(tif, TIFFTAG_PAGENUMBER), 1);
        },
        [](TIFF *tif)
        {
            const char *artist = kPoisonString;
            uint16_t page = kPoison16;
            uint16_t pages = kPoison16;
            EXPECT_EQ(TIFFGetField(tif, TIFFTAG_ARTIST, &artist), 0);
            EXPECT_EQ(TIFFGetField(tif, TIFFTAG_PAGENUMBER, &page, &pages), 0);
            EXPECT_EQ(artist, kPoisonString);
            EXPECT_EQ(page, kPoison16);
            EXPECT_EQ(pages, kPoison16);
        });
}

TEST_P(GetSetRoundTrip, DefaultsForTagsNotWritten)
{
    /*
     * A file written without Orientation, ResolutionUnit, FillOrder or the
     * YCbCr tags: GetField reports them absent (on the write handle and
     * after reopening), while GetFieldDefaulted supplies the defaults.
     */
    roundTrip(
        kGrey8, [](TIFF *) {},
        [](TIFF *tif)
        {
            uint16_t v = kPoison16;
            EXPECT_EQ(TIFFGetField(tif, TIFFTAG_ORIENTATION, &v), 0);
            EXPECT_EQ(TIFFGetField(tif, TIFFTAG_RESOLUTIONUNIT, &v), 0);
            EXPECT_EQ(TIFFGetField(tif, TIFFTAG_FILLORDER, &v), 0);
            EXPECT_EQ(TIFFGetField(tif, TIFFTAG_YCBCRPOSITIONING, &v), 0);
            EXPECT_EQ(v, kPoison16);

            uint16_t orient = kPoison16;
            uint16_t unit = kPoison16;
            uint16_t fill = kPoison16;
            uint16_t pos = kPoison16;
            uint16_t sub0 = kPoison16;
            uint16_t sub1 = kPoison16;
            EXPECT_EQ(TIFFGetFieldDefaulted(tif, TIFFTAG_ORIENTATION, &orient),
                      1);
            EXPECT_EQ(TIFFGetFieldDefaulted(tif, TIFFTAG_RESOLUTIONUNIT, &unit),
                      1);
            EXPECT_EQ(TIFFGetFieldDefaulted(tif, TIFFTAG_FILLORDER, &fill), 1);
            EXPECT_EQ(
                TIFFGetFieldDefaulted(tif, TIFFTAG_YCBCRPOSITIONING, &pos), 1);
            EXPECT_EQ(TIFFGetFieldDefaulted(tif, TIFFTAG_YCBCRSUBSAMPLING,
                                            &sub0, &sub1),
                      1);
            EXPECT_EQ(orient, ORIENTATION_TOPLEFT);
            EXPECT_EQ(unit, RESUNIT_INCH);
            EXPECT_EQ(fill, FILLORDER_MSB2LSB);
            EXPECT_EQ(pos, YCBCRPOSITION_CENTERED);
            EXPECT_EQ(sub0, 2u);
            EXPECT_EQ(sub1, 2u);
        });
}

INSTANTIATE_TEST_SUITE_P(Variants, GetSetRoundTrip,
                         ::testing::ValuesIn(kVariants),
                         [](const ::testing::TestParamInfo<Variant> &info)
                         { return std::string(info.param.name); });

/*
 * Single-handle tests on a fresh write directory.  Every handle is opened
 * with an ErrorCapture, so these never print.
 */
class GetSetField : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        tif_.reset(mem_.open("w", cap_.options()));
        ASSERT_NE(tif_, nullptr);
    }

    TIFF *tif() { return tif_.get(); }

    MemoryTiff mem_;
    ErrorCapture cap_;
    TiffPtr tif_{nullptr, &TIFFClose};
};

TEST_F(GetSetField, CompressionIsSetOnAFreshDirectory)
{
    /*
     * Unlike the other defaulted tags, Compression reads as set on a fresh
     * directory: the library sets it to NONE when creating the directory.
     */
    uint16_t v = kPoison16;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_COMPRESSION, &v), 1);
    EXPECT_EQ(v, COMPRESSION_NONE);
    v = kPoison16;
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_COMPRESSION, &v), 1);
    EXPECT_EQ(v, COMPRESSION_NONE);
    EXPECT_TRUE(cap_.errors().empty());
}

TEST_F(GetSetField, GetOfUnsetTagLeavesOutputUntouched)
{
    uint32_t width = kPoison32;
    uint16_t page = kPoison16;
    uint16_t pages = kPoison16;
    float xres = kPoisonFloat;
    double smin = kPoisonDouble;
    const char *artist = kPoisonString;
    const uint16_t *cmap[3] = {&kPoison16, &kPoison16, &kPoison16};

    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_IMAGEWIDTH, &width), 0);
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_PAGENUMBER, &page, &pages), 0);
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_XRESOLUTION, &xres), 0);
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_SMINSAMPLEVALUE, &smin), 0);
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_ARTIST, &artist), 0);
    EXPECT_EQ(
        TIFFGetField(tif(), TIFFTAG_COLORMAP, &cmap[0], &cmap[1], &cmap[2]), 0);
    EXPECT_EQ(vGetField(tif(), TIFFTAG_IMAGEWIDTH, &width), 0);

    EXPECT_EQ(width, kPoison32);
    EXPECT_EQ(page, kPoison16);
    EXPECT_EQ(pages, kPoison16);
    EXPECT_EQ(xres, kPoisonFloat);
    EXPECT_EQ(smin, kPoisonDouble);
    EXPECT_EQ(artist, kPoisonString);
    for (const uint16_t *p : cmap)
    {
        EXPECT_EQ(p, &kPoison16);
    }
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_F(GetSetField, GetDefaultedOfTagWithoutDefaultLeavesOutputUntouched)
{
    const char *artist = kPoisonString;
    uint16_t page = kPoison16;
    uint16_t pages = kPoison16;
    uint32_t width = kPoison32;
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_ARTIST, &artist), 0);
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_PAGENUMBER, &page, &pages),
              0);
    EXPECT_EQ(vGetFieldDefaulted(tif(), TIFFTAG_IMAGEWIDTH, &width), 0);
    EXPECT_EQ(artist, kPoisonString);
    EXPECT_EQ(page, kPoison16);
    EXPECT_EQ(pages, kPoison16);
    EXPECT_EQ(width, kPoison32);
    EXPECT_TRUE(cap_.errors().empty());
}

TEST_F(GetSetField, GetDefaultedSuppliesDefaults)
{
    struct U16Default
    {
        uint32_t tag;
        const char *name;
        uint16_t expected;
    };
    const U16Default u16[] = {
        {TIFFTAG_BITSPERSAMPLE, "BitsPerSample", 1},
        {TIFFTAG_SAMPLEFORMAT, "SampleFormat", SAMPLEFORMAT_UINT},
        {TIFFTAG_ORIENTATION, "Orientation", ORIENTATION_TOPLEFT},
        {TIFFTAG_SAMPLESPERPIXEL, "SamplesPerPixel", 1},
        {TIFFTAG_RESOLUTIONUNIT, "ResolutionUnit", RESUNIT_INCH},
        {TIFFTAG_YCBCRPOSITIONING, "YCbCrPositioning", YCBCRPOSITION_CENTERED},
        {TIFFTAG_FILLORDER, "FillOrder", FILLORDER_MSB2LSB},
        {TIFFTAG_PLANARCONFIG, "PlanarConfiguration", PLANARCONFIG_CONTIG},
        {TIFFTAG_THRESHHOLDING, "Threshholding", THRESHHOLD_BILEVEL},
        {TIFFTAG_MINSAMPLEVALUE, "MinSampleValue", 0},
        /* 2**BitsPerSample - 1 for the default BitsPerSample of 1. */
        {TIFFTAG_MAXSAMPLEVALUE, "MaxSampleValue", 1},
        {TIFFTAG_INKSET, "InkSet", INKSET_CMYK},
        {TIFFTAG_NUMBEROFINKS, "NumberOfInks", 4},
    };
    for (const auto &d : u16)
    {
        SCOPED_TRACE(d.name);
        uint16_t v = kPoison16;
        EXPECT_EQ(TIFFGetField(tif(), d.tag, &v), 0);
        EXPECT_EQ(v, kPoison16);
        EXPECT_EQ(TIFFGetFieldDefaulted(tif(), d.tag, &v), 1);
        EXPECT_EQ(v, d.expected);
        v = kPoison16;
        EXPECT_EQ(vGetFieldDefaulted(tif(), d.tag, &v), 1);
        EXPECT_EQ(v, d.expected);
    }

    uint32_t rows = kPoison32;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_ROWSPERSTRIP, &rows), 0);
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_ROWSPERSTRIP, &rows), 1);
    /* 2**32 - 1: the whole image in one strip. */
    EXPECT_EQ(rows, UINT32_C(0xFFFFFFFF));

    uint32_t subfile = kPoison32;
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_SUBFILETYPE, &subfile), 1);
    EXPECT_EQ(subfile, 0u);

    uint16_t sub0 = kPoison16;
    uint16_t sub1 = kPoison16;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_YCBCRSUBSAMPLING, &sub0, &sub1), 0);
    EXPECT_EQ(sub0, kPoison16);
    EXPECT_EQ(sub1, kPoison16);
    EXPECT_EQ(
        TIFFGetFieldDefaulted(tif(), TIFFTAG_YCBCRSUBSAMPLING, &sub0, &sub1),
        1);
    EXPECT_EQ(sub0, 2u);
    EXPECT_EQ(sub1, 2u);

    /* CCIR Recommendation 601-1 luma coefficients. */
    const float *coeffs = nullptr;
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_YCBCRCOEFFICIENTS, &coeffs),
              1);
    ASSERT_NE(coeffs, nullptr);
    EXPECT_FLOAT_EQ(coeffs[0], 0.299f);
    EXPECT_FLOAT_EQ(coeffs[1], 0.587f);
    EXPECT_FLOAT_EQ(coeffs[2], 0.114f);

    /* ExtraSamples defaults to no extra samples. */
    uint16_t extra = kPoison16;
    const uint16_t *info = &kPoison16;
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_EXTRASAMPLES, &extra, &info),
              1);
    EXPECT_EQ(extra, 0u);

    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_F(GetSetField, MaxSampleValueDefaultFollowsBitsPerSample)
{
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    uint16_t v = kPoison16;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_MAXSAMPLEVALUE, &v), 0);
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_MAXSAMPLEVALUE, &v), 1);
    EXPECT_EQ(v, 255u);
}

TEST_F(GetSetField, GetDefaultedPrefersTheSetValue)
{
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_ORIENTATION,
                           static_cast<uint16_t>(ORIENTATION_LEFTBOT)),
              1);
    uint16_t v = kPoison16;
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_ORIENTATION, &v), 1);
    EXPECT_EQ(v, ORIENTATION_LEFTBOT);
}

TEST_F(GetSetField, SetUnknownTagFails)
{
    ASSERT_EQ(TIFFFindField(tif(), kUnknownTag, TIFF_ANY), nullptr);
    EXPECT_EQ(TIFFSetField(tif(), kUnknownTag, uint32_t{1}), 0);
    EXPECT_TRUE(cap_.errorsContain("Unknown tag 65111"));
    EXPECT_EQ(cap_.errors().size(), 1u);

    /* The write path does not register the tag. */
    EXPECT_EQ(TIFFFindField(tif(), kUnknownTag, TIFF_ANY), nullptr);

    EXPECT_EQ(vSetField(tif(), kUnknownTag, uint32_t{1}), 0);
    EXPECT_EQ(cap_.errors().size(), 2u);
}

TEST_F(GetSetField, GetUnknownTagFailsSilently)
{
    /*
     * doc/functions/TIFFGetField.rst lists an "Unknown field, tag 0x%x"
     * diagnostic, but currently no error or warning is emitted: the getter
     * just returns 0 and leaves the output untouched.
     */
    uint32_t v = kPoison32;
    EXPECT_EQ(TIFFGetField(tif(), kUnknownTag, &v), 0);
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), kUnknownTag, &v), 0);
    EXPECT_EQ(v, kPoison32);
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_F(GetSetField, SetBadValueFailsAndKeepsOldValue)
{
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_ORIENTATION,
                           static_cast<uint16_t>(ORIENTATION_BOTRIGHT)),
              1);
    /* Orientation values run from 1 (TOPLEFT) to 8 (LEFTBOT). */
    EXPECT_EQ(TIFFSetField(tif(), TIFFTAG_ORIENTATION, uint16_t{0}), 0);
    /*
     * The manual documents "%d: Bad value for "%s""; the message actually
     * reads "<name>: Bad value 0 for "Orientation" tag".
     */
    EXPECT_TRUE(cap_.errorsContain("Bad value 0 for \"Orientation\" tag"));
    uint16_t v = kPoison16;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_ORIENTATION, &v), 1);
    EXPECT_EQ(v, ORIENTATION_BOTRIGHT);

    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_XRESOLUTION, 72.0), 1);
    EXPECT_EQ(TIFFSetField(tif(), TIFFTAG_XRESOLUTION, -1.0), 0);
    EXPECT_TRUE(cap_.errorsContain("for \"XResolution\" tag"));
    float x = kPoisonFloat;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_XRESOLUTION, &x), 1);
    EXPECT_EQ(x, 72.0f);
    EXPECT_EQ(cap_.errors().size(), 2u);
}

TEST_F(GetSetField, SetReplacesPreviousValue)
{
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_ARTIST, "first"), 1);
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_ARTIST, "second"), 1);
    const char *artist = kPoisonString;
    ASSERT_EQ(TIFFGetField(tif(), TIFFTAG_ARTIST, &artist), 1);
    EXPECT_STREQ(artist, "second");

    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_IMAGEWIDTH, uint32_t{5}), 1);
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_IMAGEWIDTH, uint32_t{6}), 1);
    uint32_t w = kPoison32;
    ASSERT_EQ(TIFFGetField(tif(), TIFFTAG_IMAGEWIDTH, &w), 1);
    EXPECT_EQ(w, 6u);
}

TEST_F(GetSetField, TagsSharingStorageReadAsSetTogether)
{
    /*
     * ImageWidth and ImageLength, and XResolution and YResolution, share a
     * "set" flag: setting one makes the other read as set, with its
     * default value of 0.
     */
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_IMAGELENGTH, uint32_t{7}), 1);
    uint32_t w = kPoison32;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_IMAGEWIDTH, &w), 1);
    EXPECT_EQ(w, 0u);

    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_XRESOLUTION, 96.0), 1);
    float y = kPoisonFloat;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_YRESOLUTION, &y), 1);
    EXPECT_EQ(y, 0.0f);
}

TEST_F(GetSetField, UnsetRemovesTag)
{
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_ARTIST, "someone"), 1);
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_IMAGEWIDTH, uint32_t{9}), 1);

    EXPECT_EQ(TIFFUnsetField(tif(), TIFFTAG_ARTIST), 1);
    EXPECT_EQ(TIFFUnsetField(tif(), TIFFTAG_IMAGEWIDTH), 1);

    const char *artist = kPoisonString;
    uint32_t w = kPoison32;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_ARTIST, &artist), 0);
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_IMAGEWIDTH, &w), 0);
    EXPECT_EQ(artist, kPoisonString);
    EXPECT_EQ(w, kPoison32);

    /* The tag can be set again afterwards. */
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_ARTIST, "again"), 1);
    ASSERT_EQ(TIFFGetField(tif(), TIFFTAG_ARTIST, &artist), 1);
    EXPECT_STREQ(artist, "again");
    EXPECT_TRUE(cap_.errors().empty());
}

TEST_F(GetSetField, UnsetOfNeverSetKnownTagSucceeds)
{
    EXPECT_EQ(TIFFUnsetField(tif(), TIFFTAG_ARTIST), 1);
    EXPECT_EQ(TIFFUnsetField(tif(), TIFFTAG_PAGENUMBER), 1);
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_F(GetSetField, UnsetThenGetDefaultedReturnsLastSetValue)
{
    /*
     * Surprising: TIFFUnsetField() only marks the tag as absent, so
     * TIFFGetFieldDefaulted() afterwards returns the value last set rather
     * than the default (TOPLEFT).  The task brief expected the default.
     */
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_ORIENTATION,
                           static_cast<uint16_t>(ORIENTATION_BOTRIGHT)),
              1);
    ASSERT_EQ(TIFFUnsetField(tif(), TIFFTAG_ORIENTATION), 1);
    uint16_t v = kPoison16;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_ORIENTATION, &v), 0);
    EXPECT_EQ(v, kPoison16);
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_ORIENTATION, &v), 1);
    EXPECT_EQ(v, ORIENTATION_BOTRIGHT);

    /* The same holds for ResolutionUnit. */
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_RESOLUTIONUNIT,
                           static_cast<uint16_t>(RESUNIT_CENTIMETER)),
              1);
    ASSERT_EQ(TIFFUnsetField(tif(), TIFFTAG_RESOLUTIONUNIT), 1);
    EXPECT_EQ(TIFFGetFieldDefaulted(tif(), TIFFTAG_RESOLUTIONUNIT, &v), 1);
    EXPECT_EQ(v, RESUNIT_CENTIMETER);
}

TEST_F(GetSetField, UnsetClearsTagsSharingStorage)
{
    /* Unsetting XResolution also hides YResolution (see above). */
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_XRESOLUTION, 72.0), 1);
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_YRESOLUTION, 72.0), 1);
    ASSERT_EQ(TIFFUnsetField(tif(), TIFFTAG_XRESOLUTION), 1);
    float y = kPoisonFloat;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_YRESOLUTION, &y), 0);
    EXPECT_EQ(y, kPoisonFloat);
}

TEST_F(GetSetField, SetAfterWritingStarted)
{
    ASSERT_NO_FATAL_FAILURE(setImage(tif(), kGrey8));
    ASSERT_NO_FATAL_FAILURE(writeStrip(tif(), kGrey8));
    ASSERT_TRUE(cap_.errors().empty());

    /* A tag that affects the data layout can no longer be changed. */
    EXPECT_EQ(TIFFSetField(tif(), TIFFTAG_IMAGEWIDTH, uint32_t{8}), 0);
    EXPECT_TRUE(
        cap_.errorsContain("Cannot modify tag \"ImageWidth\" while writing"));
    ASSERT_EQ(cap_.errors().size(), 1u);
    EXPECT_EQ(vSetField(tif(), TIFFTAG_BITSPERSAMPLE, uint16_t{16}), 0);
    EXPECT_TRUE(cap_.errorsContain(
        "Cannot modify tag \"BitsPerSample\" while writing"));
    ASSERT_EQ(cap_.errors().size(), 2u);
    uint32_t w = kPoison32;
    EXPECT_EQ(TIFFGetField(tif(), TIFFTAG_IMAGEWIDTH, &w), 1);
    EXPECT_EQ(w, kGrey8.width);

    /* ImageLength is exempt, as are tags that do not affect the data. */
    EXPECT_EQ(TIFFSetField(tif(), TIFFTAG_IMAGELENGTH, uint32_t{2}), 1);
    EXPECT_EQ(TIFFSetField(tif(), TIFFTAG_ARTIST, "late"), 1);
    EXPECT_EQ(cap_.errors().size(), 2u);

    tif_.reset();
    TiffPtr rd = adopt(mem_.open("r", cap_.options()));
    ASSERT_NE(rd, nullptr);
    w = kPoison32;
    const char *artist = kPoisonString;
    EXPECT_EQ(TIFFGetField(rd.get(), TIFFTAG_IMAGEWIDTH, &w), 1);
    EXPECT_EQ(w, kGrey8.width);
    EXPECT_EQ(TIFFGetField(rd.get(), TIFFTAG_ARTIST, &artist), 1);
    EXPECT_STREQ(artist, "late");
    EXPECT_EQ(cap_.errors().size(), 2u);
    EXPECT_TRUE(cap_.warnings().empty());
}

/* ===================================================================== */
/* Ported plain-C tag round-trip programs (gtest consolidation batch 5). */
/* ===================================================================== */

/*
 * Suite-local reimplementations of the check_tag.c helpers, sentinel
 * values preserved.
 */
::testing::AssertionResult checkShortField(TIFF *tif, uint32_t tag,
                                           uint16_t expected)
{
    uint16_t tmp = 123;
    if (!TIFFGetField(tif, tag, &tmp))
    {
        return ::testing::AssertionFailure() << "problem fetching tag " << tag;
    }
    if (tmp != expected)
    {
        return ::testing::AssertionFailure()
               << "wrong SHORT value " << tmp << " fetched for tag " << tag
               << ", expected " << expected;
    }
    return ::testing::AssertionSuccess();
}

::testing::AssertionResult checkShortPairedField(TIFF *tif, uint32_t tag,
                                                 const uint16_t expected[2])
{
    uint16_t tmp[2] = {123, 456};
    if (!TIFFGetField(tif, tag, tmp, tmp + 1))
    {
        return ::testing::AssertionFailure() << "problem fetching tag " << tag;
    }
    if (tmp[0] != expected[0] || tmp[1] != expected[1])
    {
        return ::testing::AssertionFailure()
               << "wrong SHORT pair {" << tmp[0] << ", " << tmp[1]
               << "} fetched for tag " << tag << ", expected {" << expected[0]
               << ", " << expected[1] << "}";
    }
    return ::testing::AssertionSuccess();
}

::testing::AssertionResult checkLongField(TIFF *tif, uint32_t tag,
                                          uint32_t expected)
{
    uint32_t tmp = 123;
    if (!TIFFGetField(tif, tag, &tmp))
    {
        return ::testing::AssertionFailure() << "problem fetching tag " << tag;
    }
    if (tmp != expected)
    {
        return ::testing::AssertionFailure()
               << "wrong LONG value " << tmp << " fetched for tag " << tag
               << ", expected " << expected;
    }
    return ::testing::AssertionSuccess();
}

/* ported from test/ascii_tag.c */
TEST(TagRoundTrip, AsciiTagsRoundTrip)
{
    static const struct
    {
        uint32_t tag;
        const char *value;
    } asciiTags[] = {{TIFFTAG_DOCUMENTNAME, "Test TIFF image"},
                     {TIFFTAG_IMAGEDESCRIPTION, "Temporary test image"},
                     {TIFFTAG_MAKE, "This is not scanned image"},
                     {TIFFTAG_MODEL, "No scanner"},
                     {TIFFTAG_PAGENAME, "Test page"},
                     {TIFFTAG_SOFTWARE, "Libtiff library"},
                     {TIFFTAG_DATETIME, "2004:09:10 16:09:00"},
                     {TIFFTAG_ARTIST, "Andrey V. Kiselev"},
                     {TIFFTAG_HOSTCOMPUTER, "Debian GNU/Linux (Sarge)"},
                     {TIFFTAG_TARGETPRINTER, "No printer"},
                     {TIFFTAG_COPYRIGHT, "Copyright (c) 2004, Andrey Kiselev"},
                     {TIFFTAG_FAXSUBADDRESS, "Fax subaddress"},
                     /* DNG tags */
                     {TIFFTAG_UNIQUECAMERAMODEL, "No camera"},
                     {TIFFTAG_CAMERASERIALNUMBER, "1234567890"}};
    /* Three ink names separated by embedded NULs, 15 bytes in all. */
    static const char inkNames[] = "Red\0Green\0Blue";
    constexpr int kInkNamesSize = 15;

    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        unsigned char buf[] = {0, 127, 255};
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, 1), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, 1), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, 8), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL,
                               static_cast<int>(sizeof(buf))),
                  1);
        ASSERT_EQ(
            TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG),
            1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB),
                  1);
        for (const auto &t : asciiTags)
        {
            ASSERT_EQ(TIFFSetField(tif.get(), t.tag, t.value), 1)
                << "tag " << t.tag;
        }
        /* InkNames has a special form, so it is handled separately. */
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_NUMBEROFINKS, 3), 1);
        ASSERT_EQ(
            TIFFSetField(tif.get(), TIFFTAG_INKNAMES, kInkNamesSize, inkNames),
            1);
        ASSERT_NE(TIFFWriteScanline(tif.get(), buf, 0, 0), -1);
    }
    {
        TiffPtr tif = adopt(mem.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        for (const auto &t : asciiTags)
        {
            char *value = nullptr;
            ASSERT_EQ(TIFFGetField(tif.get(), t.tag, &value), 1)
                << "tag " << t.tag;
            EXPECT_STREQ(value, t.value) << "tag " << t.tag;
        }
        char *value = nullptr;
        ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_INKNAMES, &value), 1);
        EXPECT_EQ(std::memcmp(value, inkNames, kInkNamesSize), 0);
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ported from test/long_tag.c */
TEST(TagRoundTrip, LongTagsRoundTrip)
{
    constexpr uint32_t kWidth = 1;
    constexpr uint32_t kLength = 1;
    constexpr uint32_t kRowsPerStrip = 1;
    constexpr uint32_t kSubfileType =
        FILETYPE_REDUCEDIMAGE | FILETYPE_PAGE | FILETYPE_MASK;

    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        unsigned char buf[3] = {0, 127, 255};
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, kWidth), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, kLength), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, 8), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, 3), 1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_ROWSPERSTRIP, kRowsPerStrip),
                  1);
        ASSERT_EQ(
            TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG),
            1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SUBFILETYPE, kSubfileType),
                  1);
        ASSERT_NE(TIFFWriteScanline(tif.get(), buf, 0, 0), -1);
    }
    {
        TiffPtr tif = adopt(mem.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        EXPECT_TRUE(checkLongField(tif.get(), TIFFTAG_IMAGEWIDTH, kWidth));
        EXPECT_TRUE(checkLongField(tif.get(), TIFFTAG_IMAGELENGTH, kLength));
        EXPECT_TRUE(
            checkLongField(tif.get(), TIFFTAG_ROWSPERSTRIP, kRowsPerStrip));
        EXPECT_TRUE(
            checkLongField(tif.get(), TIFFTAG_SUBFILETYPE, kSubfileType));
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* ported from test/short_tag.c */
struct ShortSingleTag
{
    uint32_t tag;
    uint16_t value;
};
struct ShortPairedTag
{
    uint32_t tag;
    uint16_t values[2];
};

constexpr uint16_t kShortSpp = 3;
const ShortSingleTag kShortSingleTags[] = {
    {TIFFTAG_COMPRESSION, COMPRESSION_NONE},
    {TIFFTAG_FILLORDER, FILLORDER_MSB2LSB},
    {TIFFTAG_ORIENTATION, ORIENTATION_BOTRIGHT},
    {TIFFTAG_RESOLUTIONUNIT, RESUNIT_INCH},
    {TIFFTAG_MINSAMPLEVALUE, 23},
    {TIFFTAG_MAXSAMPLEVALUE, 241},
    {TIFFTAG_INKSET, INKSET_MULTIINK},
    {TIFFTAG_NUMBEROFINKS, kShortSpp},
    {TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_UINT}};
const ShortPairedTag kShortPairedTags[] = {{TIFFTAG_PAGENUMBER, {1, 1}},
                                           {TIFFTAG_HALFTONEHINTS, {0, 255}},
                                           {TIFFTAG_DOTRANGE, {8, 16}},
                                           {TIFFTAG_YCBCRSUBSAMPLING, {2, 1}}};

/* The exact write sequence of short_tag.c: basic tags, every single and
 * paired SHORT tag, one scanline. */
void writeShortTagImage(MemoryTiff &mem, ErrorCapture &cap)
{
    TiffPtr tif = adopt(mem.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    unsigned char buf[kShortSpp] = {0, 127, 255};
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, 1), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, 1), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, kShortSpp), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_ROWSPERSTRIP, 1), 1);
    ASSERT_EQ(
        TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB), 1);
    for (const auto &t : kShortSingleTags)
    {
        ASSERT_EQ(TIFFSetField(tif.get(), t.tag, t.value), 1)
            << "tag " << t.tag;
    }
    for (const auto &t : kShortPairedTags)
    {
        ASSERT_EQ(TIFFSetField(tif.get(), t.tag, t.values[0], t.values[1]), 1)
            << "tag " << t.tag;
    }
    ASSERT_NE(TIFFWriteScanline(tif.get(), buf, 0, 0), -1);
}

TEST(TagRoundTrip, ShortTagsRoundTrip)
{
    MemoryTiff mem;
    ErrorCapture cap;
    ASSERT_NO_FATAL_FAILURE(writeShortTagImage(mem, cap));
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(checkLongField(tif.get(), TIFFTAG_IMAGEWIDTH, 1));
    EXPECT_TRUE(checkLongField(tif.get(), TIFFTAG_IMAGELENGTH, 1));
    EXPECT_TRUE(checkShortField(tif.get(), TIFFTAG_BITSPERSAMPLE, 8));
    EXPECT_TRUE(
        checkShortField(tif.get(), TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB));
    EXPECT_TRUE(checkShortField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, kShortSpp));
    EXPECT_TRUE(checkLongField(tif.get(), TIFFTAG_ROWSPERSTRIP, 1));
    EXPECT_TRUE(
        checkShortField(tif.get(), TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG));
    for (const auto &t : kShortSingleTags)
    {
        EXPECT_TRUE(checkShortField(tif.get(), t.tag, t.value))
            << "tag " << t.tag;
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

TEST(TagRoundTrip, PairedShortTagsRoundTrip)
{
    MemoryTiff mem;
    ErrorCapture cap;
    ASSERT_NO_FATAL_FAILURE(writeShortTagImage(mem, cap));
    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    for (const auto &t : kShortPairedTags)
    {
        EXPECT_TRUE(checkShortPairedField(tif.get(), t.tag, t.values))
            << "tag " << t.tag;
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * ported from test/test_transferfunction_write_read.c
 *
 * Depending on SamplesPerPixel (and ExtraSamples), exactly one or exactly
 * three transfer functions are written to the file and expected when
 * reading.  If all three are equal only one is written, and reading
 * returns it through all three pointers.  If only one array is returned
 * (SamplesPerPixel=1) the other two are set to NULL.
 */
class TransferFunctionWriteRead : public ::testing::Test
{
  protected:
    static constexpr uint16_t kWidth = 4;
    static constexpr uint16_t kLength = 6;
    static constexpr uint16_t kBps = 8;
    static constexpr uint32_t kSamples = 1u << kBps;

    void SetUp() override
    {
        data_.resize(3 * kSamples);
        for (uint32_t i = 0; i < 3 * kSamples; i++)
        {
            data_[i] = static_cast<uint16_t>(i + 1);
        }
        ptf0_ = &data_[0];
        ptf1_ = &data_[kSamples];
        ptf2_ = &data_[2 * kSamples];
    }

    /*
     * The exact write sequence of write_basic_IFD_data(): basic tags, the
     * TransferFunction before (1) or after (2) ExtraSamples or not at all
     * (0), and kLength scanlines.  Returns the still-open handle.
     */
    TiffPtr writeBasicIfd(uint16_t spp, int wrtTransferFunction,
                          int nExtraSamples)
    {
        TiffPtr tif = adopt(mem_.open("w", cap_.options()));
        EXPECT_NE(tif, nullptr);
        if (!tif)
        {
            return tif;
        }
        uint16_t extraSamples[4] = {
            EXTRASAMPLE_UNSPECIFIED, EXTRASAMPLE_UNSPECIFIED,
            EXTRASAMPLE_UNSPECIFIED, EXTRASAMPLE_UNSPECIFIED};
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, kWidth), 1);
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, kLength), 1);
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, kBps), 1);
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, spp), 1);
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_ROWSPERSTRIP, 100), 1);
        EXPECT_EQ(
            TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG),
            1);
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB),
                  1);
        if (wrtTransferFunction == 1)
        {
            EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_TRANSFERFUNCTION, ptf0_,
                                   ptf1_, ptf2_),
                      1);
        }
        if (nExtraSamples > 0 && nExtraSamples < 4)
        {
            TIFFSetField(tif.get(), TIFFTAG_EXTRASAMPLES, nExtraSamples,
                         extraSamples);
        }
        if (wrtTransferFunction == 2)
        {
            EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_TRANSFERFUNCTION, ptf0_,
                                   ptf1_, ptf2_),
                      1);
        }
        const size_t bufLen = (size_t)kWidth * spp * (kBps + 7) / 8;
        std::vector<uint8_t> bufLine(bufLen, 0);
        const unsigned char buf[3] = {0, 127, 255};
        if (bufLen > sizeof(buf))
        {
            std::memcpy(bufLine.data(), buf, sizeof(buf));
        }
        for (int i = 0; i < kLength; i++)
        {
            EXPECT_NE(
                TIFFWriteScanline(tif.get(), bufLine.data(), (uint32_t)i, 0),
                -1);
            size_t idx =
                (size_t)i * spp < bufLen ? (size_t)i * spp : bufLen - 2;
            bufLine[idx] = (uint8_t)(i * 80);
        }
        return tif;
    }

    /*
     * Reopen for reading and compare the transfer functions against the
     * given arrays: -1 if the file cannot be opened or the tag cannot be
     * read, else a bit set for each pointer that is non-NULL and matches.
     */
    int readCheck(const uint16_t *e0, const uint16_t *e1, const uint16_t *e2)
    {
        TiffPtr tif = adopt(mem_.open("r", cap_.options()));
        if (!tif)
        {
            return -1;
        }
        const uint16_t *r0 = nullptr;
        const uint16_t *r1 = nullptr;
        const uint16_t *r2 = nullptr;
        if (!TIFFGetField(tif.get(), TIFFTAG_TRANSFERFUNCTION, &r0, &r1, &r2))
        {
            return -1;
        }
        const tmsize_t n = (tmsize_t)(kSamples * sizeof(uint16_t));
        int ret = 0;
        if (r0 != nullptr && !_TIFFmemcmp(e0, r0, n))
        {
            ret += 1;
        }
        if (r1 != nullptr && !_TIFFmemcmp(e1, r1, n))
        {
            ret += 2;
        }
        if (r2 != nullptr && !_TIFFmemcmp(e2, r2, n))
        {
            ret += 4;
        }
        return ret;
    }

    std::vector<uint16_t> data_;
    const uint16_t *ptf0_ = nullptr;
    const uint16_t *ptf1_ = nullptr;
    const uint16_t *ptf2_ = nullptr;
    MemoryTiff mem_;
    ErrorCapture cap_;
};

TEST_F(TransferFunctionWriteRead, RgbWritesThreeFunctions)
{
    writeBasicIfd(3, 2, 0);
    EXPECT_EQ(readCheck(ptf0_, ptf1_, ptf2_), 7);
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_F(TransferFunctionWriteRead, GrayscaleWritesOneFunction)
{
    writeBasicIfd(1, 2, 0);
    EXPECT_EQ(readCheck(ptf0_, ptf1_, ptf2_), 1);
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

TEST_F(TransferFunctionWriteRead, OneExtraSampleStillReadsThree)
{
    /* One ExtraSample leaves two colour samples; for v4.5.1 this gave an
     * error when reading the transfer functions. */
    writeBasicIfd(3, 2, 1);
    EXPECT_EQ(readCheck(ptf0_, ptf1_, ptf2_), 7);
    EXPECT_TRUE(cap_.errors().empty());
}

TEST_F(TransferFunctionWriteRead, TwoExtraSamplesReadOne)
{
    /* Two ExtraSamples leave one colour sample, so only one transfer
     * function is written and read. */
    writeBasicIfd(3, 2, 2);
    EXPECT_EQ(readCheck(ptf0_, ptf1_, ptf2_), 1);
    EXPECT_TRUE(cap_.errors().empty());
}

TEST_F(TransferFunctionWriteRead, IdenticalFunctionsStoredOnceReadThrice)
{
    TiffPtr tif = writeBasicIfd(3, 0, 0);
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(
        TIFFSetField(tif.get(), TIFFTAG_TRANSFERFUNCTION, ptf0_, ptf0_, ptf0_),
        1);
    tif.reset();
    EXPECT_EQ(readCheck(ptf0_, ptf0_, ptf0_), 7);
    EXPECT_TRUE(cap_.errors().empty());
}

TEST_F(TransferFunctionWriteRead, SingleCurveAcceptedForOneSample)
{
    /* (ptf0, NULL, NULL) works for SamplesPerPixel 1 ... */
    TiffPtr tif = writeBasicIfd(1, 0, 0);
    ASSERT_NE(tif, nullptr);
    TIFFSetField(tif.get(), TIFFTAG_TRANSFERFUNCTION, ptf0_, (uint16_t *)NULL,
                 (uint16_t *)NULL);
    tif.reset();
    EXPECT_EQ(readCheck(ptf0_, ptf1_, ptf2_), 1);
}

TEST_F(TransferFunctionWriteRead, SingleCurveRejectedForThreeSamples)
{
    /* ... but not for SamplesPerPixel 3 (v4.5.1 wrote it to the file). */
    TiffPtr tif = writeBasicIfd(3, 0, 0);
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_TRANSFERFUNCTION, ptf0_,
                           (uint16_t *)NULL, (uint16_t *)NULL),
              0);
    tif.reset();
    EXPECT_EQ(readCheck(ptf0_, ptf1_, ptf2_), -1);
    EXPECT_TRUE(cap_.errorsContain("TransferFunction requires 3 curves"));
}

TEST_F(TransferFunctionWriteRead, MissingMiddleCurveRejected)
{
    /* (ptf0, NULL, ptf2): for v4.5.1 an overflow error when the second
     * curve was copied in TIFFWriteDirectoryTagTransferfunction(). */
    TiffPtr tif = writeBasicIfd(3, 0, 0);
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_TRANSFERFUNCTION, ptf0_,
                           (uint16_t *)NULL, ptf2_),
              0);
    tif.reset();
    EXPECT_EQ(readCheck(ptf0_, ptf1_, ptf2_), -1);
    EXPECT_TRUE(cap_.errorsContain("TransferFunction requires 3 curves"));
}

TEST_F(TransferFunctionWriteRead, TwoCurvesRejected)
{
    /* (ptf0, ptf1, NULL): v4.5.1 wrote both but could not read them back,
     * because two were stored where three are required. */
    TiffPtr tif = writeBasicIfd(3, 0, 0);
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_TRANSFERFUNCTION, ptf0_, ptf1_,
                           (uint16_t *)NULL),
              0);
    tif.reset();
    EXPECT_EQ(readCheck(ptf0_, ptf1_, ptf2_), -1);
    EXPECT_TRUE(cap_.errorsContain("TransferFunction requires 3 curves"));
}

/*
 * ported from test/test_setbytearray_uaf.c
 *
 * Regression tests for a use-after-free in setByteArray() and custom tag
 * value replacement: the old code freed the existing allocation before
 * copying the replacement value, so a get-then-set cycle (where the source
 * pointer aliases the freed buffer) read freed memory.  The 20-iteration
 * get/set loops are the trigger under ASan.
 */
TEST_F(GetSetField, SetByteArrayExtraSamplesAlias)
{
    TIFFSetField(tif(), TIFFTAG_IMAGEWIDTH, 1);
    TIFFSetField(tif(), TIFFTAG_IMAGELENGTH, 1);
    TIFFSetField(tif(), TIFFTAG_SAMPLESPERPIXEL, 2);
    TIFFSetField(tif(), TIFFTAG_BITSPERSAMPLE, 8);
    uint16_t ea = EXTRASAMPLE_UNASSALPHA;
    ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_EXTRASAMPLES, 1, &ea), 1);
    for (int i = 0; i < 20; i++)
    {
        uint16_t count = 0;
        const uint16_t *p = nullptr;
        ASSERT_EQ(TIFFGetField(tif(), TIFFTAG_EXTRASAMPLES, &count, &p), 1)
            << "iteration " << i;
        ASSERT_EQ(count, 1u) << "iteration " << i;
        ASSERT_EQ(p[0], EXTRASAMPLE_UNASSALPHA) << "iteration " << i;
        ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_EXTRASAMPLES, count, p), 1)
            << "iteration " << i;
    }
    EXPECT_TRUE(cap_.errors().empty());
}

TEST_F(GetSetField, SetByteArrayAsciiAlias)
{
    TIFFSetField(tif(), TIFFTAG_IMAGEWIDTH, 1);
    TIFFSetField(tif(), TIFFTAG_IMAGELENGTH, 1);
    TIFFSetField(tif(), TIFFTAG_SAMPLESPERPIXEL, 1);
    TIFFSetField(tif(), TIFFTAG_BITSPERSAMPLE, 8);
    ASSERT_EQ(
        TIFFSetField(tif(), TIFFTAG_IMAGEDESCRIPTION, "alias-test-string"), 1);
    for (int i = 0; i < 20; i++)
    {
        char *p = nullptr;
        ASSERT_EQ(TIFFGetField(tif(), TIFFTAG_IMAGEDESCRIPTION, &p), 1)
            << "iteration " << i;
        ASSERT_STREQ(p, "alias-test-string") << "iteration " << i;
        ASSERT_EQ(TIFFSetField(tif(), TIFFTAG_IMAGEDESCRIPTION, p), 1)
            << "iteration " << i;
    }
    EXPECT_TRUE(cap_.errors().empty());
}

/* A custom variable-count SHORT array tag in the reusable range. */
const TIFFFieldInfo kCustomShortArrayField[] = {
    {65000, TIFF_VARIABLE2, TIFF_VARIABLE2, TIFF_SHORT, FIELD_CUSTOM, 1, 1,
     const_cast<char *>("TestShortArray")},
};

TEST_F(GetSetField, SetByteArrayCustomArrayAlias)
{
    TIFFSetField(tif(), TIFFTAG_IMAGEWIDTH, 1);
    TIFFSetField(tif(), TIFFTAG_IMAGELENGTH, 1);
    TIFFSetField(tif(), TIFFTAG_SAMPLESPERPIXEL, 1);
    TIFFSetField(tif(), TIFFTAG_BITSPERSAMPLE, 8);
    ASSERT_EQ(TIFFMergeFieldInfo(tif(), kCustomShortArrayField, 1), 0);
    const uint16_t src[] = {7, 11, 13, 17};
    ASSERT_EQ(TIFFSetField(tif(), 65000, (uint32_t)4, src), 1);
    for (int i = 0; i < 20; i++)
    {
        uint32_t n = 0;
        const uint16_t *p = nullptr;
        ASSERT_EQ(TIFFGetField(tif(), 65000, &n, &p), 1) << "iteration " << i;
        ASSERT_EQ(n, 4u) << "iteration " << i;
        ASSERT_EQ(std::memcmp(p, src, sizeof(src)), 0) << "iteration " << i;
        ASSERT_EQ(TIFFSetField(tif(), 65000, n, p), 1) << "iteration " << i;
    }
    EXPECT_TRUE(cap_.errors().empty());
}

TEST_F(GetSetField, SetByteArrayCustomArraySelfSlice)
{
    TIFFSetField(tif(), TIFFTAG_IMAGEWIDTH, 1);
    TIFFSetField(tif(), TIFFTAG_IMAGELENGTH, 1);
    TIFFSetField(tif(), TIFFTAG_SAMPLESPERPIXEL, 1);
    TIFFSetField(tif(), TIFFTAG_BITSPERSAMPLE, 8);
    ASSERT_EQ(TIFFMergeFieldInfo(tif(), kCustomShortArrayField, 1), 0);
    const uint16_t src[] = {7, 11, 13, 17};
    ASSERT_EQ(TIFFSetField(tif(), 65000, (uint32_t)4, src), 1);
    uint32_t n = 0;
    const uint16_t *p = nullptr;
    ASSERT_EQ(TIFFGetField(tif(), 65000, &n, &p), 1);
    /* Set from a slice of the existing buffer (p+1, count 2): source and
     * destination overlap. */
    ASSERT_EQ(TIFFSetField(tif(), 65000, (uint32_t)2, p + 1), 1);
    ASSERT_EQ(TIFFGetField(tif(), 65000, &n, &p), 1);
    EXPECT_EQ(n, 2u);
    EXPECT_EQ(p[0], 11u);
    EXPECT_EQ(p[1], 13u);
    EXPECT_TRUE(cap_.errors().empty());
}

/*
 * ported from test/test_colormap_bitspersample.c
 *
 * TIFFTAG_COLORMAP and TIFFTAG_TRANSFERFUNCTION are allocated with
 * 2**BitsPerSample entries when the tag is set, and the length they were
 * allocated for is stored with them.  These tests check that the stored
 * length cannot go stale when BitsPerSample changes afterwards.
 */
class ColorMapBitsPerSample : public ::testing::Test
{
  protected:
    static constexpr uint16_t kSmallBps = 1;
    static constexpr int kSmallCount = 1 << kSmallBps;
    static constexpr uint16_t kFinalBps = 8;
    static constexpr int kFinalCount = 1 << kFinalBps;
    static constexpr uint16_t kNarrowBps = 4;
    static constexpr int kNarrowCount = 1 << kNarrowBps;
    static constexpr uint16_t kWidth = 4;
    static constexpr uint16_t kLength = 4;

    void SetUp() override
    {
        for (int l = 0; l < kSmallCount; l++)
        {
            smallMap_[l] = (uint16_t)(l * 0xffff / (kSmallCount - 1));
        }
        for (int i = 0; i < 3; i++)
        {
            for (int l = 0; l < kFinalCount; l++)
            {
                finalMap_[i][l] = (uint16_t)((l + i) * 257);
            }
        }
        for (int l = 0; l < kFinalCount; l++)
        {
            curve_[l] = (uint16_t)(l * 257);
        }
    }

    TiffPtr openWrite(uint16_t bps, uint16_t photometric)
    {
        TiffPtr tif = adopt(mem_.open("w", cap_.options()));
        EXPECT_NE(tif, nullptr);
        if (!tif)
        {
            return tif;
        }
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, kWidth), 1);
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGELENGTH, kLength), 1);
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, 1), 1);
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, bps), 1);
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_PHOTOMETRIC, photometric), 1);
        EXPECT_EQ(
            TIFFSetField(tif.get(), TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG),
            1);
        EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_ROWSPERSTRIP, kLength), 1);
        return tif;
    }

    void writeZeroScanlines(TIFF *tif)
    {
        unsigned char buf[4] = {0, 0, 0, 0};
        for (uint32_t row = 0; row < kLength; row++)
        {
            ASSERT_GE(TIFFWriteScanline(tif, buf, row, 0), 0) << "row " << row;
        }
    }

    /* Decode a 16- or 32-bit value stored in the byte order of the file. */
    static uint16_t get16(bool bigEndian, const uint8_t *p)
    {
        return bigEndian ? (uint16_t)((p[0] << 8) | p[1])
                         : (uint16_t)((p[1] << 8) | p[0]);
    }
    static uint32_t get32(bool bigEndian, const uint8_t *p)
    {
        return bigEndian ? ((uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
                            (uint32_t)p[2] << 8 | (uint32_t)p[3])
                         : ((uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 |
                            (uint32_t)p[1] << 8 | (uint32_t)p[0]);
    }

    /*
     * Find `tag` in the first IFD of the classic TIFF in `data` and return
     * the count recorded in its entry, or fail.  The file is parsed by
     * hand so that the check sees what was written, not what libtiff makes
     * of it when reading.
     */
    static ::testing::AssertionResult
    firstIfdTagCount(const std::vector<uint8_t> &data, uint16_t tag,
                     uint32_t *countp)
    {
        if (data.size() < 8)
        {
            return ::testing::AssertionFailure() << "short header";
        }
        bool bigEndian;
        if (data[0] == 'I' && data[1] == 'I')
        {
            bigEndian = false;
        }
        else if (data[0] == 'M' && data[1] == 'M')
        {
            bigEndian = true;
        }
        else
        {
            return ::testing::AssertionFailure() << "bad byte-order mark";
        }
        if (get16(bigEndian, &data[2]) != 42)
        {
            return ::testing::AssertionFailure() << "not a classic TIFF";
        }
        const uint32_t offset = get32(bigEndian, &data[4]);
        if (offset + 2 > data.size())
        {
            return ::testing::AssertionFailure() << "IFD offset out of range";
        }
        const uint16_t nentries = get16(bigEndian, &data[offset]);
        for (uint16_t n = 0; n < nentries; n++)
        {
            const size_t entry = offset + 2 + (size_t)n * 12;
            if (entry + 12 > data.size())
            {
                return ::testing::AssertionFailure() << "truncated IFD";
            }
            if (get16(bigEndian, &data[entry]) == tag)
            {
                *countp = get32(bigEndian, &data[entry + 4]);
                return ::testing::AssertionSuccess();
            }
        }
        return ::testing::AssertionFailure() << "tag " << tag << " not found";
    }

    uint16_t smallMap_[kSmallCount];
    uint16_t finalMap_[3][kFinalCount];
    uint16_t curve_[kFinalCount];
    MemoryTiff mem_;
    ErrorCapture cap_;
};

TEST_F(ColorMapBitsPerSample, ColorMapCancelledWhenBitsPerSampleGrows)
{
    /* A ColorMap allocated for BitsPerSample=1 must not survive into a
     * directory that says BitsPerSample=8: it is two entries long, and
     * every reader of the tag would take it to be 256. */
    TiffPtr tif = openWrite(kSmallBps, PHOTOMETRIC_PALETTE);
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COLORMAP, smallMap_, smallMap_,
                           smallMap_),
              1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, kFinalBps), 1);
    const uint16_t *r = nullptr;
    const uint16_t *g = nullptr;
    const uint16_t *b = nullptr;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_COLORMAP, &r, &g, &b), 0)
        << "a " << kSmallCount
        << "-entry ColorMap survived a BitsPerSample change";
    /* The cancellation is announced with a warning. */
    EXPECT_EQ(cap_.warnings().size(), 1u);
    EXPECT_TRUE(cap_.errors().empty());
}

TEST_F(ColorMapBitsPerSample, TransferFunctionCancelledWhenBitsPerSampleGrows)
{
    TiffPtr tif = openWrite(kSmallBps, PHOTOMETRIC_MINISBLACK);
    ASSERT_NE(tif, nullptr);
    /* SamplesPerPixel is 1, so a single curve is consumed. */
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_TRANSFERFUNCTION, curve_), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, kFinalBps), 1);
    /* TIFFGetField() consumes three pointers for TIFFTAG_TRANSFERFUNCTION
     * whatever SamplesPerPixel is, so three have to be supplied. */
    const uint16_t *tf0 = nullptr;
    const uint16_t *tf1 = nullptr;
    const uint16_t *tf2 = nullptr;
    EXPECT_EQ(
        TIFFGetField(tif.get(), TIFFTAG_TRANSFERFUNCTION, &tf0, &tf1, &tf2), 0)
        << "a " << kSmallCount
        << "-entry TransferFunction survived a BitsPerSample change";
    EXPECT_EQ(cap_.warnings().size(), 1u);
    EXPECT_TRUE(cap_.errors().empty());
}

TEST_F(ColorMapBitsPerSample, IncompleteColorMapIsRefused)
{
    /* A ColorMap is three planes.  A missing one has to be refused when
     * the tag is set, not dereferenced when the directory is written. */
    TiffPtr tif = openWrite(kFinalBps, PHOTOMETRIC_PALETTE);
    ASSERT_NE(tif, nullptr);
    const int ret = TIFFSetField(tif.get(), TIFFTAG_COLORMAP, finalMap_[0],
                                 finalMap_[1], (uint16_t *)NULL);
    if (ret)
    {
        /* Keep TIFFClose() from writing the directory, which is where the
         * missing plane would be dereferenced. */
        TIFFUnsetField(tif.get(), TIFFTAG_COLORMAP);
    }
    EXPECT_EQ(ret, 0) << "ColorMap with a missing plane was accepted";
    EXPECT_EQ(cap_.errors().size(), 1u);
}

TEST_F(ColorMapBitsPerSample, ColorMapSurvivesNarrowing)
{
    /* A 256-entry ColorMap is more than BitsPerSample=4 needs; cancelling
     * it would write a Palette image with no ColorMap, so the planes stay
     * and only the recorded length follows. */
    TiffPtr tif = openWrite(kFinalBps, PHOTOMETRIC_PALETTE);
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COLORMAP, finalMap_[0],
                           finalMap_[1], finalMap_[2]),
              1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, kNarrowBps), 1);
    const uint16_t *r = nullptr;
    const uint16_t *g = nullptr;
    const uint16_t *b = nullptr;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_COLORMAP, &r, &g, &b), 1)
        << "the ColorMap did not survive narrowing BitsPerSample";
    EXPECT_EQ(r[1], finalMap_[0][1]);
    EXPECT_EQ(g[1], finalMap_[1][1]);
    EXPECT_EQ(b[1], finalMap_[2][1]);
    EXPECT_TRUE(cap_.warnings().empty());
    EXPECT_TRUE(cap_.errors().empty());
}

TEST_F(ColorMapBitsPerSample, ColorMapRestoredByWidening)
{
    /* Narrowing only shortens the recorded length; the 256 entries are
     * still there, so widening back to 8 must restore the whole original
     * map rather than cancel it. */
    TiffPtr tif = openWrite(kFinalBps, PHOTOMETRIC_PALETTE);
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COLORMAP, finalMap_[0],
                           finalMap_[1], finalMap_[2]),
              1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, kNarrowBps), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, kFinalBps), 1);
    const uint16_t *cm[3] = {nullptr, nullptr, nullptr};
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_COLORMAP, &cm[0], &cm[1], &cm[2]),
              1)
        << "the ColorMap did not survive narrowing and widening back";
    for (int i = 0; i < 3; i++)
    {
        for (int l = 0; l < kFinalCount; l++)
        {
            ASSERT_EQ(cm[i][l], finalMap_[i][l])
                << "plane " << i << " entry " << l;
        }
    }
    EXPECT_TRUE(cap_.warnings().empty());
    EXPECT_TRUE(cap_.errors().empty());
}

TEST_F(ColorMapBitsPerSample, NarrowedColorMapOnDisk)
{
    /* A ColorMap narrowed from BitsPerSample=8 to 4 has to be written with
     * the 3*16 entries that BitsPerSample=4 calls for, so that reading the
     * file back sees a ColorMap consistent with the directory. */
    {
        TiffPtr tif = openWrite(kFinalBps, PHOTOMETRIC_PALETTE);
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COLORMAP, finalMap_[0],
                               finalMap_[1], finalMap_[2]),
                  1);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_BITSPERSAMPLE, kNarrowBps),
                  1);
        ASSERT_NO_FATAL_FAILURE(writeZeroScanlines(tif.get()));
    }
    EXPECT_TRUE(cap_.warnings().empty());
    {
        /* Opening reads the first directory, so any complaint about the
         * ColorMap would be captured here. */
        ErrorCapture reopenCap;
        TiffPtr tif = adopt(mem_.open("r", reopenCap.options()));
        ASSERT_NE(tif, nullptr);
        EXPECT_TRUE(reopenCap.warnings().empty())
            << "warnings reading back a narrowed ColorMap";
        EXPECT_TRUE(reopenCap.errors().empty());
    }
    uint32_t count = 0;
    ASSERT_TRUE(firstIfdTagCount(mem_.data(), TIFFTAG_COLORMAP, &count));
    EXPECT_EQ(count, (uint32_t)(3 * kNarrowCount));
}

TEST_F(ColorMapBitsPerSample, IncompleteTransferFunctionIsRefused)
{
    /* A TransferFunction with a missing curve has to be refused before
     * anything is installed, so that the curves the caller set earlier are
     * still there afterwards. */
    TiffPtr tif = openWrite(kFinalBps, PHOTOMETRIC_RGB);
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_SAMPLESPERPIXEL, 3), 1);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_TRANSFERFUNCTION, curve_, curve_,
                           curve_),
              1);
    const int ret = TIFFSetField(tif.get(), TIFFTAG_TRANSFERFUNCTION, curve_,
                                 curve_, (uint16_t *)NULL);
    if (ret)
    {
        TIFFUnsetField(tif.get(), TIFFTAG_TRANSFERFUNCTION);
    }
    EXPECT_EQ(ret, 0) << "TransferFunction with a missing curve was accepted";
    EXPECT_EQ(cap_.errors().size(), 1u);
    const uint16_t *r = nullptr;
    const uint16_t *g = nullptr;
    const uint16_t *b = nullptr;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_TRANSFERFUNCTION, &r, &g, &b), 1)
        << "a refused TransferFunction cancelled the installed curves";
    EXPECT_NE(r, nullptr);
    EXPECT_NE(g, nullptr);
    EXPECT_NE(b, nullptr);
}

TEST_F(ColorMapBitsPerSample, ColorMapRoundTrip)
{
    /* The ordinary case still has to work end to end. */
    {
        TiffPtr tif = openWrite(kFinalBps, PHOTOMETRIC_PALETTE);
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_COLORMAP, finalMap_[0],
                               finalMap_[1], finalMap_[2]),
                  1);
        ASSERT_NO_FATAL_FAILURE(writeZeroScanlines(tif.get()));
    }
    TiffPtr tif = adopt(mem_.open("r", cap_.options()));
    ASSERT_NE(tif, nullptr);
    const uint16_t *cm[3] = {nullptr, nullptr, nullptr};
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_COLORMAP, &cm[0], &cm[1], &cm[2]),
              1);
    for (int i = 0; i < 3; i++)
    {
        for (int l = 0; l < kFinalCount; l++)
        {
            ASSERT_EQ(cm[i][l], finalMap_[i][l])
                << "plane " << i << " entry " << l;
        }
    }
    EXPECT_TRUE(cap_.errors().empty());
    EXPECT_TRUE(cap_.warnings().empty());
}

} // namespace

/* ===================================================================== */
/* ported from test/test_dir_alloc_failure.c                             */
/*                                                                       */
/* Deterministic allocation-failure, callback-consistency and edge-case  */
/* tests for the directory array tags ExtraSamples, Matteing, SubIFD,    */
/* ReferenceBlackWhite, InkNames, SMinSampleValue and SMaxSampleValue.   */
/*                                                                       */
/* For these tags, a failed or rejected TIFFSetField() must leave the    */
/* previous value installed, and every warning or error callback must    */
/* see a directory whose pointers and counts agree.  The sweeps exercise */
/* allocation failures in the setters and in TIFFReadDirectory() at      */
/* sampled cumulated memory limits, and every handle must close with     */
/* nothing left charged (no TIFFCleanup() diagnostic).  The helpers      */
/* report the first violation on stderr and return 0.                    */
/* ===================================================================== */

namespace
{
int float_eq(float a, float b)
{
    float d = a - b;
    return (d >= -1e-6f && d <= 1e-6f);
}

int double_eq(double a, double b)
{
    double d = a - b;
    return (d >= -1e-9 && d <= 1e-9);
}

typedef struct
{
    FILE *sink;
    int in_callback;
    int persample_multi;
    int violations;
    int errors_seen;
    int warnings_seen;
    /* TIFFCleanup() accounting diagnostics, recorded without inspecting the
     * handle (its field table is already freed) and checked after close or
     * a failed open. */
    int cleanup_errors;
    /* ExtraSamples expected inside the auto-extension warning of
     * TIFFReadDirectory(): the total count, and the explicit prefix. */
    uint16_t expect_extra;
    uint16_t explicit_extra;
    const uint16_t *explicit_values;
    int extension_warnings;
    int extension_violations;
} CallbackCtx;

int check_directory_invariants(TIFF *tif, FILE *sink, int persample_multi);

int inspect_in_callback(TIFF *tif, void *user_data, int is_warning)
{
    CallbackCtx *ctx = (CallbackCtx *)user_data;
    if (!ctx)
    {
        return 1;
    }
    if (is_warning)
    {
        ctx->warnings_seen++;
    }
    else
    {
        ctx->errors_seen++;
    }
    if (tif != NULL && !ctx->in_callback)
    {
        ctx->in_callback = 1;
        if (!check_directory_invariants(tif, ctx->sink, ctx->persample_multi))
        {
            ctx->violations++;
        }
        ctx->in_callback = 0;
    }
    return 1;
}

int err_handler(TIFF *tif, void *user_data, const char *module, const char *fmt,
                va_list ap)
{
    (void)fmt;
    (void)ap;
    if (module != NULL && strcmp(module, "TIFFCleanup") == 0)
    {
        CallbackCtx *ctx = (CallbackCtx *)user_data;
        if (ctx)
        {
            ctx->cleanup_errors++;
        }
        return 1;
    }
    return inspect_in_callback(tif, user_data, 0);
}

/* Inside the ExtraSamples auto-extension warning, the extended array must
 * already be installed: the expected count, the explicit prefix preserved
 * and an inferred EXTRASAMPLE_UNSPECIFIED tail. */
void check_extension_warning(TIFF *tif, CallbackCtx *ctx)
{
    uint16_t c16 = 0;
    const uint16_t *u16p = NULL;
    int ok;

    ctx->extension_warnings++;
    ok = TIFFGetFieldDefaulted(tif, TIFFTAG_EXTRASAMPLES, &c16, &u16p) &&
         c16 == ctx->expect_extra && u16p != NULL;
    for (uint16_t i = 0; ok && i < c16; i++)
    {
        const uint16_t want = i < ctx->explicit_extra
                                  ? ctx->explicit_values[i]
                                  : (uint16_t)EXTRASAMPLE_UNSPECIFIED;
        if (u16p[i] != want)
        {
            ok = 0;
        }
    }
    if (!ok)
    {
        fprintf(stderr,
                "FAIL: ExtraSamples not extended inside the warning "
                "(count=%u, expected %u)\n",
                c16, ctx->expect_extra);
        ctx->extension_violations++;
    }
}

int warn_handler(TIFF *tif, void *user_data, const char *module,
                 const char *fmt, va_list ap)
{
    CallbackCtx *ctx = (CallbackCtx *)user_data;
    (void)module;
    (void)ap;
    if (ctx != NULL && tif != NULL && ctx->expect_extra > 0 && fmt != NULL &&
        strstr(fmt, "Defining non-color channels as ExtraSamples") != NULL)
    {
        check_extension_warning(tif, ctx);
    }
    return inspect_in_callback(tif, user_data, 1);
}

TIFF *open_mem(MemoryTiff *mf, const char *mode, tmsize_t cum_limit,
               CallbackCtx *ctx)
{
    TIFFOpenOptions *opts = TIFFOpenOptionsAlloc();
    TIFF *tif;
    if (!opts)
    {
        return NULL;
    }
    if (cum_limit > 0)
    {
        TIFFOpenOptionsSetMaxCumulatedMemAlloc(opts, cum_limit);
    }
    TIFFOpenOptionsSetErrorHandlerExtR(opts, err_handler, ctx);
    TIFFOpenOptionsSetWarningHandlerExtR(opts, warn_handler, ctx);
    tif = mf->open(mode, opts);
    TIFFOpenOptionsFree(opts);
    return tif;
}

/*
 * Exercise every directory getter and TIFFPrintDirectory() on the current
 * handle, verifying strict pointer/count postconditions both inside callbacks
 * and after API return.
 */
int check_directory_invariants(TIFF *tif, FILE *sink, int persample_multi)
{
    uint16_t count16 = 0;
    const uint16_t *u16p = NULL;
    const uint64_t *u64p = NULL;
    const float *fp = NULL;
    const char *cp = NULL;
    double dval = 0.0;
    double *dp = NULL;

    if (TIFFGetField(tif, TIFFTAG_EXTRASAMPLES, &count16, &u16p))
    {
        if (count16 > 0 && u16p == NULL)
        {
            fprintf(stderr, "FAIL: ExtraSamples count=%u but pointer is NULL\n",
                    count16);
            return 0;
        }
        for (uint16_t i = 0; i < count16; i++)
        {
            if (u16p[i] > EXTRASAMPLE_UNASSALPHA)
            {
                fprintf(stderr, "FAIL: ExtraSamples[%u]=%u out of range\n", i,
                        u16p[i]);
                return 0;
            }
        }
    }

    if (TIFFGetField(tif, TIFFTAG_SUBIFD, &count16, &u64p))
    {
        if (count16 == 0 || u64p == NULL)
        {
            fprintf(stderr, "FAIL: SubIFD field set with count=%u ptr=%p\n",
                    count16, (const void *)u64p);
            return 0;
        }
        uint64_t sum = 0;
        for (uint16_t i = 0; i < count16; i++)
        {
            sum ^= u64p[i];
        }
        (void)sum;
    }

    if (TIFFGetField(tif, TIFFTAG_REFERENCEBLACKWHITE, &fp))
    {
        if (fp == NULL)
        {
            fprintf(stderr, "FAIL: ReferenceBlackWhite set but NULL\n");
            return 0;
        }
        float acc = 0.0f;
        for (int i = 0; i < 6; i++)
        {
            acc += fp[i];
        }
        (void)acc;
    }

    if (TIFFGetField(tif, TIFFTAG_INKNAMES, &cp))
    {
        if (cp == NULL)
        {
            fprintf(stderr, "FAIL: InkNames set but NULL\n");
            return 0;
        }
        if (strlen(cp) == 0)
        {
            fprintf(stderr, "FAIL: InkNames set to empty leading ink\n");
            return 0;
        }
    }

    if (persample_multi)
    {
        if (TIFFGetField(tif, TIFFTAG_SMINSAMPLEVALUE, &dp))
        {
            if (dp == NULL)
            {
                fprintf(stderr, "FAIL: SMinSampleValue multi set but NULL\n");
                return 0;
            }
            (void)dp[0];
        }
        if (TIFFGetField(tif, TIFFTAG_SMAXSAMPLEVALUE, &dp))
        {
            if (dp == NULL)
            {
                fprintf(stderr, "FAIL: SMaxSampleValue multi set but NULL\n");
                return 0;
            }
            (void)dp[0];
        }
    }
    else
    {
        if (TIFFGetField(tif, TIFFTAG_SMINSAMPLEVALUE, &dval))
        {
            (void)dval;
        }
        if (TIFFGetField(tif, TIFFTAG_SMAXSAMPLEVALUE, &dval))
        {
            (void)dval;
        }
    }

    if (sink != NULL)
    {
        rewind(sink);
        TIFFPrintDirectory(tif, sink, TIFFPRINT_NONE);
    }
    return 1;
}

int test_null_and_edge_inputs(FILE *sink)
{
    MemoryTiff mf;
    CallbackCtx ctx;
    TIFF *tif;
    uint16_t c16 = 0;
    const uint16_t *u16p = NULL;
    const uint64_t *u64p = NULL;
    const float *fp = NULL;
    const char *cp = NULL;
    uint16_t es_ok[2] = {EXTRASAMPLE_ASSOCALPHA, EXTRASAMPLE_UNASSALPHA};
    uint16_t es_corel[1] = {999};
    uint64_t sub_ok[2] = {128, 256};
    float rbw_ok[6] = {0.0f, 255.0f, 0.0f, 255.0f, 0.0f, 255.0f};
    char inks_ok[] = "Cyan\0Magenta";
    uint16_t tf_curve[256];
    uint8_t row[16];

    memset(&ctx, 0, sizeof(ctx));
    ctx.sink = sink;
    memset(row, 0x22, sizeof(row));
    for (int i = 0; i < 256; i++)
    {
        tf_curve[i] = (uint16_t)(i * 257);
    }

    tif = open_mem(&mf, "w", 0, &ctx);
    if (!tif)
    {
        return 0;
    }

    if (!TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 4) ||
        !TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1) ||
        !TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8) ||
        !TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 4) ||
        !TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB) ||
        !TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) ||
        !TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1))
    {
        TIFFClose(tif);
        return 0;
    }

    /* NULL inputs must fail without setting field bits or crashing. */
    if (TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, 2, (uint16_t *)NULL) != 0 ||
        TIFFSetField(tif, TIFFTAG_SUBIFD, 2, (uint64_t *)NULL) != 0 ||
        TIFFSetField(tif, TIFFTAG_REFERENCEBLACKWHITE, (float *)NULL) != 0 ||
        TIFFSetField(tif, TIFFTAG_INKNAMES, 5, (char *)NULL) != 0)
    {
        fprintf(stderr, "FAIL: NULL input unexpectedly succeeded\n");
        TIFFClose(tif);
        return 0;
    }

    ctx.persample_multi = 1;
    TIFFSetField(tif, TIFFTAG_PERSAMPLE, PERSAMPLE_MULTI);
    if (TIFFSetField(tif, TIFFTAG_SMINSAMPLEVALUE, (double *)NULL) != 0 ||
        TIFFSetField(tif, TIFFTAG_SMAXSAMPLEVALUE, (double *)NULL) != 0)
    {
        fprintf(stderr, "FAIL: NULL SMin/SMax unexpectedly succeeded\n");
        TIFFClose(tif);
        return 0;
    }
    TIFFSetField(tif, TIFFTAG_PERSAMPLE, PERSAMPLE_MERGED);
    ctx.persample_multi = 0;

    /* Install valid values, then verify NULL replacements preserve them. */
    if (!TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, 2, es_ok) ||
        !TIFFSetField(tif, TIFFTAG_SUBIFD, 2, sub_ok) ||
        !TIFFSetField(tif, TIFFTAG_REFERENCEBLACKWHITE, rbw_ok) ||
        !TIFFSetField(tif, TIFFTAG_INKNAMES, (uint16_t)sizeof(inks_ok),
                      inks_ok))
    {
        fprintf(stderr, "FAIL: valid baseline TIFFSetField failed\n");
        TIFFClose(tif);
        return 0;
    }

    if (TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, 1, (uint16_t *)NULL) != 0 ||
        TIFFSetField(tif, TIFFTAG_SUBIFD, 1, (uint64_t *)NULL) != 0 ||
        TIFFSetField(tif, TIFFTAG_REFERENCEBLACKWHITE, (float *)NULL) != 0 ||
        TIFFSetField(tif, TIFFTAG_INKNAMES, 4, (char *)NULL) != 0)
    {
        fprintf(stderr, "FAIL: NULL replacement unexpectedly succeeded\n");
        TIFFClose(tif);
        return 0;
    }

    if (!TIFFGetField(tif, TIFFTAG_EXTRASAMPLES, &c16, &u16p) || c16 != 2 ||
        u16p == NULL || u16p[0] != EXTRASAMPLE_ASSOCALPHA ||
        u16p[1] != EXTRASAMPLE_UNASSALPHA ||
        !TIFFGetField(tif, TIFFTAG_SUBIFD, &c16, &u64p) || c16 != 2 ||
        u64p == NULL || u64p[0] != 128 || u64p[1] != 256 ||
        !TIFFGetField(tif, TIFFTAG_REFERENCEBLACKWHITE, &fp) || fp == NULL ||
        !float_eq(fp[1], 255.0f) || !TIFFGetField(tif, TIFFTAG_INKNAMES, &cp) ||
        cp == NULL || strcmp(cp, "Cyan") != 0)
    {
        fprintf(stderr, "FAIL: prior values lost after NULL replacement\n");
        TIFFClose(tif);
        return 0;
    }

    /* Corel 999 must normalize inside libtiff without mutating caller input. */
    if (!TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, 1, es_corel) ||
        es_corel[0] != 999 ||
        !TIFFGetField(tif, TIFFTAG_EXTRASAMPLES, &c16, &u16p) || c16 != 1 ||
        u16p == NULL || u16p[0] != EXTRASAMPLE_UNASSALPHA)
    {
        fprintf(stderr, "FAIL: Corel 999 normalization check failed\n");
        TIFFClose(tif);
        return 0;
    }

    /* MATTEING changing extra samples from 3 -> 1 must cancel 1-curve
     * TransferFunction cleanly while warning callback sees consistent state. */
    {
        uint16_t es3[3] = {EXTRASAMPLE_UNSPECIFIED, EXTRASAMPLE_UNSPECIFIED,
                           EXTRASAMPLE_UNSPECIFIED};
        const uint16_t *tf_out[3] = {NULL, NULL, NULL};
        if (!TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, 3, es3) ||
            !TIFFSetField(tif, TIFFTAG_TRANSFERFUNCTION, tf_curve) ||
            !TIFFSetField(tif, TIFFTAG_MATTEING, 1))
        {
            fprintf(stderr, "FAIL: MATTEING TransferFunction setup failed\n");
            TIFFClose(tif);
            return 0;
        }
        if (TIFFGetField(tif, TIFFTAG_TRANSFERFUNCTION, &tf_out[0], &tf_out[1],
                         &tf_out[2]) != 0)
        {
            fprintf(stderr,
                    "FAIL: MATTEING left incompatible TransferFunction set\n");
            TIFFClose(tif);
            return 0;
        }
        if (!TIFFGetField(tif, TIFFTAG_EXTRASAMPLES, &c16, &u16p) || c16 != 1 ||
            u16p == NULL || u16p[0] != EXTRASAMPLE_ASSOCALPHA)
        {
            fprintf(stderr, "FAIL: MATTEING did not install ExtraSamples=1\n");
            TIFFClose(tif);
            return 0;
        }
    }

    /* Zero-count SubIFD must cleanly unset FIELD_SUBIFD so directory writes. */
    if (!TIFFSetField(tif, TIFFTAG_SUBIFD, 0, (uint64_t *)NULL) ||
        TIFFGetField(tif, TIFFTAG_SUBIFD, &c16, &u64p) != 0)
    {
        fprintf(stderr, "FAIL: zero-count SubIFD did not unset field\n");
        TIFFClose(tif);
        return 0;
    }

    if (TIFFWriteScanline(tif, row, 0, 0) != 1 || !TIFFWriteDirectory(tif))
    {
        fprintf(stderr,
                "FAIL: TIFFWriteDirectory failed after zero-count SubIFD\n");
        TIFFClose(tif);
        return 0;
    }

    TIFFClose(tif);

    if (ctx.violations != 0 || ctx.cleanup_errors != 0)
    {
        fprintf(stderr,
                "FAIL: %d callback invariant violation(s), %d cleanup "
                "diagnostic(s)\n",
                ctx.violations, ctx.cleanup_errors);
        return 0;
    }
    return 1;
}

int test_single_tag_sweep(int tag_case, const char *label, FILE *sink)
{
    uint16_t es1[2] = {EXTRASAMPLE_ASSOCALPHA, EXTRASAMPLE_UNASSALPHA};
    uint16_t es2[4] = {EXTRASAMPLE_ASSOCALPHA, EXTRASAMPLE_UNASSALPHA,
                       EXTRASAMPLE_UNSPECIFIED, EXTRASAMPLE_UNSPECIFIED};
    uint64_t sub1[2] = {100, 200};
    uint64_t sub2[4] = {300, 400, 500, 600};
    float rbw1[6] = {0.0f, 100.0f, 0.0f, 100.0f, 0.0f, 100.0f};
    float rbw2[6] = {1.0f, 200.0f, 1.0f, 200.0f, 1.0f, 200.0f};
    char inks1[] = "Cyan\0Magenta";
    char inks2[] = "Cyan\0Magenta\0Yellow\0Black\0Spot1\0Spot2";
    double smin1[6] = {1.0, 2.0, 3.0, 4.0, 5.0, 6.0};
    double smin2[6] = {10.0, 20.0, 30.0, 40.0, 50.0, 60.0};
    double smax1[6] = {100.0, 101.0, 102.0, 103.0, 104.0, 105.0};
    double smax2[6] = {200.0, 201.0, 202.0, 203.0, 204.0, 205.0};
    char pad_software[4096];
    int first_failed = 0;
    int replace_failed = 0;
    int full_ok = 0;

    memset(pad_software, 'P', sizeof(pad_software) - 1);
    pad_software[sizeof(pad_software) - 1] = '\0';

    /* Pushing live usage above TIFFClientOpenExt's transient peak via
     * TIFFTAG_SOFTWARE ensures even 2-byte and 24-byte tag allocations hit
     * both initial OOM and replacement OOM deterministically. */
    for (tmsize_t limit = 4096; limit <= 20480; limit += 2)
    {
        MemoryTiff mf;
        CallbackCtx ctx;
        TIFF *tif;
        uint16_t c16 = 0;
        const uint16_t *u16p = NULL;
        const uint64_t *u64p = NULL;
        const float *fp = NULL;
        const char *inkp = NULL;
        uint16_t ninks = 0;
        double dval = 0.0;
        /* The per-sample getters store a double *; the values are only
         * read. */
        double *dp = nullptr;
        int t1 = 0, t2 = 0;

        memset(&ctx, 0, sizeof(ctx));
        ctx.sink = sink;
        tif = open_mem(&mf, "w", limit, &ctx);
        if (!tif)
        {
            if (ctx.violations != 0 || ctx.cleanup_errors != 0)
            {
                fprintf(stderr,
                        "FAIL %s limit=%ld: callback violation or cleanup "
                        "diagnostic on failed open\n",
                        label, (long)limit);
                return 0;
            }
            continue;
        }

        if (!TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 4) ||
            !TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1) ||
            !TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8) ||
            !TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 6) ||
            !TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB) ||
            !TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) ||
            !TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1) ||
            !TIFFSetField(tif, TIFFTAG_SOFTWARE, pad_software))
        {
            TIFFClose(tif);
            if (ctx.violations != 0 || ctx.cleanup_errors != 0)
            {
                fprintf(stderr,
                        "FAIL %s limit=%ld: callback violation or cleanup "
                        "diagnostic after failed setup\n",
                        label, (long)limit);
                return 0;
            }
            continue;
        }

        switch (tag_case)
        {
            case 0: /* ExtraSamples */
                t1 = TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, 2, es1);
                if (!t1)
                {
                    first_failed++;
                    if (TIFFGetField(tif, TIFFTAG_EXTRASAMPLES, &c16, &u16p))
                    {
                        fprintf(stderr, "FAIL %s: set after initial OOM\n",
                                label);
                        TIFFClose(tif);
                        return 0;
                    }
                }
                else
                {
                    t2 = TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, 4, es2);
                    if (!t2)
                    {
                        replace_failed++;
                        if (!TIFFGetField(tif, TIFFTAG_EXTRASAMPLES, &c16,
                                          &u16p) ||
                            c16 != 2 || u16p == NULL ||
                            u16p[0] != EXTRASAMPLE_ASSOCALPHA ||
                            u16p[1] != EXTRASAMPLE_UNASSALPHA)
                        {
                            fprintf(stderr, "FAIL %s: prior value lost\n",
                                    label);
                            TIFFClose(tif);
                            return 0;
                        }
                    }
                }
                break;
            case 1: /* Matteing */
                t1 = TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, 2, es1);
                if (!t1)
                {
                    first_failed++;
                }
                else
                {
                    /* Replace 2-entry ExtraSamples with Matteing=1 (1 entry).
                     * Stage-before-free needs 2 extra bytes while old is live.
                     */
                    t2 = TIFFSetField(tif, TIFFTAG_MATTEING, 1);
                    if (!t2)
                    {
                        replace_failed++;
                        if (!TIFFGetField(tif, TIFFTAG_EXTRASAMPLES, &c16,
                                          &u16p) ||
                            c16 != 2 || u16p == NULL ||
                            u16p[0] != EXTRASAMPLE_ASSOCALPHA ||
                            u16p[1] != EXTRASAMPLE_UNASSALPHA)
                        {
                            fprintf(stderr, "FAIL %s: prior value lost\n",
                                    label);
                            TIFFClose(tif);
                            return 0;
                        }
                    }
                }
                break;
            case 2: /* SubIFD */
                t1 = TIFFSetField(tif, TIFFTAG_SUBIFD, 2, sub1);
                if (!t1)
                {
                    first_failed++;
                    if (TIFFGetField(tif, TIFFTAG_SUBIFD, &c16, &u64p))
                    {
                        fprintf(stderr, "FAIL %s: set after initial OOM\n",
                                label);
                        TIFFClose(tif);
                        return 0;
                    }
                }
                else
                {
                    t2 = TIFFSetField(tif, TIFFTAG_SUBIFD, 4, sub2);
                    if (!t2)
                    {
                        replace_failed++;
                        if (!TIFFGetField(tif, TIFFTAG_SUBIFD, &c16, &u64p) ||
                            c16 != 2 || u64p == NULL || u64p[0] != 100 ||
                            u64p[1] != 200)
                        {
                            fprintf(stderr, "FAIL %s: prior value lost\n",
                                    label);
                            TIFFClose(tif);
                            return 0;
                        }
                    }
                }
                break;
            case 3: /* ReferenceBlackWhite */
                t1 = TIFFSetField(tif, TIFFTAG_REFERENCEBLACKWHITE, rbw1);
                if (!t1)
                {
                    first_failed++;
                    if (TIFFGetField(tif, TIFFTAG_REFERENCEBLACKWHITE, &fp))
                    {
                        fprintf(stderr, "FAIL %s: set after initial OOM\n",
                                label);
                        TIFFClose(tif);
                        return 0;
                    }
                }
                else
                {
                    t2 = TIFFSetField(tif, TIFFTAG_REFERENCEBLACKWHITE, rbw2);
                    if (!t2)
                    {
                        replace_failed++;
                        if (!TIFFGetField(tif, TIFFTAG_REFERENCEBLACKWHITE,
                                          &fp) ||
                            fp == NULL || !float_eq(fp[1], 100.0f))
                        {
                            fprintf(stderr, "FAIL %s: prior value lost\n",
                                    label);
                            TIFFClose(tif);
                            return 0;
                        }
                    }
                }
                break;
            case 4: /* InkNames */
                t1 = TIFFSetField(tif, TIFFTAG_INKNAMES,
                                  (uint16_t)sizeof(inks1), inks1);
                if (!t1)
                {
                    first_failed++;
                    if (TIFFGetField(tif, TIFFTAG_INKNAMES, &inkp))
                    {
                        fprintf(stderr, "FAIL %s: set after initial OOM\n",
                                label);
                        TIFFClose(tif);
                        return 0;
                    }
                }
                else
                {
                    t2 = TIFFSetField(tif, TIFFTAG_INKNAMES,
                                      (uint16_t)sizeof(inks2), inks2);
                    if (!t2)
                    {
                        replace_failed++;
                        if (!TIFFGetField(tif, TIFFTAG_INKNAMES, &inkp) ||
                            inkp == NULL || strcmp(inkp, "Cyan") != 0 ||
                            !TIFFGetField(tif, TIFFTAG_NUMBEROFINKS, &ninks) ||
                            ninks != 2)
                        {
                            fprintf(stderr, "FAIL %s: prior value lost\n",
                                    label);
                            TIFFClose(tif);
                            return 0;
                        }
                    }
                }
                break;
            case 5: /* SMinSampleValue scalar */
                t1 = TIFFSetField(tif, TIFFTAG_SMINSAMPLEVALUE, 1.0);
                if (!t1)
                {
                    first_failed++;
                    if (TIFFGetField(tif, TIFFTAG_SMINSAMPLEVALUE, &dval))
                    {
                        fprintf(stderr, "FAIL %s: set after initial OOM\n",
                                label);
                        TIFFClose(tif);
                        return 0;
                    }
                }
                else
                {
                    t2 = TIFFSetField(tif, TIFFTAG_SMINSAMPLEVALUE, 2.0);
                    if (!t2)
                    {
                        replace_failed++;
                        if (!TIFFGetField(tif, TIFFTAG_SMINSAMPLEVALUE,
                                          &dval) ||
                            !double_eq(dval, 1.0))
                        {
                            fprintf(stderr, "FAIL %s: prior value lost\n",
                                    label);
                            TIFFClose(tif);
                            return 0;
                        }
                    }
                }
                break;
            case 6: /* SMaxSampleValue scalar */
                t1 = TIFFSetField(tif, TIFFTAG_SMAXSAMPLEVALUE, 250.0);
                if (!t1)
                {
                    first_failed++;
                    if (TIFFGetField(tif, TIFFTAG_SMAXSAMPLEVALUE, &dval))
                    {
                        fprintf(stderr, "FAIL %s: set after initial OOM\n",
                                label);
                        TIFFClose(tif);
                        return 0;
                    }
                }
                else
                {
                    t2 = TIFFSetField(tif, TIFFTAG_SMAXSAMPLEVALUE, 251.0);
                    if (!t2)
                    {
                        replace_failed++;
                        if (!TIFFGetField(tif, TIFFTAG_SMAXSAMPLEVALUE,
                                          &dval) ||
                            !double_eq(dval, 250.0))
                        {
                            fprintf(stderr, "FAIL %s: prior value lost\n",
                                    label);
                            TIFFClose(tif);
                            return 0;
                        }
                    }
                }
                break;
            case 7: /* SMinSampleValue PERSAMPLE_MULTI */
                ctx.persample_multi = 1;
                TIFFSetField(tif, TIFFTAG_PERSAMPLE, PERSAMPLE_MULTI);
                t1 = TIFFSetField(tif, TIFFTAG_SMINSAMPLEVALUE, smin1);
                if (!t1)
                {
                    first_failed++;
                    if (TIFFGetField(tif, TIFFTAG_SMINSAMPLEVALUE, &dp))
                    {
                        fprintf(stderr, "FAIL %s: set after initial OOM\n",
                                label);
                        TIFFClose(tif);
                        return 0;
                    }
                }
                else
                {
                    t2 = TIFFSetField(tif, TIFFTAG_SMINSAMPLEVALUE, smin2);
                    if (!t2)
                    {
                        replace_failed++;
                        if (!TIFFGetField(tif, TIFFTAG_SMINSAMPLEVALUE, &dp) ||
                            dp == NULL || !double_eq(dp[0], 1.0) ||
                            !double_eq(dp[5], 6.0))
                        {
                            fprintf(stderr, "FAIL %s: prior value lost\n",
                                    label);
                            TIFFClose(tif);
                            return 0;
                        }
                    }
                }
                TIFFSetField(tif, TIFFTAG_PERSAMPLE, PERSAMPLE_MERGED);
                ctx.persample_multi = 0;
                break;
            case 8: /* SMaxSampleValue PERSAMPLE_MULTI */
                ctx.persample_multi = 1;
                TIFFSetField(tif, TIFFTAG_PERSAMPLE, PERSAMPLE_MULTI);
                t1 = TIFFSetField(tif, TIFFTAG_SMAXSAMPLEVALUE, smax1);
                if (!t1)
                {
                    first_failed++;
                    if (TIFFGetField(tif, TIFFTAG_SMAXSAMPLEVALUE, &dp))
                    {
                        fprintf(stderr, "FAIL %s: set after initial OOM\n",
                                label);
                        TIFFClose(tif);
                        return 0;
                    }
                }
                else
                {
                    t2 = TIFFSetField(tif, TIFFTAG_SMAXSAMPLEVALUE, smax2);
                    if (!t2)
                    {
                        replace_failed++;
                        if (!TIFFGetField(tif, TIFFTAG_SMAXSAMPLEVALUE, &dp) ||
                            dp == NULL || !double_eq(dp[0], 100.0) ||
                            !double_eq(dp[5], 105.0))
                        {
                            fprintf(stderr, "FAIL %s: prior value lost\n",
                                    label);
                            TIFFClose(tif);
                            return 0;
                        }
                    }
                }
                TIFFSetField(tif, TIFFTAG_PERSAMPLE, PERSAMPLE_MERGED);
                ctx.persample_multi = 0;
                break;
            default:
                break;
        }

        if (!check_directory_invariants(tif, sink, 0) || ctx.violations != 0)
        {
            fprintf(stderr, "FAIL %s limit=%ld: invariant/callback violation\n",
                    label, (long)limit);
            TIFFClose(tif);
            return 0;
        }
        {
            int wd_ok = TIFFWriteDirectory(tif);
            if (!check_directory_invariants(tif, sink, 0) ||
                ctx.violations != 0)
            {
                fprintf(stderr,
                        "FAIL %s limit=%ld: post-write invariant violation\n",
                        label, (long)limit);
                TIFFClose(tif);
                return 0;
            }
            if (t1 && t2 && wd_ok)
            {
                full_ok = 1;
            }
        }
        TIFFClose(tif);
        if (ctx.violations != 0 || ctx.cleanup_errors != 0)
        {
            fprintf(stderr,
                    "FAIL %s limit=%ld: callback violation or cleanup "
                    "diagnostic\n",
                    label, (long)limit);
            return 0;
        }
        if (full_ok)
        {
            break;
        }
    }

    if (!full_ok || first_failed == 0 || replace_failed == 0)
    {
        fprintf(stderr,
                "FAIL %s sweep coverage: ok=%d first_fail=%d replace_fail=%d\n",
                label, full_ok, first_failed, replace_failed);
        return 0;
    }
    return 1;
}

int test_setfield_sweep(FILE *sink)
{
    static const char *const labels[] = {"ExtraSamples",
                                         "Matteing",
                                         "SubIFD",
                                         "ReferenceBlackWhite",
                                         "InkNames",
                                         "SMinSampleValue(scalar)",
                                         "SMaxSampleValue(scalar)",
                                         "SMinSampleValue(multi)",
                                         "SMaxSampleValue(multi)"};
    for (int i = 0; i < 9; i++)
    {
        if (!test_single_tag_sweep(i, labels[i], sink))
        {
            return 0;
        }
    }
    return 1;
}

/* The explicit ExtraSamples values written by build_read_fixture(). */
const uint16_t kFixtureExtraSamples[4] = {
    EXTRASAMPLE_ASSOCALPHA, EXTRASAMPLE_UNASSALPHA, EXTRASAMPLE_UNSPECIFIED,
    EXTRASAMPLE_UNSPECIFIED};

int build_read_fixture(MemoryTiff *mf, uint16_t spp, uint16_t n_extra,
                       int two_ifds)
{
    TIFF *tif;
    uint16_t es[4];
    float rbw[6] = {0.0f, 255.0f, 0.0f, 255.0f, 0.0f, 255.0f};
    char inks[] = "Red\0Green\0Blue\0Alpha\0Extra1\0Extra2";
    uint8_t row[4 * 8];

    memcpy(es, kFixtureExtraSamples, sizeof(es));
    memset(row, 0x42, sizeof(row));
    tif = open_mem(mf, "w", 0, NULL);
    if (!tif)
    {
        return 0;
    }

    for (int d = 0; d < (two_ifds ? 2 : 1); d++)
    {
        int ok =
            TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 4) &&
            TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1) &&
            TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8) &&
            TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, spp) &&
            TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB) &&
            TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG) &&
            TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1) &&
            TIFFSetField(tif, TIFFTAG_REFERENCEBLACKWHITE, rbw) &&
            TIFFSetField(tif, TIFFTAG_SMINSAMPLEVALUE, 0.0) &&
            TIFFSetField(tif, TIFFTAG_SMAXSAMPLEVALUE, 255.0) &&
            TIFFSetField(tif, TIFFTAG_INKNAMES, (uint16_t)sizeof(inks), inks);
        if (n_extra > 0)
        {
            ok &= TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, n_extra, es);
        }
        ok &= (TIFFWriteScanline(tif, row, 0, 0) == 1);
        ok &= TIFFWriteDirectory(tif);
        if (!ok)
        {
            TIFFClose(tif);
            return 0;
        }
    }
    TIFFClose(tif);
    return 1;
}

int sweep_read_fixture(const char *label, uint16_t spp, uint16_t n_extra,
                       int two_ifds, FILE *sink)
{
    MemoryTiff mf;
    int succeeded = 0;
    int open_failures = 0;
    int dir1_failures = 0;
    int warnings_checked = 0;
    int extension_warnings = 0;

    if (!build_read_fixture(&mf, spp, n_extra, two_ifds))
    {
        fprintf(stderr, "FAIL: cannot build fixture %s\n", label);
        return 0;
    }

    for (tmsize_t limit = 1; limit <= 16384; limit++)
    {
        CallbackCtx ctx;
        TIFF *tif;

        memset(&ctx, 0, sizeof(ctx));
        ctx.sink = sink;
        ctx.expect_extra = (uint16_t)(spp - 3);
        ctx.explicit_extra = n_extra;
        ctx.explicit_values = kFixtureExtraSamples;
        tif = open_mem(&mf, "r", limit, &ctx);
        extension_warnings += ctx.extension_warnings;
        ctx.extension_warnings = 0;
        if (ctx.extension_violations != 0)
        {
            fprintf(stderr, "FAIL %s limit=%ld: ExtraSamples warning state\n",
                    label, (long)limit);
            if (tif)
            {
                TIFFClose(tif);
            }
            return 0;
        }
        if (!tif)
        {
            open_failures++;
            if (ctx.violations != 0 || ctx.cleanup_errors != 0)
            {
                fprintf(stderr,
                        "FAIL %s limit=%ld: callback violation on failed "
                        "open\n",
                        label, (long)limit);
                return 0;
            }
            continue;
        }
        warnings_checked += ctx.warnings_seen;
        if (!check_directory_invariants(tif, sink, 0) || ctx.violations != 0)
        {
            fprintf(stderr, "FAIL %s limit=%ld: invariant violation\n", label,
                    (long)limit);
            TIFFClose(tif);
            return 0;
        }
        {
            TIFFRGBAImage img;
            char emsg[1024] = "";
            if (TIFFRGBAImageBegin(&img, tif, 0, emsg))
            {
                TIFFRGBAImageEnd(&img);
            }
        }
        int dir1_ok = 1;
        if (two_ifds)
        {
            dir1_ok = TIFFSetDirectory(tif, 1);
            if (!dir1_ok)
            {
                dir1_failures++;
            }
            if (!check_directory_invariants(tif, sink, 0) ||
                ctx.violations != 0)
            {
                fprintf(stderr, "FAIL %s limit=%ld: dir1 invariant violation\n",
                        label, (long)limit);
                TIFFClose(tif);
                return 0;
            }
        }
        if (dir1_ok)
        {
            uint16_t c16 = 0;
            const uint16_t *u16p = NULL;
            const float *fp = NULL;
            const char *inkp = NULL;
            uint16_t expected_extra = (uint16_t)(spp - 3);
            int es_ok =
                TIFFGetFieldDefaulted(tif, TIFFTAG_EXTRASAMPLES, &c16, &u16p) &&
                c16 == expected_extra && u16p != NULL;
            if (es_ok)
            {
                for (uint16_t i = n_extra; i < expected_extra; i++)
                {
                    if (u16p[i] != EXTRASAMPLE_UNSPECIFIED)
                    {
                        es_ok = 0;
                    }
                }
            }
            if (es_ok && TIFFGetField(tif, TIFFTAG_REFERENCEBLACKWHITE, &fp) &&
                fp != NULL && TIFFGetField(tif, TIFFTAG_INKNAMES, &inkp) &&
                inkp != NULL)
            {
                succeeded = 1;
            }
        }
        /* TIFFSetDirectory(1) reads the second directory, which warns in
         * the same way. */
        extension_warnings += ctx.extension_warnings;
        ctx.extension_warnings = 0;
        TIFFClose(tif);
        if (ctx.extension_violations != 0 || ctx.violations != 0 ||
            ctx.cleanup_errors != 0)
        {
            fprintf(stderr,
                    "FAIL %s limit=%ld: ExtraSamples warning state, callback "
                    "violation or cleanup diagnostic\n",
                    label, (long)limit);
            return 0;
        }
        if (succeeded)
        {
            break;
        }
    }
    if (!succeeded || open_failures == 0 || (two_ifds && dir1_failures == 0) ||
        warnings_checked == 0 || extension_warnings == 0)
    {
        fprintf(stderr,
                "FAIL read fixture %s coverage: ok=%d open_fail=%d "
                "dir1_fail=%d warnings=%d extension_warnings=%d\n",
                label, succeeded, open_failures, dir1_failures,
                warnings_checked, extension_warnings);
        return 0;
    }
    return 1;
}

typedef struct
{
    /* Set only around the TIFFSetField(TIFFTAG_INKNAMES) call under test. */
    int armed;
    int seen_diag;
    int getter_ok;
    int do_unset;
} InkCallbackCtx;

int inknames_diag_cb(TIFF *tif, void *user_data, const char *module,
                     const char *fmt, va_list ap)
{
    InkCallbackCtx *ictx = (InkCallbackCtx *)user_data;
    const char *inkp = NULL;
    uint16_t ninks = 0;
    (void)module;
    (void)fmt;
    (void)ap;
    if (ictx && ictx->armed && tif != NULL && !ictx->seen_diag)
    {
        ictx->seen_diag = 1;
        if (TIFFGetField(tif, TIFFTAG_INKNAMES, &inkp) && inkp != NULL &&
            strcmp(inkp, "Cyan") == 0 &&
            TIFFGetField(tif, TIFFTAG_NUMBEROFINKS, &ninks) && ninks == 2)
        {
            ictx->getter_ok = 1;
        }
        if (ictx->do_unset)
        {
            TIFFUnsetField(tif, TIFFTAG_INKNAMES);
        }
    }
    return 1;
}

int test_inknames_first_install_callback(void)
{
    char inks[] = "Cyan\0Magenta";
    for (int do_unset = 0; do_unset <= 1; do_unset++)
    {
        MemoryTiff mf;
        InkCallbackCtx ictx;
        TIFFOpenOptions *opts = TIFFOpenOptionsAlloc();
        TIFF *tif;
        const char *inkp = NULL;

        memset(&ictx, 0, sizeof(ictx));
        ictx.do_unset = do_unset;
        if (!opts)
        {
            return 0;
        }
        TIFFOpenOptionsSetErrorHandlerExtR(opts, inknames_diag_cb, &ictx);
        tif = mf.open("w", opts);
        TIFFOpenOptionsFree(opts);
        if (!tif)
        {
            return 0;
        }

        if (!TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 4) ||
            !TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1) ||
            !TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 8) ||
            !TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 6) ||
            !TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB) ||
            !TIFFSetField(tif, TIFFTAG_NUMBEROFINKS, (uint16_t)6))
        {
            fprintf(stderr, "FAIL: first-install InkNames setup failed\n");
            TIFFClose(tif);
            return 0;
        }
        ictx.armed = 1;
        const int set_ok =
            TIFFSetField(tif, TIFFTAG_INKNAMES, (uint16_t)sizeof(inks), inks);
        ictx.armed = 0;
        if (!set_ok)
        {
            fprintf(stderr, "FAIL: first-install InkNames set failed\n");
            TIFFClose(tif);
            return 0;
        }
        if (!ictx.seen_diag || !ictx.getter_ok)
        {
            fprintf(stderr,
                    "FAIL: InkNames first-install callback visibility "
                    "(seen=%d ok=%d)\n",
                    ictx.seen_diag, ictx.getter_ok);
            TIFFClose(tif);
            return 0;
        }
        if (do_unset && TIFFGetField(tif, TIFFTAG_INKNAMES, &inkp) != 0)
        {
            fprintf(stderr,
                    "FAIL: epilogue re-set FIELD_INKNAMES after callback "
                    "TIFFUnsetField\n");
            TIFFClose(tif);
            return 0;
        }
        TIFFClose(tif);
    }
    return 1;
}

TIFFExtendProc g_prev_extender = NULL;
TIFFVSetMethod g_orig_vsetfield = NULL;
uint32_t g_reject_tag = 0;
int g_reject_hits = 0;

int rejecting_vsetfield(TIFF *tif, uint32_t tag, va_list ap)
{
    if (tag == g_reject_tag)
    {
        g_reject_hits++;
        return 0;
    }
    return g_orig_vsetfield(tif, tag, ap);
}

void rejecting_tag_extender(TIFF *tif)
{
    TIFFTagMethods *methods = TIFFAccessTagMethods(tif);
    g_orig_vsetfield = methods->vsetfield;
    methods->vsetfield = rejecting_vsetfield;
    if (g_prev_extender)
    {
        g_prev_extender(tif);
    }
}

int test_smin_smax_wrapped_vsetfield_reject(FILE *sink)
{
    static const uint32_t reject_tags[2] = {TIFFTAG_SMINSAMPLEVALUE,
                                            TIFFTAG_SMAXSAMPLEVALUE};
    MemoryTiff mf;

    if (!build_read_fixture(&mf, 4, 1, 0))
    {
        return 0;
    }

    for (int i = 0; i < 2; i++)
    {
        CallbackCtx ctx;
        TIFF *tif;

        memset(&ctx, 0, sizeof(ctx));
        ctx.sink = sink;
        g_reject_tag = reject_tags[i];
        g_reject_hits = 0;
        g_orig_vsetfield = NULL;
        g_prev_extender = TIFFSetTagExtender(rejecting_tag_extender);

        tif = open_mem(&mf, "r", 0, &ctx);

        TIFFSetTagExtender(g_prev_extender);
        g_prev_extender = NULL;

        if (tif != NULL || g_reject_hits == 0 || ctx.violations != 0 ||
            ctx.cleanup_errors != 0)
        {
            fprintf(stderr,
                    "FAIL: wrapped vsetfield rejecting tag 0x%x not honored "
                    "(tif=%p hits=%d violations=%d cleanup=%d)\n",
                    (unsigned)reject_tags[i], (void *)tif, g_reject_hits,
                    ctx.violations, ctx.cleanup_errors);
            if (tif)
            {
                TIFFClose(tif);
            }
            return 0;
        }
    }

    return 1;
}

/* Owns the TIFFPrintDirectory() sink so that a failed test cannot leak it.
 * Printing every directory exercises each getter on the state left by a
 * failed or re-entrant setter. */
struct SinkCloser
{
    void operator()(FILE *f) const
    {
        if (f)
        {
            fclose(f);
        }
    }
};
using Sink = std::unique_ptr<FILE, SinkCloser>;

Sink openSink() { return Sink(tmpfile()); }

TEST(DirArrayAllocFailure, NullAndEdgeInputsKeepPriorValues)
{
    Sink sink = openSink();
    EXPECT_TRUE(test_null_and_edge_inputs(sink.get()));
}

TEST(DirArrayAllocFailure, InkNamesFirstInstallIsCommittedBeforeCallbacks)
{
    EXPECT_TRUE(test_inknames_first_install_callback());
}

TEST(DirArrayAllocFailure, WrappedVSetFieldMayRejectSMinSMax)
{
    Sink sink = openSink();
    EXPECT_TRUE(test_smin_smax_wrapped_vsetfield_reject(sink.get()));
}

TEST(DirArrayAllocFailure, SetFieldSweepUnderCumulatedLimit)
{
    Sink sink = openSink();
    EXPECT_TRUE(test_setfield_sweep(sink.get()));
}

TEST(DirArrayAllocFailure, ReadDirectoryAutoExtendsExtraSamples)
{
    /* RGB + 6 samples + 2 explicit ExtraSamples: exercises
     * setExtraSamples() and tif_dirread.c auto-extension to 3 ExtraSamples
     * with a warning callback. */
    Sink sink = openSink();
    EXPECT_TRUE(sweep_read_fixture("rgb-6spp-2extra", 6, 2, 0, sink.get()));
}

TEST(DirArrayAllocFailure, ReadDirectoryInfersMissingExtraSamples)
{
    /* RGB + 5 samples + 0 explicit ExtraSamples: exercises auto-extension
     * from old_extrasamples == 0 and checks the inferred zero-filled tail
     * through TIFFGetFieldDefaulted(). */
    Sink sink = openSink();
    EXPECT_TRUE(sweep_read_fixture("rgb-5spp-0extra", 5, 0, 0, sink.get()));
}

TEST(DirArrayAllocFailure, SecondDirectoryReadKeepsFieldsConsistent)
{
    /* Two IFDs: under every limit, a failed or successful
     * TIFFSetDirectory(1) leaves consistent ExtraSamples state, and some
     * limit reads the second directory completely. */
    Sink sink = openSink();
    EXPECT_TRUE(
        sweep_read_fixture("two-ifd-rgb-6spp-2extra", 6, 2, 1, sink.get()));
}

} // namespace

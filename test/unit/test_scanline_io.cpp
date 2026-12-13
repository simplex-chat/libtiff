/*
 * Black-box tests for scanline I/O (tif_read.c, tif_write.c, tif_open.c):
 * TIFFReadScanline, TIFFWriteScanline and TIFFCurrentRow.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * Every pixel holds a value computed from its (row, column, sample)
 * position, so that a misplaced row, column or plane is detected exactly.
 * All images are uncompressed.
 *
 * All I/O goes through the in-memory MemoryTiff fixture, and every handle is
 * opened with an ErrorCapture so that no diagnostic reaches stderr.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <ostream>
#include <string>
#include <tuple>
#include <utility>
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

/* The value TIFFCurrentRow() reports before any row is read or written. */
constexpr uint32_t kNoRow = static_cast<uint32_t>(-1);

bool hostIsBigEndian()
{
    const uint16_t one = 1;
    uint8_t first;
    std::memcpy(&first, &one, 1);
    return first == 0;
}

/* A position in the captured diagnostics, to look only at newer ones. */
struct Mark
{
    size_t errors;
    size_t warnings;
};

Mark mark(ErrorCapture &cap)
{
    return {cap.errors().size(), cap.warnings().size()};
}

std::vector<std::string> errorsSince(ErrorCapture &cap, const Mark &m)
{
    return {cap.errors().begin() + static_cast<std::ptrdiff_t>(m.errors),
            cap.errors().end()};
}

size_t warningsSince(ErrorCapture &cap, const Mark &m)
{
    return cap.warnings().size() - m.warnings;
}

bool anyContains(const std::vector<std::string> &v, const char *substr)
{
    for (const auto &s : v)
    {
        if (s.find(substr) != std::string::npos)
        {
            return true;
        }
    }
    return false;
}

/* ===================================================================
 * Image configurations and pixel patterns
 * =================================================================== */

struct Config
{
    const char *label;
    uint32_t width;
    uint32_t length;
    uint16_t spp;
    uint16_t bitsPerSample;
    uint16_t planar;
    uint32_t rowsPerStrip;
};

/* Bytes per sample (8- or 16-bit). */
size_t sampleBytes(const Config &c) { return c.bitsPerSample / 8; }

/* Samples stored in one scanline: all of them, or one plane. */
size_t samplesPerScanline(const Config &c)
{
    return c.planar == PLANARCONFIG_CONTIG ? size_t{c.width} * c.spp
                                           : size_t{c.width};
}

size_t scanlineBytes(const Config &c)
{
    return samplesPerScanline(c) * sampleBytes(c);
}

/* Number of planes to write: spp for separate, else one. */
uint16_t planes(const Config &c)
{
    return c.planar == PLANARCONFIG_SEPARATE ? c.spp : uint16_t{1};
}

/* The value of one sample: distinct per row, column and sample. */
uint16_t pixel(const Config &c, uint32_t row, uint32_t col, uint16_t sample)
{
    if (c.bitsPerSample == 8)
    {
        return static_cast<uint16_t>(
            (row * 37u + col * 11u + sample * 79u + 5u) & 0xFFu);
    }
    /* Both bytes differ, so a missing or extra byte swap is visible. */
    return static_cast<uint16_t>(
        (row * 0x1003u + col * 0x0101u + sample * 0x3301u + 0x0102u) & 0xFFFFu);
}

/*
 * The expected scanline for (row, sample), in host byte order.  For
 * contiguous data, sample is ignored and all samples are interleaved.
 */
std::vector<uint8_t> expectedRow(const Config &c, uint32_t row, uint16_t sample)
{
    std::vector<uint8_t> buf(scanlineBytes(c));
    size_t i = 0;
    for (uint32_t col = 0; col < c.width; col++)
    {
        const uint16_t first = c.planar == PLANARCONFIG_CONTIG ? 0 : sample;
        const uint16_t last =
            c.planar == PLANARCONFIG_CONTIG ? c.spp : sample + 1;
        for (uint16_t s = first; s < last; s++, i++)
        {
            const uint16_t v = pixel(c, row, col, s);
            if (c.bitsPerSample == 8)
            {
                buf[i] = static_cast<uint8_t>(v);
            }
            else
            {
                std::memcpy(&buf[i * 2], &v, 2);
            }
        }
    }
    return buf;
}

/* Set the tags for an uncompressed stripped image. */
void setImage(TIFF *tif, const Config &c)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, c.width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, c.length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, c.spp), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, c.bitsPerSample), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                           static_cast<uint16_t>(c.spp == 3
                                                     ? PHOTOMETRIC_RGB
                                                     : PHOTOMETRIC_MINISBLACK)),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PLANARCONFIG, c.planar), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, c.rowsPerStrip), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_COMPRESSION,
                           static_cast<uint16_t>(COMPRESSION_NONE)),
              1);
}

/*
 * Write every row (plane by plane for separate data) with
 * TIFFWriteScanline, checking TIFFCurrentRow() after each write.
 */
void writeImage(MemoryTiff &mt, const char *mode, const Config &c)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open(mode, cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
    /* Nothing written yet: the pre-increment sentinel. */
    EXPECT_EQ(TIFFCurrentRow(tif.get()), kNoRow);
    for (uint16_t s = 0; s < planes(c); s++)
    {
        for (uint32_t row = 0; row < c.length; row++)
        {
            auto buf = expectedRow(c, row, s);
            ASSERT_EQ(TIFFWriteScanline(tif.get(), buf.data(), row, s), 1)
                << "row " << row << " sample " << s;
            EXPECT_EQ(TIFFCurrentRow(tif.get()), row + 1)
                << "row " << row << " sample " << s;
        }
    }
    tif.reset();
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* Read (row, sample) and compare it with the pattern. */
void expectRow(TIFF *tif, const Config &c, uint32_t row, uint16_t sample)
{
    std::vector<uint8_t> buf(scanlineBytes(c), 0xEE);
    ASSERT_EQ(TIFFReadScanline(tif, buf.data(), row, sample), 1)
        << "row " << row << " sample " << sample;
    EXPECT_EQ(buf, expectedRow(c, row, sample))
        << "row " << row << " sample " << sample;
    /* The read leaves the handle poised at the next row. */
    EXPECT_EQ(TIFFCurrentRow(tif), row + 1)
        << "row " << row << " sample " << sample;
}

/* ===================================================================
 * Round trip: write every row, reopen, read every row in order.
 * =================================================================== */

/*
 * 8 rows with 3 rows per strip, so the last strip is partial and the
 * strip boundaries are crossed while writing and reading.
 */
const Config kRoundTripConfigs[] = {
    {"Grey8", 5, 8, 1, 8, PLANARCONFIG_CONTIG, 3},
    {"Rgb8Contig", 5, 8, 3, 8, PLANARCONFIG_CONTIG, 3},
    {"Rgb8Separate", 5, 8, 3, 8, PLANARCONFIG_SEPARATE, 3},
};

void PrintTo(const Config &c, std::ostream *os) { *os << c.label; }

/* Classic and BigTIFF, little- and big-endian. */
struct Variant
{
    const char *name;
    const char *mode;
};

/* A vector rather than an array: Coverity misreads ValuesIn() over several
 * arrays in one file as an overrun. */
std::vector<Variant> variants()
{
    return {
        {"ClassicLE", "wl"},
        {"ClassicBE", "wb"},
        {"BigTiffLE", "w8l"},
        {"BigTiffBE", "w8b"},
    };
}

void PrintTo(const Variant &v, std::ostream *os) { *os << v.name; }

class RoundTrip : public ::testing::TestWithParam<std::tuple<Config, Variant>>
{
};

TEST_P(RoundTrip, SequentialReadMatchesWrite)
{
    const Config &c = std::get<0>(GetParam());
    const Variant &v = std::get<1>(GetParam());
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, v.mode, c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFScanlineSize(tif.get()),
              static_cast<tmsize_t>(scanlineBytes(c)));
    /* Nothing read yet: the pre-increment sentinel. */
    EXPECT_EQ(TIFFCurrentRow(tif.get()), kNoRow);
    for (uint16_t s = 0; s < planes(c); s++)
    {
        for (uint32_t row = 0; row < c.length; row++)
        {
            ASSERT_NO_FATAL_FAILURE(expectRow(tif.get(), c, row, s));
        }
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

INSTANTIATE_TEST_SUITE_P(
    ScanlineIO, RoundTrip,
    ::testing::Combine(::testing::ValuesIn(kRoundTripConfigs),
                       ::testing::ValuesIn(variants())),
    [](const ::testing::TestParamInfo<RoundTrip::ParamType> &info)
    {
        return std::string(std::get<0>(info.param).label) + "_" +
               std::get<1>(info.param).name;
    });

/* ===================================================================
 * Separate planes
 * =================================================================== */

/*
 * Reading the planes interleaved (all samples of row 0, then of row 1,
 * ...) switches strip on every call; each plane still reads back its own
 * data, so the planes are independent.
 */
TEST(ScanlineIOSeparate, InterleavedPlaneReadsAreIndependent)
{
    const Config c = {"Rgb8Separate", 5, 8, 3, 8, PLANARCONFIG_SEPARATE, 3};
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    for (uint32_t row = 0; row < c.length; row++)
    {
        for (uint16_t s = 0; s < c.spp; s++)
        {
            ASSERT_NO_FATAL_FAILURE(expectRow(tif.get(), c, row, s));
        }
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * Writing the planes interleaved row by row (row 0 of every plane, then
 * row 1 of every plane, ...) works when each strip holds one row, since
 * every write then starts a new strip.
 */
TEST(ScanlineIOSeparate, InterleavedPlaneWritesWithOneRowStripsRoundTrip)
{
    const Config c = {"Rgb8Separate", 5, 8, 3, 8, PLANARCONFIG_SEPARATE, 1};
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
        for (uint32_t row = 0; row < c.length; row++)
        {
            for (uint16_t s = 0; s < c.spp; s++)
            {
                auto buf = expectedRow(c, row, s);
                ASSERT_EQ(TIFFWriteScanline(tif.get(), buf.data(), row, s), 1)
                    << "row " << row << " sample " << s;
                EXPECT_EQ(TIFFCurrentRow(tif.get()), row + 1);
            }
        }
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    for (uint16_t s = 0; s < c.spp; s++)
    {
        for (uint32_t row = 0; row < c.length; row++)
        {
            ASSERT_NO_FATAL_FAILURE(expectRow(tif.get(), c, row, s));
        }
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/*
 * Surprise: with multi-row strips, interleaved plane writes fail even
 * though the data are uncompressed.  Row 0 of each plane is written, but
 * returning to plane 0 for row 1 re-enters a strip whose data have already
 * been flushed: the current row is reset to the start of that strip (0),
 * and the forward seek to row 1 fails because the write buffer is empty.
 * The documentation only describes random-access write failures for
 * compressed data.
 */
TEST(ScanlineIOSeparate, InterleavedPlaneWritesInMultiRowStripsFail)
{
    const Config c = {"Rgb8Separate", 5, 8, 3, 8, PLANARCONFIG_SEPARATE, 3};
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
    for (uint16_t s = 0; s < c.spp; s++)
    {
        auto buf = expectedRow(c, 0, s);
        ASSERT_EQ(TIFFWriteScanline(tif.get(), buf.data(), 0, s), 1)
            << "sample " << s;
        EXPECT_EQ(TIFFCurrentRow(tif.get()), 1u);
    }
    EXPECT_TRUE(cap.errors().empty());

    auto buf = expectedRow(c, 1, 0);
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFWriteScanline(tif.get(), buf.data(), 1, 0), -1);
    EXPECT_TRUE(
        anyContains(errorsSince(cap, m), "Seek beyond end of raw data buffer"));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    EXPECT_EQ(TIFFCurrentRow(tif.get()), 0u);
}

TEST(ScanlineIOSeparate, WriteSampleOutOfRangeFails)
{
    const Config c = {"Rgb8Separate", 5, 8, 3, 8, PLANARCONFIG_SEPARATE, 3};
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
    auto buf = expectedRow(c, 0, 0);
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFWriteScanline(tif.get(), buf.data(), 0, 3), -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), "Sample out of range"));
    EXPECT_EQ(warningsSince(cap, m), 0u);
}

/* ===================================================================
 * Random access on uncompressed stripped files
 * =================================================================== */

struct AccessCase
{
    const char *label;
    uint32_t rowsPerStrip;
};

const AccessCase kAccessCases[] = {
    {"OneRowPerStrip", 1},
    {"FourRowsPerStrip", 4},
    {"SingleStrip", 8},
};

void PrintTo(const AccessCase &a, std::ostream *os) { *os << a.label; }

class RandomAccess : public ::testing::TestWithParam<AccessCase>
{
};

/*
 * Rows are read out of order: forward and backward jumps across strips,
 * backward within a strip, and the same row twice.  For uncompressed data
 * this works whatever the strip height, including backward seeks within
 * a multi-row strip (the strip is restarted and decoded forward).
 */
TEST_P(RandomAccess, OutOfOrderReadsReturnRequestedRows)
{
    const Config c = {
        "Grey8", 5, 8, 1, 8, PLANARCONFIG_CONTIG, GetParam().rowsPerStrip};
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const uint32_t order[] = {5, 2, 7, 0, 3, 3, 1, 6, 4, 2};
    for (uint32_t row : order)
    {
        ASSERT_NO_FATAL_FAILURE(expectRow(tif.get(), c, row, 0));
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

INSTANTIATE_TEST_SUITE_P(ScanlineIO, RandomAccess,
                         ::testing::ValuesIn(kAccessCases),
                         [](const ::testing::TestParamInfo<AccessCase> &info)
                         { return std::string(info.param.label); });

/*
 * A row at or past ImageLength fails with -1 and a diagnostic.  The buffer
 * is zero-filled, and the current row is left unchanged.
 */
TEST(ScanlineIORead, RowBeyondImageLengthFails)
{
    const Config c = {"Grey8", 5, 8, 1, 8, PLANARCONFIG_CONTIG, 3};
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(expectRow(tif.get(), c, 2, 0));

    std::vector<uint8_t> buf(scanlineBytes(c), 0xEE);
    Mark m = mark(cap);
    EXPECT_EQ(TIFFReadScanline(tif.get(), buf.data(), c.length, 0), -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), "Row out of range"));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    EXPECT_EQ(buf, std::vector<uint8_t>(scanlineBytes(c), 0));
    EXPECT_EQ(TIFFCurrentRow(tif.get()), 3u);

    std::fill(buf.begin(), buf.end(), uint8_t{0xEE});
    m = mark(cap);
    EXPECT_EQ(TIFFReadScanline(tif.get(), buf.data(), 0xFFFFFFFFu, 0), -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), "Row out of range"));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    EXPECT_EQ(buf, std::vector<uint8_t>(scanlineBytes(c), 0));

    /* The handle remains usable. */
    ASSERT_NO_FATAL_FAILURE(expectRow(tif.get(), c, 7, 0));
}

/* ===================================================================
 * Writing past ImageLength
 * =================================================================== */

/*
 * For contiguous data, writing a row at or past ImageLength extends the
 * image (as documented): ImageLength becomes row + 1 and the strip arrays
 * grow.  The extended file reads back in full.
 */
TEST(ScanlineIOWrite, ContigWritePastImageLengthGrowsImage)
{
    const Config initial = {"Grey8", 5, 4, 1, 8, PLANARCONFIG_CONTIG, 2};
    Config grown = initial;
    grown.length = 7;
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), initial));
        ASSERT_EQ(TIFFNumberOfStrips(tif.get()), 2u);
        for (uint32_t row = 0; row < grown.length; row++)
        {
            auto buf = expectedRow(grown, row, 0);
            ASSERT_EQ(TIFFWriteScanline(tif.get(), buf.data(), row, 0), 1)
                << "row " << row;
            EXPECT_EQ(TIFFCurrentRow(tif.get()), row + 1);
            uint32_t length = 0;
            ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGELENGTH, &length), 1);
            EXPECT_EQ(length, row < initial.length ? initial.length : row + 1)
                << "row " << row;
        }
        EXPECT_EQ(TIFFNumberOfStrips(tif.get()), 4u);
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    uint32_t length = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGELENGTH, &length), 1);
    EXPECT_EQ(length, grown.length);
    EXPECT_EQ(TIFFNumberOfStrips(tif.get()), 4u);
    for (uint32_t row = 0; row < grown.length; row++)
    {
        ASSERT_NO_FATAL_FAILURE(expectRow(tif.get(), grown, row, 0));
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

/* For separate planes the image cannot grow: the write fails. */
TEST(ScanlineIOWrite, SeparateWritePastImageLengthFails)
{
    const Config c = {"Rgb8Separate", 5, 4, 3, 8, PLANARCONFIG_SEPARATE, 2};
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
    auto buf = expectedRow(c, c.length, 0);
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFWriteScanline(tif.get(), buf.data(), c.length, 0), -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m),
                            "Can not change \"ImageLength\" when using "
                            "separate planes"));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    uint32_t length = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGELENGTH, &length), 1);
    EXPECT_EQ(length, c.length);
}

/* ===================================================================
 * Encoder failures
 * =================================================================== */

/*
 * A failure inside the codec is reported as -1, like every other
 * TIFFWriteScanline() error (issue #1004; it used to be returned as 0).
 * A raw buffer of exactly one row makes DumpModeEncode() flush each row
 * as it is encoded, so a failing client write fails the encoder.
 */
TEST(ScanlineIOWrite, EncoderFlushFailureReturnsMinusOne)
{
    const Config c = {"Grey8", 16, 4, 1, 8, PLANARCONFIG_CONTIG, 4};
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("w", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
    ASSERT_EQ(TIFFWriteBufferSetup(tif.get(), nullptr,
                                   static_cast<tmsize_t>(scanlineBytes(c))),
              1);
    auto row0 = expectedRow(c, 0, 0);
    ASSERT_EQ(TIFFWriteScanline(tif.get(), row0.data(), 0, 0), 1);

    mt.failWritesAfter(0);
    for (uint32_t row = 1; row < c.length; row++)
    {
        auto buf = expectedRow(c, row, 0);
        const Mark m = mark(cap);
        EXPECT_EQ(TIFFWriteScanline(tif.get(), buf.data(), row, 0), -1)
            << "row " << row;
        EXPECT_TRUE(anyContains(errorsSince(cap, m), "Write error"))
            << "row " << row;
    }
    mt.resetFaults();
}

/* ===================================================================
 * Wrong-mode handles
 * =================================================================== */

TEST(ScanlineIOMode, WriteToReadHandleFails)
{
    const Config c = {"Grey8", 5, 8, 1, 8, PLANARCONFIG_CONTIG, 3};
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeImage(mt, "wl", c));
    const std::vector<uint8_t> before = mt.data();

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    auto buf = expectedRow(c, 7, 0);
    std::reverse(buf.begin(), buf.end());
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFWriteScanline(tif.get(), buf.data(), 0, 0), -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), "File not open for writing"));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    EXPECT_EQ(TIFFCurrentRow(tif.get()), kNoRow);
    tif.reset();
    EXPECT_EQ(mt.data(), before);
}

/*
 * A write handle is opened read-write (mode "w" is O_RDWR), so reading is
 * not rejected as "not open for reading".  Before any directory or data has
 * been written the strip is empty, so the read fails with -1 and an
 * "Invalid strip byte count" diagnostic.  As on a read handle, the caller's
 * buffer is zero-filled.  (It used to be left untouched: the zero-fill used
 * a cached scanline size that a fresh write handle had not computed, #904.)
 */
TEST(ScanlineIOMode, ReadFromWriteHandleBeforeDirectoryWriteFails)
{
    const Config c = {"Grey8", 5, 8, 1, 8, PLANARCONFIG_CONTIG, 3};
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
    std::vector<uint8_t> buf(scanlineBytes(c), 0xEE);
    const Mark m = mark(cap);
    EXPECT_EQ(TIFFReadScanline(tif.get(), buf.data(), 0, 0), -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m), "Invalid strip byte count"));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    EXPECT_EQ(buf, std::vector<uint8_t>(scanlineBytes(c), 0));
    EXPECT_EQ(TIFFScanlineSize(tif.get()),
              static_cast<tmsize_t>(scanlineBytes(c)));
    EXPECT_EQ(TIFFCurrentRow(tif.get()), kNoRow);
}

/* ===================================================================
 * Byte order: 16-bit samples written in either byte order
 * =================================================================== */

class ByteOrder : public ::testing::TestWithParam<Variant>
{
};

/*
 * 16-bit samples are passed to TIFFWriteScanline in host order and come
 * back from TIFFReadScanline in host order whatever the file's byte order:
 * for a foreign-order file the data are swabbed on both write and read.
 */
TEST_P(ByteOrder, SixteenBitRoundTripsInHostOrder)
{
    const Variant &v = GetParam();
    const bool fileBigEndian = v.mode[std::strlen(v.mode) - 1] == 'b';
    const bool foreign = fileBigEndian != hostIsBigEndian();
    const Config c = {"Rgb16Contig", 4, 5, 3, 16, PLANARCONFIG_CONTIG, 2};
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open(v.mode, cap.options()));
        ASSERT_NE(tif, nullptr);
        ASSERT_NO_FATAL_FAILURE(setImage(tif.get(), c));
        EXPECT_EQ(TIFFIsByteSwapped(tif.get()) != 0, foreign);
        for (uint32_t row = 0; row < c.length; row++)
        {
            const auto expected = expectedRow(c, row, 0);
            auto buf = expected;
            ASSERT_EQ(TIFFWriteScanline(tif.get(), buf.data(), row, 0), 1);
            /*
             * Surprise: for a foreign-order file TIFFWriteScanline swabs
             * the caller's buffer in place, so the buffer is altered.
             */
            if (foreign)
            {
                std::vector<uint8_t> swapped = expected;
                for (size_t i = 0; i + 1 < swapped.size(); i += 2)
                {
                    std::swap(swapped[i], swapped[i + 1]);
                }
                EXPECT_EQ(buf, swapped) << "row " << row;
            }
            else
            {
                EXPECT_EQ(buf, expected) << "row " << row;
            }
        }
        tif.reset();
        EXPECT_TRUE(cap.errors().empty());
        EXPECT_TRUE(cap.warnings().empty());
    }

    /* The first sample of row 0 is stored in the file's byte order. */
    const uint16_t first = pixel(c, 0, 0, 0);
    ASSERT_GE(mt.data().size(), 2u);
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFIsByteSwapped(tif.get()) != 0, foreign);
    EXPECT_EQ(TIFFIsBigEndian(tif.get()) != 0, fileBigEndian);
    uint64_t offset = TIFFGetStrileOffset(tif.get(), 0);
    ASSERT_LT(offset + 1, mt.data().size());
    const uint8_t hi = static_cast<uint8_t>(first >> 8);
    const uint8_t lo = static_cast<uint8_t>(first & 0xFF);
    EXPECT_EQ(mt.data()[offset], fileBigEndian ? hi : lo);
    EXPECT_EQ(mt.data()[offset + 1], fileBigEndian ? lo : hi);

    for (uint32_t row = 0; row < c.length; row++)
    {
        ASSERT_NO_FATAL_FAILURE(expectRow(tif.get(), c, row, 0));
    }
    EXPECT_TRUE(cap.errors().empty());
    EXPECT_TRUE(cap.warnings().empty());
}

INSTANTIATE_TEST_SUITE_P(ScanlineIO, ByteOrder, ::testing::ValuesIn(variants()),
                         [](const ::testing::TestParamInfo<Variant> &info)
                         { return std::string(info.param.name); });

/* ===================================================================
 * Geometry changed with TIFFSetField() on a read handle (#904)
 * =================================================================== */

/* Write a one-strip greyscale or bilevel image, each row filled with a
 * value that depends on the row. */
void writeRows(MemoryTiff &mt, uint32_t width, uint32_t height,
               uint16_t bitsPerSample, uint16_t compression)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, width), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, height), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, bitsPerSample), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC,
                           bitsPerSample == 1 ? PHOTOMETRIC_MINISWHITE
                                              : PHOTOMETRIC_MINISBLACK),
              1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, compression), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, height), 1);
    std::vector<uint8_t> row(static_cast<size_t>(TIFFScanlineSize(t)));
    for (uint32_t r = 0; r < height; r++)
    {
        std::fill(row.begin(), row.end(), static_cast<uint8_t>(0x41 + r));
        ASSERT_EQ(TIFFWriteScanline(t, row.data(), r, 0), 1);
    }
    ASSERT_TRUE(cap.errors().empty()) << cap.errors()[0];
}

/*
 * Setting ImageWidth on a read handle before anything is decoded: the
 * read follows the new width.  It used the scanline size cached when the
 * directory was read, and copied a 2048-byte row into a buffer sized by
 * TIFFScanlineSize() for the new width.
 */
TEST(ScanlineIOGeometry, ChangeBeforeDecodingIsFollowed)
{
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeRows(mt, 2048, 2, 8, COMPRESSION_NONE));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEWIDTH, 128u), 1);
    ASSERT_EQ(TIFFScanlineSize(tif.get()), 128);
    std::vector<uint8_t> buf(128);
    EXPECT_EQ(TIFFReadScanline(tif.get(), buf.data(), 0, 0), 1);
    EXPECT_EQ(buf, std::vector<uint8_t>(128, 0x41));
    EXPECT_TRUE(cap.errors().empty()) << cap.errors()[0];
}

/*
 * Once a decoder is set up, its private state is sized for the geometry
 * at that time: CCITT keeps the row width.  A later change of ImageWidth
 * made the next read decode a whole 2048-pixel row into a buffer sized for
 * 128 pixels.  Such a read is now refused, by every decoding entry point.
 */
TEST(ScanlineIOGeometry, ChangeAfterDecodingIsRefused)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_CCITTFAX4))
    {
        GTEST_SKIP() << "CCITT codecs not configured";
    }
    MemoryTiff mt;
    ASSERT_NO_FATAL_FAILURE(writeRows(mt, 2048, 4, 1, COMPRESSION_CCITTFAX4));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    std::vector<uint8_t> row(256);
    ASSERT_EQ(TIFFReadScanline(t, row.data(), 0, 0), 1);

    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 128u), 1);
    ASSERT_EQ(TIFFScanlineSize(t), 16);
    std::vector<uint8_t> small(16);
    Mark m = mark(cap);
    EXPECT_EQ(TIFFReadScanline(t, small.data(), 1, 0), -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m),
                            "geometry was changed after decoding started"));
    m = mark(cap);
    EXPECT_EQ(TIFFReadEncodedStrip(t, 0, small.data(), 16), -1);
    EXPECT_TRUE(anyContains(errorsSince(cap, m),
                            "geometry was changed after decoding started"));
    const tmsize_t rawSize = TIFFRawStripSize(t, 0);
    ASSERT_GT(rawSize, 0);
    std::vector<uint8_t> raw(static_cast<size_t>(rawSize));
    ASSERT_EQ(TIFFReadRawStrip(t, 0, raw.data(), rawSize), rawSize);
    m = mark(cap);
    EXPECT_EQ(
        TIFFReadFromUserBuffer(t, 0, raw.data(), rawSize, small.data(), 16), 0);
    EXPECT_TRUE(anyContains(errorsSince(cap, m),
                            "geometry was changed after decoding started"));
}

/*
 * Reading another directory sets its decoder up afresh, so its geometry
 * may be changed before it is decoded, even after the previous directory
 * was decoded.
 */
TEST(ScanlineIOGeometry, NewDirectoryIsNotRefused)
{
    MemoryTiff mt;
    {
        ErrorCapture cap;
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        for (int dir = 0; dir < 2; dir++)
        {
            TIFF *t = tif.get();
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 64u), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, 1u), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
                1);
            std::vector<uint8_t> row(64, static_cast<uint8_t>(0x10 + dir));
            ASSERT_EQ(TIFFWriteScanline(t, row.data(), 0, 0), 1);
            ASSERT_EQ(TIFFWriteDirectory(t), 1);
        }
    }
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    std::vector<uint8_t> row(64);
    ASSERT_EQ(TIFFReadScanline(t, row.data(), 0, 0), 1);
    ASSERT_EQ(TIFFReadDirectory(t), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 32u), 1);
    std::vector<uint8_t> half(32);
    EXPECT_EQ(TIFFReadScanline(t, half.data(), 0, 0), 1);
    EXPECT_EQ(half, std::vector<uint8_t>(32, 0x11));
    EXPECT_TRUE(cap.errors().empty()) << cap.errors()[0];
}

/* ===================================================================
 * TIFFWriteScanline() after another function selected the strip (#955)
 * =================================================================== */

/*
 * TIFFWriteRawStrip(), TIFFWriteEncodedStrip() and, in update mode, the
 * read functions make a strip current without setting up the encoder, or
 * after the encoder has finished the strip.  TIFFWriteScanline() concluded
 * from "same strip" that the encoder was ready for a row: LZW, Deflate,
 * LZMA and ZSTD failed their encoder-state asserts (or, without asserts,
 * dereferenced NULL), and the CCITT and JPEG encoders divided by zero.  It
 * now starts the strip itself.  The rows written replace what the first
 * call stored.
 */
enum class FirstStripCall
{
    raw,     /* TIFFWriteRawStrip() */
    encoded, /* TIFFWriteEncodedStrip() */
    read     /* TIFFReadEncodedStrip() in update mode */
};

struct MixedWriteCase
{
    std::string label;
    uint16_t compression;
    uint16_t bitsPerSample;
    FirstStripCall first;
};

void PrintTo(const MixedWriteCase &c, std::ostream *os) { *os << c.label; }

class ScanlineAfterStripCall : public ::testing::TestWithParam<MixedWriteCase>
{
};

TEST_P(ScanlineAfterStripCall, StartsTheStrip)
{
    const MixedWriteCase &c = GetParam();
    if (!TIFFIsCODECConfigured(c.compression))
    {
        GTEST_SKIP() << "codec not configured";
    }
    constexpr uint32_t kWidth = 16;
    constexpr uint32_t kLength = 4;
    MemoryTiff mt;
    ErrorCapture cap;
    {
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, c.compression), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, kWidth), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, kLength), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, kLength), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, c.bitsPerSample), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
                  1);
        std::vector<uint8_t> strip(static_cast<size_t>(TIFFStripSize(t)), 0);
        if (c.first == FirstStripCall::raw)
        {
            uint8_t raw[1] = {0};
            ASSERT_EQ(TIFFWriteRawStrip(t, 0, raw, 1), 1);
        }
        else
        {
            ASSERT_EQ(
                TIFFWriteEncodedStrip(t, 0, strip.data(),
                                      static_cast<tmsize_t>(strip.size())),
                static_cast<tmsize_t>(strip.size()));
        }
        if (c.first == FirstStripCall::read)
        {
            tif.reset();
            tif = adopt(mt.open("r+", cap.options()));
            ASSERT_NE(tif, nullptr);
            t = tif.get();
            ASSERT_GE(TIFFReadEncodedStrip(t, 0, strip.data(),
                                           static_cast<tmsize_t>(strip.size())),
                      0);
        }
        std::vector<uint8_t> line(static_cast<size_t>(TIFFScanlineSize(t)));
        for (uint32_t row = 0; row < kLength; row++)
        {
            std::fill(line.begin(), line.end(),
                      static_cast<uint8_t>(0x11 * (row + 1)));
            ASSERT_EQ(TIFFWriteScanline(t, line.data(), row, 0), 1)
                << "row " << row;
        }
    }
    ASSERT_TRUE(cap.errors().empty()) << cap.errors()[0];
    if (c.compression == COMPRESSION_JPEG)
    {
        return; /* lossy */
    }
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> line(static_cast<size_t>(TIFFScanlineSize(tif.get())));
    std::vector<uint8_t> back(line.size());
    for (uint32_t row = 0; row < kLength; row++)
    {
        std::fill(line.begin(), line.end(),
                  static_cast<uint8_t>(0x11 * (row + 1)));
        ASSERT_EQ(TIFFReadScanline(tif.get(), back.data(), row, 0), 1)
            << "row " << row;
        EXPECT_EQ(back, line) << "row " << row;
    }
    EXPECT_TRUE(cap.errors().empty()) << cap.errors()[0];
}

std::vector<MixedWriteCase> mixedWriteCases()
{
    const struct
    {
        const char *name;
        uint16_t compression;
        uint16_t bitsPerSample;
    } codecs[] = {
        {"Lzw", COMPRESSION_LZW, 8},
        {"AdobeDeflate", COMPRESSION_ADOBE_DEFLATE, 8},
        {"PackBits", COMPRESSION_PACKBITS, 8},
        {"Fax3", COMPRESSION_CCITTFAX3, 1},
        {"Fax4", COMPRESSION_CCITTFAX4, 1},
        {"Jpeg", COMPRESSION_JPEG, 8},
        {"Lzma", COMPRESSION_LZMA, 8},
        {"Zstd", COMPRESSION_ZSTD, 8},
    };
    const struct
    {
        const char *name;
        FirstStripCall first;
    } firsts[] = {{"AfterRaw", FirstStripCall::raw},
                  {"AfterEncoded", FirstStripCall::encoded},
                  {"AfterRead", FirstStripCall::read}};
    std::vector<MixedWriteCase> cases;
    for (const auto &codec : codecs)
    {
        for (const auto &first : firsts)
        {
            cases.push_back({std::string(codec.name) + first.name,
                             codec.compression, codec.bitsPerSample,
                             first.first});
        }
    }
    return cases;
}

INSTANTIATE_TEST_SUITE_P(ScanlineIO, ScanlineAfterStripCall,
                         ::testing::ValuesIn(mixedWriteCases()),
                         [](const ::testing::TestParamInfo<MixedWriteCase> &i)
                         { return i.param.label; });

/*
 * JPEG with subsampled YCbCr data, written raw: TIFFWriteEncodedStrip()
 * finishes the strip, which releases the encoder's buffers, and a scanline
 * for the same strip then read them (heap-use-after-free).
 */
TEST(ScanlineAfterStripCallJpeg, SubsampledYCbCrAfterEncodedStrip)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_JPEG))
    {
        GTEST_SKIP() << "JPEG codec not configured";
    }
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_JPEG), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 32u), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, 32u), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 32u), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 3), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_YCBCRSUBSAMPLING, 2, 1), 1);
    std::vector<uint8_t> strip(static_cast<size_t>(TIFFStripSize(t)), 0x80);
    ASSERT_EQ(TIFFWriteEncodedStrip(t, 0, strip.data(),
                                    static_cast<tmsize_t>(strip.size())),
              static_cast<tmsize_t>(strip.size()));
    /* Write the whole strip again, so that libjpeg gets every row. */
    for (uint32_t row = 0; row < 32; row++)
    {
        ASSERT_EQ(TIFFWriteScanline(t, strip.data(), row, 0), 1)
            << "row " << row;
    }
    tif.reset();
    EXPECT_TRUE(cap.errors().empty()) << cap.errors()[0];
}

/* ===================================================================
 * Writing a row beyond the end of the strip arrays (#925)
 * =================================================================== */

/*
 * TIFFWriteScanline() extends the image when a row is past ImageLength,
 * but grew the strip arrays by one entry only.  A row two or more strips
 * past the end was accepted, then failed to flush ("Strip out of range"),
 * TIFFWriteDirectory() failed, and the row was lost.  The arrays now grow
 * to hold the row's strip.
 */
TEST(ScanlineIOGrowing, RowSeveralStripsPastTheEnd)
{
    constexpr uint32_t kWidth = 16;
    for (uint32_t far : {1u, 2u, 10u})
    {
        SCOPED_TRACE(far);
        MemoryTiff mt;
        ErrorCapture cap;
        {
            auto tif = adopt(mt.open("wl", cap.options()));
            ASSERT_NE(tif, nullptr);
            TIFF *t = tif.get();
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, kWidth), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
            ASSERT_EQ(
                TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
                1);
            ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 1u), 1);
            std::vector<uint8_t> row(kWidth, 0x11);
            ASSERT_EQ(TIFFWriteScanline(t, row.data(), 0, 0), 1);
            std::fill(row.begin(), row.end(), 0x22);
            ASSERT_EQ(TIFFWriteScanline(t, row.data(), far, 0), 1);
            EXPECT_EQ(TIFFNumberOfStrips(t), far + 1);
            EXPECT_EQ(TIFFWriteDirectory(t), 1);
        }
        EXPECT_TRUE(cap.errors().empty()) << cap.errors()[0];
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        std::vector<uint8_t> back(kWidth);
        ASSERT_EQ(TIFFReadScanline(tif.get(), back.data(), 0, 0), 1);
        EXPECT_EQ(back, std::vector<uint8_t>(kWidth, 0x11));
        ASSERT_EQ(TIFFReadScanline(tif.get(), back.data(), far, 0), 1);
        EXPECT_EQ(back, std::vector<uint8_t>(kWidth, 0x22));
    }
}

/* ===================================================================
 * TIFFWriteScanline() after TIFFFlushData() in the middle of a strip
 * =================================================================== */

/*
 * TIFFFlushData() runs the codec's post-encode step.  For JPEG, LZW,
 * Deflate, LZMA, ZSTD and Group 4 that ends the strip's stream, and
 * TIFFWriteScanline() used to encode the next row into the finished
 * encoder (with JPEG raw data, into storage libjpeg had freed).  It now
 * refuses to continue such a strip, without touching the rows already
 * stored.  Uncompressed data, PackBits and Group 3, whose post-encode step
 * does not end the stream, still continue.
 */
struct FlushCase
{
    std::string label;
    uint16_t compression;
    uint16_t bitsPerSample;
    bool continues;
};

void PrintTo(const FlushCase &c, std::ostream *os) { *os << c.label; }

class ScanlineAfterFlush : public ::testing::TestWithParam<FlushCase>
{
};

constexpr uint32_t kFlushWidth = 16;
constexpr uint32_t kFlushRows = 4;

void setFlushImage(TIFF *t, const FlushCase &c)
{
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, c.compression), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, kFlushWidth), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, kFlushRows), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, kFlushRows), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, c.bitsPerSample), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK), 1);
}

std::vector<uint8_t> flushRow(TIFF *t, uint32_t row)
{
    return std::vector<uint8_t>(static_cast<size_t>(TIFFScanlineSize(t)),
                                static_cast<uint8_t>(0x11 * (row + 1)));
}

TEST_P(ScanlineAfterFlush, ContinuesOnlyWhereTheStreamIsNotEnded)
{
    const FlushCase &c = GetParam();
    if (!TIFFIsCODECConfigured(c.compression))
    {
        GTEST_SKIP() << "codec not configured";
    }
    MemoryTiff mt;
    ErrorCapture cap;
    {
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_NO_FATAL_FAILURE(setFlushImage(t, c));
        for (uint32_t row = 0; row < 2; row++)
        {
            ASSERT_EQ(TIFFWriteScanline(t, flushRow(t, row).data(), row, 0), 1);
        }
        /* JPEG cannot end a strip early: the flush fails, but the strip
         * must still not be continued. */
        const int flushed = TIFFFlushData(t);
        if (c.compression != COMPRESSION_JPEG)
        {
            ASSERT_EQ(flushed, 1);
        }
        const Mark m = mark(cap);
        if (!c.continues)
        {
            EXPECT_EQ(TIFFWriteScanline(t, flushRow(t, 2).data(), 2, 0), -1);
            EXPECT_TRUE(anyContains(errorsSince(cap, m),
                                    "Cannot continue strip 0 at row 2"));
            return;
        }
        for (uint32_t row = 2; row < kFlushRows; row++)
        {
            ASSERT_EQ(TIFFWriteScanline(t, flushRow(t, row).data(), row, 0), 1)
                << "row " << row;
        }
    }
    ASSERT_TRUE(cap.errors().empty()) << cap.errors()[0];
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> back(static_cast<size_t>(TIFFScanlineSize(tif.get())));
    for (uint32_t row = 0; row < kFlushRows; row++)
    {
        ASSERT_EQ(TIFFReadScanline(tif.get(), back.data(), row, 0), 1)
            << "row " << row;
        EXPECT_EQ(back, flushRow(tif.get(), row)) << "row " << row;
    }
}

/* After the refusal, the rows stored before the flush are intact. */
TEST_P(ScanlineAfterFlush, RefusalKeepsTheStoredRows)
{
    const FlushCase &c = GetParam();
    if (c.continues || !TIFFIsCODECConfigured(c.compression) ||
        c.compression == COMPRESSION_JPEG)
    {
        GTEST_SKIP() << "not a lossless codec that ends its stream";
    }
    MemoryTiff mt;
    ErrorCapture cap;
    {
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_NO_FATAL_FAILURE(setFlushImage(t, c));
        for (uint32_t row = 0; row < 2; row++)
        {
            ASSERT_EQ(TIFFWriteScanline(t, flushRow(t, row).data(), row, 0), 1);
        }
        ASSERT_EQ(TIFFFlushData(t), 1);
        ASSERT_EQ(TIFFWriteScanline(t, flushRow(t, 2).data(), 2, 0), -1);
    }
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> back(static_cast<size_t>(TIFFScanlineSize(tif.get())));
    for (uint32_t row = 0; row < 2; row++)
    {
        ASSERT_EQ(TIFFReadScanline(tif.get(), back.data(), row, 0), 1)
            << "row " << row;
        EXPECT_EQ(back, flushRow(tif.get(), row)) << "row " << row;
    }
}

/* For a codec whose stream the flush ended, writing the strip again from
 * its first row starts it again, rewriting it.  (For the others, the strip
 * simply continues; going back to an earlier row after a flush is not
 * supported, as before.) */
TEST_P(ScanlineAfterFlush, FirstRowRewritesTheStrip)
{
    const FlushCase &c = GetParam();
    if (c.continues || !TIFFIsCODECConfigured(c.compression) ||
        c.compression == COMPRESSION_JPEG)
    {
        GTEST_SKIP() << "not a lossless codec that ends its stream";
    }
    MemoryTiff mt;
    ErrorCapture cap;
    {
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_NO_FATAL_FAILURE(setFlushImage(t, c));
        for (uint32_t row = 0; row < 2; row++)
        {
            ASSERT_EQ(TIFFWriteScanline(t, flushRow(t, 3).data(), row, 0), 1);
        }
        ASSERT_EQ(TIFFFlushData(t), 1);
        for (uint32_t row = 0; row < kFlushRows; row++)
        {
            ASSERT_EQ(TIFFWriteScanline(t, flushRow(t, row).data(), row, 0), 1)
                << "row " << row;
        }
    }
    ASSERT_TRUE(cap.errors().empty()) << cap.errors()[0];
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> back(static_cast<size_t>(TIFFScanlineSize(tif.get())));
    for (uint32_t row = 0; row < kFlushRows; row++)
    {
        ASSERT_EQ(TIFFReadScanline(tif.get(), back.data(), row, 0), 1)
            << "row " << row;
        EXPECT_EQ(back, flushRow(tif.get(), row)) << "row " << row;
    }
}

INSTANTIATE_TEST_SUITE_P(
    ScanlineIO, ScanlineAfterFlush,
    ::testing::Values(FlushCase{"None", COMPRESSION_NONE, 8, true},
                      FlushCase{"PackBits", COMPRESSION_PACKBITS, 8, true},
                      FlushCase{"Fax3", COMPRESSION_CCITTFAX3, 1, true},
                      FlushCase{"Fax4", COMPRESSION_CCITTFAX4, 1, false},
                      FlushCase{"Lzw", COMPRESSION_LZW, 8, false},
                      FlushCase{"AdobeDeflate", COMPRESSION_ADOBE_DEFLATE, 8,
                                false},
                      FlushCase{"Lzma", COMPRESSION_LZMA, 8, false},
                      FlushCase{"Zstd", COMPRESSION_ZSTD, 8, false},
                      FlushCase{"Jpeg", COMPRESSION_JPEG, 8, false}),
    [](const ::testing::TestParamInfo<FlushCase> &i) { return i.param.label; });

/*
 * Group 3 rows continued after TIFFFlushData() must still have the codec's
 * post-encode step run when the strip is finished: it writes the last
 * partial byte.  The flush cleared TIFF_POSTENCODE and nothing set it
 * again, so rows that do not end on a byte boundary lost their last bits
 * (the patterns above happen to end on one; these do not).
 */
TEST(ScanlineAfterFlushFax3, ContinuedRowsGetTheirLastBits)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_CCITTFAX3))
    {
        GTEST_SKIP() << "CCITT codecs not configured";
    }
    for (uint8_t fill : {uint8_t{0x00}, uint8_t{0x3C}, uint8_t{0x5A}})
    {
        SCOPED_TRACE(static_cast<int>(fill));
        MemoryTiff mt;
        ErrorCapture cap;
        const auto rowOf = [fill](uint32_t r)
        {
            return std::vector<uint8_t>(
                2, static_cast<uint8_t>(fill ^ static_cast<uint8_t>(r * 0x11)));
        };
        {
            auto tif = adopt(mt.open("wl", cap.options()));
            ASSERT_NE(tif, nullptr);
            TIFF *t = tif.get();
            const FlushCase c{"Fax3", COMPRESSION_CCITTFAX3, 1, true};
            ASSERT_NO_FATAL_FAILURE(setFlushImage(t, c));
            for (uint32_t r = 0; r < kFlushRows; r++)
            {
                ASSERT_EQ(TIFFWriteScanline(t, rowOf(r).data(), r, 0), 1);
                if (r == 1)
                {
                    ASSERT_EQ(TIFFFlushData(t), 1);
                }
            }
        }
        ASSERT_TRUE(cap.errors().empty()) << cap.errors()[0];
        auto tif = adopt(mt.open("r", cap.options()));
        ASSERT_NE(tif, nullptr);
        std::vector<uint8_t> back(2);
        for (uint32_t r = 0; r < kFlushRows; r++)
        {
            ASSERT_EQ(TIFFReadScanline(tif.get(), back.data(), r, 0), 1)
                << "row " << r;
            EXPECT_EQ(back, rowOf(r)) << "row " << r;
        }
    }
}

/*
 * JPEG with subsampled YCbCr data, written raw: TIFFFlushData() finishes
 * the strip, which releases libjpeg's per-image storage, and the next row
 * was encoded into it (heap-use-after-free).
 */
TEST(ScanlineAfterFlushJpeg, SubsampledYCbCrRowAfterFlushIsRefused)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_JPEG))
    {
        GTEST_SKIP() << "JPEG codec not configured";
    }
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_JPEG), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 32u), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, 32u), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 32u), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 3), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_YCBCR), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_YCBCRSUBSAMPLING, 2, 1), 1);
    std::vector<uint8_t> row(static_cast<size_t>(TIFFScanlineSize(t)), 0x80);
    ASSERT_EQ(TIFFWriteScanline(t, row.data(), 0, 0), 1);
    ASSERT_EQ(TIFFWriteScanline(t, row.data(), 1, 0), 1);
    TIFFFlushData(t);
    EXPECT_EQ(TIFFWriteScanline(t, row.data(), 2, 0), -1);
    EXPECT_TRUE(cap.errorsContain("Cannot continue strip 0 at row 2"));
}

/*
 * A raw strip write leaves the encoder unset.  A scanline for a later row
 * of the same strip cannot be encoded: starting the strip again would
 * replace the raw data with an empty stream when the strip is finished.
 * It is refused and the raw data stays.
 */
TEST(ScanlineAfterStripCallMiddleRow, RawStripKeptWhenRowIsRefused)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_ADOBE_DEFLATE))
    {
        GTEST_SKIP() << "Deflate codec not configured";
    }
    MemoryTiff mt;
    ErrorCapture cap;
    const FlushCase c{"AdobeDeflate", COMPRESSION_ADOBE_DEFLATE, 8, false};
    {
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_NO_FATAL_FAILURE(setFlushImage(t, c));
        uint8_t raw[3] = {1, 2, 3};
        ASSERT_EQ(TIFFWriteRawStrip(t, 0, raw, 3), 3);
        EXPECT_EQ(TIFFWriteScanline(t, flushRow(t, 1).data(), 1, 0), -1);
        EXPECT_TRUE(cap.errorsContain("Cannot continue strip 0 at row 1"));
    }
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFGetStrileByteCount(tif.get(), 0), 3u);
}

/* ===================================================================
 * Writing a strip while TIFFWriteScanline() has one pending
 * =================================================================== */

/*
 * A strip written by scanlines is held in the raw buffer until the next
 * strip starts.  TIFFWriteEncodedStrip() discarded it (it reset the buffer
 * and the codec's post-encode flag), and TIFFWriteRawStrip() left it to be
 * written to the strip it selected.  Both now finish the pending strip
 * first, and both strips read back.
 */
struct SwitchCase
{
    std::string label;
    uint16_t compression;
    bool raw; /* TIFFWriteRawStrip() rather than TIFFWriteEncodedStrip() */
};

void PrintTo(const SwitchCase &c, std::ostream *os) { *os << c.label; }

class StripWriteAfterScanlines : public ::testing::TestWithParam<SwitchCase>
{
};

TEST_P(StripWriteAfterScanlines, PendingStripIsKept)
{
    const SwitchCase &c = GetParam();
    if (!TIFFIsCODECConfigured(c.compression))
    {
        GTEST_SKIP() << "codec not configured";
    }
    constexpr uint32_t kWidth = 16;
    constexpr uint32_t kRps = 2;
    std::vector<uint8_t> second(size_t{kWidth} * kRps, 0x77);
    MemoryTiff mt;
    ErrorCapture cap;
    {
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, c.compression), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, kWidth), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, 2 * kRps), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, kRps), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK),
                  1);
        for (uint32_t row = 0; row < kRps; row++)
        {
            std::vector<uint8_t> line(kWidth, static_cast<uint8_t>(0x11 + row));
            ASSERT_EQ(TIFFWriteScanline(t, line.data(), row, 0), 1);
        }
        const auto size = static_cast<tmsize_t>(second.size());
        if (c.raw)
        {
            ASSERT_EQ(TIFFWriteRawStrip(t, 1, second.data(), size), size);
        }
        else
        {
            ASSERT_EQ(TIFFWriteEncodedStrip(t, 1, second.data(), size), size);
        }
    }
    ASSERT_TRUE(cap.errors().empty()) << cap.errors()[0];
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> line(kWidth);
    for (uint32_t row = 0; row < 2 * kRps; row++)
    {
        ASSERT_EQ(TIFFReadScanline(tif.get(), line.data(), row, 0), 1)
            << "row " << row;
        EXPECT_EQ(line,
                  std::vector<uint8_t>(
                      kWidth, row < kRps ? static_cast<uint8_t>(0x11 + row)
                                         : uint8_t{0x77}))
            << "row " << row;
    }
}

INSTANTIATE_TEST_SUITE_P(
    ScanlineIO, StripWriteAfterScanlines,
    ::testing::Values(SwitchCase{"EncodedNone", COMPRESSION_NONE, false},
                      SwitchCase{"EncodedAdobeDeflate",
                                 COMPRESSION_ADOBE_DEFLATE, false},
                      SwitchCase{"EncodedLzw", COMPRESSION_LZW, false},
                      SwitchCase{"RawNone", COMPRESSION_NONE, true}),
    [](const ::testing::TestParamInfo<SwitchCase> &i)
    { return i.param.label; });

/* ===================================================================
 * Growing the image with TIFFWriteScanline(): geometry kept consistent
 * =================================================================== */

/* A one-row-per-strip image, without writing anything. */
void setGrowingImage(TIFF *t, uint16_t compression)
{
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_COMPRESSION, compression), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 16u), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, 1u), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 1u), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
    ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK), 1);
}

/*
 * The strips-per-image count was refreshed only when TIFFWriteScanline()
 * itself extended ImageLength.  With ImageLength extended by
 * TIFFSetField() first, the next sequential row looked like a seek within
 * the strip and failed with "does not support random access".
 */
TEST(ScanlineIOGrowing, ImageLengthExtendedWithSetField)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        GTEST_SKIP() << "LZW codec not configured";
    }
    MemoryTiff mt;
    ErrorCapture cap;
    {
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_NO_FATAL_FAILURE(setGrowingImage(t, COMPRESSION_LZW));
        std::vector<uint8_t> row(16, 0x11);
        ASSERT_EQ(TIFFWriteScanline(t, row.data(), 0, 0), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, 3u), 1);
        for (uint32_t r = 1; r < 3; r++)
        {
            std::fill(row.begin(), row.end(),
                      static_cast<uint8_t>(0x11 * (r + 1)));
            ASSERT_EQ(TIFFWriteScanline(t, row.data(), r, 0), 1) << "row " << r;
        }
    }
    ASSERT_TRUE(cap.errors().empty()) << cap.errors()[0];
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> back(16);
    for (uint32_t r = 0; r < 3; r++)
    {
        ASSERT_EQ(TIFFReadScanline(tif.get(), back.data(), r, 0), 1)
            << "row " << r;
        EXPECT_EQ(back, std::vector<uint8_t>(
                            16, static_cast<uint8_t>(0x11 * (r + 1))))
            << "row " << r;
    }
}

/* Row 2**32-1 would make ImageLength wrap to zero: it is refused, and
 * ImageLength is unchanged. */
TEST(ScanlineIOGrowing, LastRowNumberIsRefused)
{
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    ASSERT_NO_FATAL_FAILURE(setGrowingImage(t, COMPRESSION_NONE));
    std::vector<uint8_t> row(16, 0x11);
    EXPECT_EQ(TIFFWriteScanline(t, row.data(), UINT32_MAX, 0), -1);
    uint32_t length = 0;
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_IMAGELENGTH, &length), 1);
    EXPECT_EQ(length, 1u);
}

/*
 * When the strip arrays cannot grow, TIFFGrowStrips() set the strip count
 * to zero, so the strip already pending could no longer be written, and
 * ImageLength had already been extended.  The count, ImageLength and the
 * pending strip are now kept.
 */
TEST(ScanlineIOGrowing, FailedGrowthKeepsThePendingStrip)
{
    MemoryTiff mt;
    ErrorCapture cap;
    TIFFOpenOptionsSetMaxCumulatedMemAlloc(cap.options(), 1024 * 1024);
    {
        auto tif = adopt(mt.open("wl", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        ASSERT_NO_FATAL_FAILURE(setGrowingImage(t, COMPRESSION_NONE));
        std::vector<uint8_t> row(16, 0x11);
        ASSERT_EQ(TIFFWriteScanline(t, row.data(), 0, 0), 1);
        /* Two arrays of 16 MiB: beyond the 1 MiB limit. */
        EXPECT_EQ(TIFFWriteScanline(t, row.data(), 2000000, 0), -1);
        EXPECT_EQ(TIFFNumberOfStrips(t), 1u);
        uint32_t length = 0;
        ASSERT_EQ(TIFFGetField(t, TIFFTAG_IMAGELENGTH, &length), 1);
        EXPECT_EQ(length, 1u);
    }
    ErrorCapture readCap;
    auto tif = adopt(mt.open("r", readCap.options()));
    ASSERT_NE(tif, nullptr);
    std::vector<uint8_t> back(16);
    ASSERT_EQ(TIFFReadScanline(tif.get(), back.data(), 0, 0), 1);
    EXPECT_EQ(back, std::vector<uint8_t>(16, 0x11));
}

} // namespace

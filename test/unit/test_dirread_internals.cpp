// Unit tests for the static range-check helpers in tif_dirread.c, and for
// the element counts that bound the directory's arrays (td_extrasamples,
// td_stripoffsetbyteallocsize and td_dirdatasize_Nalloc), which the
// optional counted_by annotations rely on.
//
// This translation unit #includes libtiff/tif_dirread.c directly (compiled
// as C++) so the tests can call its static functions.  The pattern works
// because this object precedes the libtiff static archive on the link line
// and defines every symbol tif_dirread.c.o provides, so the linker never
// pulls that archive member (no duplicate symbols).  Caveats: tests must be
// linked statically against the archive, unity builds must stay disabled for
// this target, and the included file must remain compilable as C++.  See
// doc/sphinx/project/unit-tests.rst.

#include "tif_dirread.c" // NOLINT(bugprone-suspicious-include)

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <vector>

#include "raw_tiff.h"
#include "tiff_test_support.h"

namespace
{

constexpr TIFFReadDirEntryErr kOk = TIFFReadDirEntryErrOk;
constexpr TIFFReadDirEntryErr kRange = TIFFReadDirEntryErrRange;

TEST(DirreadCheckRange, ByteSbyte)
{
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteSbyte(-128), kRange);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteSbyte(-1), kRange);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteSbyte(0), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteSbyte(127), kOk);
}

TEST(DirreadCheckRange, ByteShort)
{
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteShort(0), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteShort(255), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteShort(256), kRange);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteShort(UINT16_MAX), kRange);
}

TEST(DirreadCheckRange, ByteLong8)
{
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteLong8(0), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteLong8(255), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteLong8(256), kRange);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeByteLong8(UINT64_MAX), kRange);
}

TEST(DirreadCheckRange, SbyteByte)
{
    EXPECT_EQ(TIFFReadDirEntryCheckRangeSbyteByte(0), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeSbyteByte(127), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeSbyteByte(128), kRange);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeSbyteByte(255), kRange);
}

TEST(DirreadCheckRange, ShortLong)
{
    EXPECT_EQ(TIFFReadDirEntryCheckRangeShortLong(0), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeShortLong(65535), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeShortLong(65536), kRange);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeShortLong(UINT32_MAX), kRange);
}

TEST(DirreadCheckRange, LongSlong8)
{
    EXPECT_EQ(TIFFReadDirEntryCheckRangeLongSlong8(-1), kRange);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeLongSlong8(INT64_MIN), kRange);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeLongSlong8(0), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeLongSlong8((int64_t)UINT32_MAX), kOk);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeLongSlong8((int64_t)UINT32_MAX + 1),
              kRange);
    EXPECT_EQ(TIFFReadDirEntryCheckRangeLongSlong8(INT64_MAX), kRange);
}

/* ===================================================================
 * Strile array capacity (td_stripoffsetbyteallocsize)
 * =================================================================== */

TEST(StrileArrayCapacity, OtherArrayNullTakesNewLength)
{
    TIFFDirectory td = {};
    td.td_stripoffsetbyteallocsize = 3;
    _TIFFSetStrileArrayCapacity(&td, nullptr, 8);
    EXPECT_EQ(td.td_stripoffsetbyteallocsize, 8u);
    _TIFFSetStrileArrayCapacity(&td, nullptr, 2);
    EXPECT_EQ(td.td_stripoffsetbyteallocsize, 2u);
}

TEST(StrileArrayCapacity, OtherArrayKeepsTheSmallerCapacity)
{
    TIFFDirectory td = {};
    uint64_t other[4] = {};
    /* The other array holds 4 entries: a longer new array cannot raise
     * the shared capacity above that. */
    td.td_stripoffsetbyteallocsize = 4;
    _TIFFSetStrileArrayCapacity(&td, other, 8);
    EXPECT_EQ(td.td_stripoffsetbyteallocsize, 4u);
    /* A shorter new array lowers it. */
    _TIFFSetStrileArrayCapacity(&td, other, 2);
    EXPECT_EQ(td.td_stripoffsetbyteallocsize, 2u);
}

/* A greyscale image of `length` rows of `width` bytes, one strip per
 * `rowsPerStrip` rows, written into mem. */
void writeStrips(tifftest::MemoryTiff &mem, uint32_t width, uint32_t length,
                 uint32_t rowsPerStrip)
{
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                           uint16_t{PHOTOMETRIC_MINISBLACK}),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, rowsPerStrip), 1);
    const std::vector<uint8_t> row(width, 0x55);
    for (uint32_t r = 0; r < length; r++)
    {
        ASSERT_EQ(
            TIFFWriteScanline(tif, const_cast<uint8_t *>(row.data()), r, 0), 1);
    }
    /* TIFFSetupStrips() allocated both arrays for every strip. */
    EXPECT_EQ(tif->tif_dir.td_stripoffsetbyteallocsize,
              tif->tif_dir.td_nstrips);
    TIFFClose(tif);
}

TEST(StrileArrayCapacity, MatchesStripCountInEveryLoadingMode)
{
    tifftest::MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeStrips(mem, 16, 8, 1));
    for (const char *mode : {"r", "rD", "rO"})
    {
        SCOPED_TRACE(mode);
        TIFF *tif = mem.open(mode);
        ASSERT_NE(tif, nullptr);
        ASSERT_EQ(tif->tif_dir.td_nstrips, 8u);
        /* Load the arrays, all at once or (lazily) up to the last strip. */
        EXPECT_EQ(TIFFGetStrileByteCount(tif, 7), 16u);
        EXPECT_NE(tif->tif_dir.td_stripoffset_p, nullptr);
        EXPECT_NE(tif->tif_dir.td_stripbytecount_p, nullptr);
        EXPECT_EQ(tif->tif_dir.td_stripoffsetbyteallocsize, 8u);
        TIFFClose(tif);
    }
}

TEST(StrileArrayCapacity, MatchesStripCountAfterChopping)
{
    /* A single strip of twice the configured strip size (at least two
     * rows), which reading with chopping splits. */
    constexpr uint32_t kWidth = 128;
    constexpr uint64_t kMaxBytes = 64 * 1024 * 1024;
    const uint64_t rows =
        std::max<uint64_t>(2, 2 * (uint64_t)STRIP_SIZE_DEFAULT / kWidth);
    if (rows * kWidth > kMaxBytes)
    {
        GTEST_SKIP() << "STRIP_SIZE_DEFAULT is too large for this test";
    }
    tifftest::MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(
        writeStrips(mem, kWidth, (uint32_t)rows, (uint32_t)rows));
    TIFF *tif = mem.open("rC");
    ASSERT_NE(tif, nullptr);
    ASSERT_GT(tif->tif_dir.td_nstrips, 1u);
    EXPECT_NE(tif->tif_flags & TIFF_CHOPPEDUPARRAYS, 0u);
    EXPECT_EQ(tif->tif_dir.td_stripoffsetbyteallocsize,
              tif->tif_dir.td_nstrips);
    TIFFClose(tif);
}

TEST(StrileArrayCapacity, MatchesStripCountAfterEstimatingByteCounts)
{
    /* A single-strip file without StripByteCounts: the byte count array
     * is allocated by EstimateStripByteCounts(). */
    const uint8_t pixels[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    tifftest::RawTiff raw(tifftest::RawTiff::ByteOrder::little,
                          tifftest::RawTiff::Variant::classic);
    const uint64_t strip = raw.addData(pixels, sizeof(pixels));
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {4}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {2}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_MINISBLACK}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {2}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(strip)}),
    });
    tifftest::MemoryTiff mem;
    mem.data() = raw.bytes();
    tifftest::ErrorCapture cap;
    TIFF *tif = mem.open("r", cap.options());
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFGetStrileByteCount(tif, 0), sizeof(pixels));
    EXPECT_EQ(tif->tif_dir.td_stripoffsetbyteallocsize, 1u);
    TIFFClose(tif);
}

TEST(StrileArrayCapacity, FollowsStripsAddedWhileWriting)
{
    /* Writing past ImageLength adds strips with TIFFGrowStrips(). */
    tifftest::MemoryTiff mem;
    TIFF *tif = mem.open("w");
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 16u), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 2u), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                           uint16_t{PHOTOMETRIC_MINISBLACK}),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1u), 1);
    std::vector<uint8_t> row(16, 0x55);
    for (uint32_t r = 0; r < 6; r++)
    {
        ASSERT_EQ(TIFFWriteScanline(tif, row.data(), r, 0), 1) << "row " << r;
    }
    EXPECT_EQ(tif->tif_dir.td_nstrips, 6u);
    EXPECT_EQ(tif->tif_dir.td_stripoffsetbyteallocsize, 6u);
    TIFFClose(tif);
}

TEST(StrileArrayCapacity, IsZeroWhenNeitherArrayIsAllocated)
{
    /* Each strile array needs 8 * 1024 bytes, above the single allocation
     * limit, so TIFFSetupStrips() allocates neither. */
    tifftest::ErrorCapture cap;
    TIFFOpenOptionsSetMaxSingleMemAlloc(cap.options(), 4096);
    tifftest::MemoryTiff mem;
    TIFF *tif = mem.open("w", cap.options());
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 1u), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 1024u), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                           uint16_t{PHOTOMETRIC_MINISBLACK}),
              1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 1u), 1);
    uint8_t row[1] = {0};
    EXPECT_EQ(TIFFWriteScanline(tif, row, 0, 0), -1);
    EXPECT_FALSE(cap.errors().empty());
    EXPECT_EQ(tif->tif_dir.td_stripoffset_p, nullptr);
    EXPECT_EQ(tif->tif_dir.td_stripbytecount_p, nullptr);
    EXPECT_EQ(tif->tif_dir.td_stripoffsetbyteallocsize, 0u);
    TIFFClose(tif);
}

/* ===================================================================
 * ExtraSamples added for samples beyond the photometric channels
 * =================================================================== */

TEST(ExtraSamplesFixup, CountMatchesTheNewArray)
{
    /* RGB with five samples and one ExtraSamples entry: the reader adds
     * one more unspecified extra sample. */
    const uint8_t pixels[5] = {1, 2, 3, 4, 5};
    tifftest::RawTiff raw(tifftest::RawTiff::ByteOrder::little,
                          tifftest::RawTiff::Variant::classic);
    const uint64_t strip = raw.addData(pixels, sizeof(pixels));
    raw.addIfd({
        raw.entryLong(TIFFTAG_IMAGEWIDTH, {1}),
        raw.entryLong(TIFFTAG_IMAGELENGTH, {1}),
        raw.entryShort(TIFFTAG_BITSPERSAMPLE, {8, 8, 8, 8, 8}),
        raw.entryShort(TIFFTAG_PHOTOMETRIC, {PHOTOMETRIC_RGB}),
        raw.entryLong(TIFFTAG_STRIPOFFSETS, {static_cast<uint32_t>(strip)}),
        raw.entryShort(TIFFTAG_SAMPLESPERPIXEL, {5}),
        raw.entryLong(TIFFTAG_ROWSPERSTRIP, {1}),
        raw.entryLong(TIFFTAG_STRIPBYTECOUNTS, {5}),
        raw.entryShort(TIFFTAG_EXTRASAMPLES, {EXTRASAMPLE_ASSOCALPHA}),
    });
    tifftest::MemoryTiff mem;
    mem.data() = raw.bytes();
    tifftest::ErrorCapture cap;
    TIFF *tif = mem.open("r", cap.options());
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(tif->tif_dir.td_extrasamples, 2u);
    ASSERT_NE(tif->tif_dir.td_sampleinfo, nullptr);
    EXPECT_EQ(tif->tif_dir.td_sampleinfo[0], EXTRASAMPLE_ASSOCALPHA);
    EXPECT_EQ(tif->tif_dir.td_sampleinfo[1], EXTRASAMPLE_UNSPECIFIED);
    TIFFClose(tif);
}

/* ===================================================================
 * External IFD data ranges (td_dirdatasize_offsets)
 * =================================================================== */

TEST(IfdDataRanges, CapacityIsTheEntryCount)
{
    tifftest::MemoryTiff mem;
    ASSERT_NO_FATAL_FAILURE(writeStrips(mem, 16, 8, 1));
    TIFF *tif = mem.open("r");
    ASSERT_NE(tif, nullptr);
    const uint32_t entries = tif->tif_dir.td_dirdatasize_Nalloc;
    EXPECT_GT(entries, 0u);
    /* Only the 8-entry strip arrays are stored outside the IFD. */
    EXPECT_EQ(tif->tif_dir.td_dirdatasize_Noffsets, 2u);
    EXPECT_LE(tif->tif_dir.td_dirdatasize_Noffsets, entries);
    TIFFClose(tif);
}

TEST(IfdDataRanges, RecordsOnlyWhileThereIsRoom)
{
    TIFF tif = {};
    TIFFEntryOffsetAndLength ranges[1] = {};
    tif.tif_dir.td_dirdatasize_offsets = ranges;
    tif.tif_dir.td_dirdatasize_Nalloc = 1;

    TIFFDirEntry dp = {};
    dp.tdir_tag = TIFFTAG_STRIPOFFSETS;
    dp.tdir_type = TIFF_LONG;
    dp.tdir_count = 4;
    dp.tdir_offset.toff_long = 1000;

    /* An inline value is not recorded. */
    TIFFDirEntry inl = dp;
    inl.tdir_count = 1;
    EXPECT_TRUE(EvaluateIFDdatasizeReading(&tif, &inl));
    EXPECT_EQ(tif.tif_dir.td_dirdatasize_Noffsets, 0u);

    EXPECT_TRUE(EvaluateIFDdatasizeReading(&tif, &dp));
    EXPECT_EQ(tif.tif_dir.td_dirdatasize_Noffsets, 1u);
    EXPECT_EQ(ranges[0].offset, 1000u);
    EXPECT_EQ(ranges[0].length, 16u);

    EXPECT_EQ(tif.tif_dir.td_dirdatasize_read, 16u);

    /* No room for a second range: rejected, and nothing is changed. */
    tifftest::GlobalDiagnostics diags;
    dp.tdir_offset.toff_long = 2000;
    EXPECT_FALSE(EvaluateIFDdatasizeReading(&tif, &dp));
    EXPECT_EQ(tif.tif_dir.td_dirdatasize_Noffsets, 1u);
    EXPECT_EQ(tif.tif_dir.td_dirdatasize_read, 16u);
    EXPECT_EQ(ranges[0].offset, 1000u);
    EXPECT_EQ(ranges[0].length, 16u);
    EXPECT_TRUE(tifftest::GlobalDiagnostics::errorsContain(
        "Too many IFD entries with external data"));
}

} // namespace

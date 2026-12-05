// Unit tests for the static range-check helpers in tif_dirread.c.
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

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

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

TEST(DirreadTerminateASCII, ChecksLengthBeforeAddingTerminator)
{
    tifftest::MemoryTiff mem;
    tifftest::ErrorCapture capture;
    TIFFOpenOptionsSetMaxSingleMemAlloc(capture.options(), 1024 * 1024);
    std::unique_ptr<TIFF, decltype(&TIFFClose)> tif(
        mem.open("w", capture.options()), TIFFClose);
    ASSERT_NE(tif, nullptr);
    const uint8_t data[] = {'a', 'b'};

    auto *empty = TIFFCopyTerminatedASCII(tif.get(), "test", nullptr, 0);
    ASSERT_NE(empty, nullptr);
    EXPECT_EQ(empty[0], 0);
    _TIFFfreeExt(tif.get(), empty);

    auto *copy = TIFFCopyTerminatedASCII(tif.get(), "test", data, sizeof(data));
    ASSERT_NE(copy, nullptr);
    EXPECT_EQ(copy[0], 'a');
    EXPECT_EQ(copy[1], 'b');
    EXPECT_EQ(copy[2], 0);
    _TIFFfreeExt(tif.get(), copy);

    const uint64_t max = TIFF_TMSIZE_T_MAX;
    EXPECT_EQ(TIFFCopyTerminatedASCII(tif.get(), "test", data, max - 1),
              nullptr);
    EXPECT_TRUE(capture.errorsContain("limit defined in open options"));
    EXPECT_EQ(TIFFCopyTerminatedASCII(tif.get(), "test", data, max), nullptr);
    EXPECT_TRUE(capture.errorsContain("too long to terminate"));
}

/* True if any error captured after the first `from` contains substr. */
bool errorsSinceContain(tifftest::ErrorCapture &capture, size_t from,
                        const char *substr)
{
    const std::vector<std::string> &errors = capture.errors();
    for (size_t i = from; i < errors.size(); i++)
    {
        if (errors[i].find(substr) != std::string::npos)
        {
            return true;
        }
    }
    return false;
}

// _TIFFMergeFields() (tif_dirinfo.c, reached through the tiff_unit archive)
// must check that the existing plus the new field count fits in tmsize_t
// before it grows the table (#1002).  Neither call reads the descriptors,
// because both fail before the merge loop.
TEST(MergeFieldsCount, ChecksTotalBeforeAllocating)
{
    tifftest::MemoryTiff mem;
    tifftest::ErrorCapture capture;
    TIFFOpenOptionsSetMaxSingleMemAlloc(capture.options(), 1024 * 1024);
    std::unique_ptr<TIFF, decltype(&TIFFClose)> tif(
        mem.open("w", capture.options()), TIFFClose);
    ASSERT_NE(tif, nullptr);
    const size_t nfields = tif->tif_nfields;
    TIFFField *const *const fields = tif->tif_fields;
    ASSERT_GT(nfields, 0u);
    const TIFFField unused[1] = {};
    const uint64_t room = (uint64_t)TIFF_TMSIZE_T_MAX - nfields;

    // The largest representable total reaches the allocator, which rejects
    // it (overflow of the byte size on 32-bit, the open-options limit on
    // 64-bit).
    size_t from = capture.errors().size();
    const uint32_t fits =
        room < UINT32_MAX ? static_cast<uint32_t>(room) : UINT32_MAX;
    EXPECT_EQ(_TIFFMergeFields(tif.get(), unused, fits), 0);
    EXPECT_TRUE(errorsSinceContain(capture, from, "fields array"));
    EXPECT_FALSE(errorsSinceContain(capture, from, "Field count is too large"));

    // One more is only possible where tmsize_t is 32 bits wide.
    if (room < UINT32_MAX)
    {
        from = capture.errors().size();
        EXPECT_EQ(_TIFFMergeFields(tif.get(), unused,
                                   static_cast<uint32_t>(room + 1)),
                  0);
        EXPECT_TRUE(
            errorsSinceContain(capture, from, "Field count is too large"));
        EXPECT_FALSE(errorsSinceContain(capture, from, "fields array"));
    }

    // Failure leaves the existing table in place.
    EXPECT_EQ(tif->tif_nfields, nfields);
    EXPECT_EQ(tif->tif_fields, fields);
}

} // namespace

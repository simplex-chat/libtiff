/*
 * Black-box tests of the thumbnail command-line tool (tools/thumbnail.c),
 * run as a child process through tool_runner.h.  (The tiffcp suite also
 * runs thumbnail as one stage of a pipeline.)
 *
 * For each directory of a bilevel input, thumbnail writes an 8-bit
 * min-is-white reduced-resolution image (216 x 274 by default) to the
 * main IFD chain, and a copy of the original image as its SubIFD.
 * thumbnail has no help option: -h sets the thumbnail height.
 *
 * Pinned departures from the usual command-line contract:
 *  - an unknown -c contrast keyword silently selects "exp";
 *  - the output is created before the input is opened, so a missing
 *    input exits 2 and leaves an empty output file behind;
 *  - every successful run prints debugging lines ("rastersize=...",
 *    "bpr=...") on stderr;
 *  - an input that is not bilevel, and -w 0, fail with exit 1 and no
 *    message.
 *
 * Files are named "tool_thumbnail_<test>_*" in the working directory and
 * removed before and after each test.
 */

#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_image_compare.h"
#include "tiffio.h"
#include "tool_cli.h"
#include "tool_runner.h"

using tifftest::contains;
using tifftest::directoryCount;
using tifftest::failsWith;
using tifftest::imagePath;
using tifftest::runTool;
using tifftest::ScratchFiles;
using tifftest::showsUsage;
using tifftest::Stream;
using tifftest::ToolResult;

namespace
{

const char *const kUsage = "usage: thumbnail [options] input.tif output.tif";
const char *const kBilevel = "miniswhite-1c-1b.tiff";

/* Geometry and tags of the current directory of an open file. */
struct DirInfo
{
    uint32_t width = 0;
    uint32_t length = 0;
    uint16_t bitsPerSample = 0;
    uint16_t photometric = 0;
    uint32_t subfileType = 0;
};

DirInfo dirInfo(TIFF *tif)
{
    DirInfo info;
    TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &info.width);
    TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &info.length);
    TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE, &info.bitsPerSample);
    TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &info.photometric);
    TIFFGetFieldDefaulted(tif, TIFFTAG_SUBFILETYPE, &info.subfileType);
    return info;
}

/* The info of directory 0 of @p path. */
DirInfo firstDirInfo(const std::string &path)
{
    DirInfo info;
    TIFF *tif = TIFFOpen(path.c_str(), "r");
    if (tif != nullptr)
    {
        info = dirInfo(tif);
        TIFFClose(tif);
    }
    return info;
}

/* Every decoded scanline of the current directory, concatenated. */
std::vector<uint8_t> scanlines(TIFF *tif)
{
    std::vector<uint8_t> all;
    uint32_t length = 0;
    TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &length);
    std::vector<uint8_t> line(static_cast<size_t>(TIFFScanlineSize(tif)));
    for (uint32_t row = 0; row < length; row++)
    {
        if (TIFFReadScanline(tif, line.data(), row, 0) < 0)
        {
            ADD_FAILURE() << "cannot read row " << row;
            break;
        }
        all.insert(all.end(), line.begin(), line.end());
    }
    return all;
}

void runThumbnailOk(const std::vector<std::string> &args)
{
    const ToolResult result = runTool("thumbnail", args);
    ASSERT_EQ(result.exitCode, 0) << "thumbnail failed; stderr:\n"
                                  << result.errors;
    EXPECT_FALSE(result.signalled);
}

} // namespace

/* ----------------------------- thumbnail CLI ----------------------------- */

TEST(ThumbnailCli, NoArgumentsShowsUsageAndFails)
{
    EXPECT_TRUE(showsUsage(runTool("thumbnail", {}), 1, Stream::Err, kUsage));
}

TEST(ThumbnailCli, HIsHeightNotHelp)
{
    const ToolResult result = runTool("thumbnail", {"-h"});
    EXPECT_TRUE(showsUsage(result, 1, Stream::Err, kUsage));
    EXPECT_TRUE(tifftest::getoptMentions(result.errors, 'h')) << result.errors;
}

TEST(ThumbnailCli, UnknownOptionShowsUsageAndFails)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_thumbnail_unknown_out.tif");
    EXPECT_TRUE(
        showsUsage(runTool("thumbnail", {"-Q", imagePath(kBilevel), out}), 1,
                   Stream::Err, kUsage));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(ThumbnailCli, MissingOptionValueShowsUsageAndFails)
{
    EXPECT_TRUE(
        showsUsage(runTool("thumbnail", {"-w"}), 1, Stream::Err, kUsage));
}

TEST(ThumbnailCli, OneOperandShowsUsageAndFails)
{
    EXPECT_TRUE(
        showsUsage(runTool("thumbnail", {"in.tif"}), 1, Stream::Err, kUsage));
}

TEST(ThumbnailCli, ThreeOperandsShowUsageAndFail)
{
    EXPECT_TRUE(showsUsage(runTool("thumbnail", {"a.tif", "b.tif", "c.tif"}), 1,
                           Stream::Err, kUsage));
}

TEST(ThumbnailCli, NegativeWidthShowsUsageAndFails)
{
    EXPECT_TRUE(showsUsage(runTool("thumbnail", {"-w", "-1", "a.tif", "b.tif"}),
                           1, Stream::Err, kUsage));
}

TEST(ThumbnailCli, ZeroWidthFailsWithoutAMessage)
{
    /* Characterisation: the zero thumbnail size is only detected
     * after the output has been created, and nothing is printed. */
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_thumbnail_zero_out.tif");
    const ToolResult result =
        runTool("thumbnail", {"-w", "0", imagePath(kBilevel), out});
    EXPECT_EQ(result.exitCode, 1);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(result.errors.empty()) << result.errors;
}

TEST(ThumbnailCli, UnknownContrastIsAccepted)
{
    /* Characterisation: an unrecognised -c keyword means "exp". */
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_thumbnail_contrast_out.tif");
    runThumbnailOk({"-c", "bogus", imagePath(kBilevel), out});
    EXPECT_EQ(directoryCount(out), 1u);
}

TEST(ThumbnailCli, MissingInputExitsTwoAndLeavesOutput)
{
    /* Characterisation: the output is created before the input is
     * opened, and is left behind. */
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_thumbnail_missing_out.tif");
    EXPECT_TRUE(
        failsWith(runTool("thumbnail", {"tool_thumbnail_no_such.tif", out}), 2,
                  "tool_thumbnail_no_such.tif"));
    EXPECT_TRUE(tifftest::fileExists(out));
}

TEST(ThumbnailCli, UnwritableOutputExitsTwo)
{
    EXPECT_TRUE(
        failsWith(runTool("thumbnail", {imagePath(kBilevel),
                                        "tool_thumbnail_no_such_dir/out.tif"}),
                  2, "tool_thumbnail_no_such_dir/out.tif"));
}

TEST(ThumbnailCli, NonBilevelInputFailsWithoutAMessage)
{
    /* Characterisation: rejected without any diagnostic. */
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_thumbnail_grey_out.tif");
    const ToolResult result =
        runTool("thumbnail", {imagePath("minisblack-1c-8b.tiff"), out});
    EXPECT_EQ(result.exitCode, 1);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(result.errors.empty()) << result.errors;
}

TEST(ThumbnailCli, SuccessPrintsDebuggingOutput)
{
    /* Characterisation: debugging output on every successful run. */
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_thumbnail_debug_out.tif");
    const ToolResult result = runTool("thumbnail", {imagePath(kBilevel), out});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(contains(result.errors, "rastersize=")) << result.errors;
    EXPECT_TRUE(result.output.empty()) << result.output;
}

/* --------------------------- thumbnail convert --------------------------- */

TEST(ThumbnailConvert, DefaultThumbnailIs216By274Grey)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_thumbnail_default_out.tif");
    runThumbnailOk({imagePath(kBilevel), out});
    const DirInfo info = firstDirInfo(out);
    EXPECT_EQ(info.width, 216u);
    EXPECT_EQ(info.length, 274u);
    EXPECT_EQ(info.bitsPerSample, 8);
    EXPECT_EQ(info.photometric, PHOTOMETRIC_MINISWHITE);
    EXPECT_EQ(info.subfileType, static_cast<uint32_t>(FILETYPE_REDUCEDIMAGE));
    EXPECT_TRUE(tifftest::structurallySound(out));
}

TEST(ThumbnailConvert, WidthAndHeightOptions)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_thumbnail_size_out.tif");
    runThumbnailOk({"-w", "32", "-h", "40", imagePath(kBilevel), out});
    const DirInfo info = firstDirInfo(out);
    EXPECT_EQ(info.width, 32u);
    EXPECT_EQ(info.length, 40u);
}

TEST(ThumbnailConvert, OriginalImageIsCopiedToTheSubIfd)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_thumbnail_subifd_out.tif");
    runThumbnailOk({imagePath(kBilevel), out});

    TIFF *source = TIFFOpen(imagePath(kBilevel).c_str(), "r");
    TIFF *result = TIFFOpen(out.c_str(), "r");
    ASSERT_NE(source, nullptr);
    ASSERT_NE(result, nullptr);
    uint16_t count = 0;
    toff_t *offsets = nullptr;
    ASSERT_EQ(TIFFGetField(result, TIFFTAG_SUBIFD, &count, &offsets), 1);
    ASSERT_EQ(count, 1);
    ASSERT_EQ(TIFFSetSubDirectory(result, offsets[0]), 1);

    const DirInfo copied = dirInfo(result);
    const DirInfo original = dirInfo(source);
    EXPECT_EQ(copied.width, original.width);
    EXPECT_EQ(copied.length, original.length);
    EXPECT_EQ(copied.bitsPerSample, 1);
    EXPECT_EQ(scanlines(result), scanlines(source));
    TIFFClose(source);
    TIFFClose(result);
}

TEST(ThumbnailConvert, OneThumbnailPerDirectory)
{
    ScratchFiles scratch;
    const std::string in = scratch.add("tool_thumbnail_two_pages_in.tif");
    const std::string out = scratch.add("tool_thumbnail_two_pages_out.tif");
    {
        TIFF *tif = TIFFOpen(in.c_str(), "w");
        ASSERT_NE(tif, nullptr);
        for (int page = 0; page < 2; page++)
        {
            uint8_t rows[4] = {0xF0, 0x0F, 0xAA, 0x55};
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, 8), 1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, 4), 1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 1), 1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1), 1);
            ASSERT_EQ(
                TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISWHITE),
                1);
            ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, 4), 1);
            ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0, rows, sizeof(rows)),
                      static_cast<tmsize_t>(sizeof(rows)));
            ASSERT_EQ(TIFFWriteDirectory(tif), 1);
        }
        TIFFClose(tif);
    }
    runThumbnailOk({"-w", "16", "-h", "8", in, out});
    EXPECT_EQ(directoryCount(out), 2u);
    EXPECT_TRUE(tifftest::structurallySound(out));
}

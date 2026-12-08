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
 * An input that is not bilevel is an error, and a failed run leaves no
 * output file behind.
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

TEST(ThumbnailCli, ZeroWidthShowsUsage)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_thumbnail_zerow_out.tif");
    EXPECT_TRUE(
        showsUsage(runTool("thumbnail", {"-w", "0", imagePath(kBilevel), out}),
                   1, Stream::Err, kUsage));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(ThumbnailCli, ZeroHeightShowsUsage)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_thumbnail_zeroh_out.tif");
    EXPECT_TRUE(
        showsUsage(runTool("thumbnail", {"-h", "0", imagePath(kBilevel), out}),
                   1, Stream::Err, kUsage));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(ThumbnailCli, UnknownContrastShowsUsage)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_thumbnail_contrast_out.tif");
    EXPECT_TRUE(showsUsage(
        runTool("thumbnail", {"-c", "bogus", imagePath(kBilevel), out}), 1,
        Stream::Err, kUsage));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(ThumbnailCli, MissingInputFailsWithoutOutput)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_thumbnail_missing_out.tif");
    EXPECT_TRUE(
        failsWith(runTool("thumbnail", {"tool_thumbnail_no_such.tif", out}), 1,
                  "tool_thumbnail_no_such.tif"));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(ThumbnailCli, UnwritableOutputFails)
{
    EXPECT_TRUE(
        failsWith(runTool("thumbnail", {imagePath(kBilevel),
                                        "tool_thumbnail_no_such_dir/out.tif"}),
                  1, "tool_thumbnail_no_such_dir/out.tif"));
}

TEST(ThumbnailCli, NonBilevelInputIsReported)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_thumbnail_grey_out.tif");
    EXPECT_TRUE(failsWith(
        runTool("thumbnail", {imagePath("minisblack-1c-8b.tiff"), out}), 1,
        "bilevel"));
    EXPECT_FALSE(tifftest::fileExists(out));
}

TEST(ThumbnailCli, SuccessIsQuiet)
{
    ScratchFiles scratch;
    const std::string out = scratch.add("tool_thumbnail_quiet_out.tif");
    for (const char *image : {kBilevel, "testfax4.tiff"})
    {
        const ToolResult result = runTool("thumbnail", {imagePath(image), out});
        EXPECT_EQ(result.exitCode, 0) << image;
        EXPECT_FALSE(result.signalled);
        EXPECT_TRUE(result.errors.empty()) << image << ": " << result.errors;
        EXPECT_TRUE(result.output.empty()) << result.output;
    }
}

/* --------------------------- thumbnail convert --------------------------- */

namespace
{

/* A thumbnail of an all-black bilevel page of @p width x @p length must be
 * fully black (255 in the min-is-white output) everywhere, whatever the
 * width of each filter window. */
void expectSolidBlackIsUniform(uint32_t width, uint32_t length,
                               uint32_t thumbWidth, uint32_t thumbLength)
{
    ScratchFiles scratch;
    const std::string in = scratch.add("tool_thumbnail_black_in.tif");
    const std::string out = scratch.add("tool_thumbnail_black_out.tif");
    {
        TIFF *tif = TIFFOpen(in.c_str(), "w");
        ASSERT_NE(tif, nullptr);
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, width);
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, length);
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, 1);
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, 1);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISWHITE);
        TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
        TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, length);
        std::vector<uint8_t> data(static_cast<size_t>((width + 7) / 8) * length,
                                  0xff);
        ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0, data.data(),
                                        static_cast<tmsize_t>(data.size())),
                  static_cast<tmsize_t>(data.size()));
        TIFFClose(tif);
    }
    runThumbnailOk({"-w", std::to_string(thumbWidth), "-h",
                    std::to_string(thumbLength), in, out});
    TIFF *tif = TIFFOpen(out.c_str(), "r");
    ASSERT_NE(tif, nullptr);
    const std::vector<uint8_t> pixels = scanlines(tif);
    TIFFClose(tif);
    ASSERT_EQ(pixels.size(), static_cast<size_t>(thumbWidth) * thumbLength);
    size_t notBlack = 0;
    for (const uint8_t value : pixels)
    {
        if (value != 255)
        {
            notBlack++;
        }
    }
    EXPECT_EQ(notBlack, 0u)
        << width << "x" << length << " -> " << thumbWidth << "x" << thumbLength;
}

} // namespace

TEST(ThumbnailConvert, SolidBlackIsUniform)
{
    /* 1080 = 5 x 216: every filter window is five pixels wide, and most
     * straddle a byte boundary. */
    expectSolidBlackIsUniform(1080, 300, 216, 40);
}

TEST(ThumbnailConvert, SolidBlackIsUniformForUnevenWindows)
{
    /* Widths that are not a multiple of the thumbnail width give windows
     * of two different widths. */
    expectSolidBlackIsUniform(1081, 300, 216, 40);
    expectSolidBlackIsUniform(2000, 300, 216, 40);
    expectSolidBlackIsUniform(2480, 100, 216, 40);
}

TEST(ThumbnailConvert, SolidBlackIsUniformWhenEnlarged)
{
    /* A page narrower than the thumbnail: windows of less than a pixel. */
    expectSolidBlackIsUniform(100, 300, 216, 40);
}

TEST(ThumbnailConvert, SolidBlackIsUniformForWideWindows)
{
    /* One window covering more than 255 whole bytes. */
    expectSolidBlackIsUniform(3000, 50, 1, 10);
}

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

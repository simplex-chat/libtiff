/*
 * Black-box tests of the tiffdump command-line tool (tools/tiffdump.c),
 * run as a child process through tool_runner.h.
 *
 * Replaces tiffdump.sh and the CMake add_reader_test(tiffdump ...): where
 * the script checked only the exit status, these tests pin the
 * discriminating lines of the dump (header magic and version, directory
 * banner, and representative tag entries with their type, count and
 * values).
 */

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_image_compare.h"
#include "tool_cli.h"
#include "tool_runner.h"

using tifftest::imagePath;
using tifftest::runTool;
using tifftest::ToolResult;

namespace
{

bool contains(const std::string &text, const std::string &phrase)
{
    return text.find(phrase) != std::string::npos;
}

TEST(TiffdumpListing, BilevelFileDumpsHeaderAndTagEntries)
{
    ToolResult result =
        runTool("tiffdump", {imagePath("miniswhite-1c-1b.tiff")});
    ASSERT_EQ(result.exitCode, 0) << result.errors;

    /* Header: byte order and TIFF version. */
    EXPECT_TRUE(contains(result.output, "Magic: 0x4d4d <big-endian>"))
        << result.output;
    EXPECT_TRUE(contains(result.output, "Version: 0x2a <ClassicTIFF>"))
        << result.output;
    /* Directory banner with offsets. */
    EXPECT_TRUE(contains(result.output, "Directory 0: offset 3028 (0xbd4)"))
        << result.output;
    /* Tag entries: name, tag number, wire type, count and values. */
    EXPECT_TRUE(contains(result.output, "ImageWidth (256) SHORT (3) 1<157>"))
        << result.output;
    EXPECT_TRUE(contains(result.output, "ImageLength (257) SHORT (3) 1<151>"))
        << result.output;
    EXPECT_TRUE(contains(result.output, "Compression (259) SHORT (3) 1<1>"))
        << result.output;
    EXPECT_TRUE(contains(result.output, "StripOffsets (273) LONG (4) 1<8>"))
        << result.output;
    EXPECT_TRUE(
        contains(result.output, "StripByteCounts (279) LONG (4) 1<3020>"))
        << result.output;
    /* A multi-value entry keeps its values space-separated. */
    EXPECT_TRUE(contains(result.output, "PageNumber (297) SHORT (3) 2<0 1>"))
        << result.output;
}

TEST(TiffdumpListing, MissingFileFailsWithDiagnostic)
{
    ToolResult result = runTool("tiffdump", {"tool_tiffdump_no_such.tiff"});
    EXPECT_NE(result.exitCode, 0);
    EXPECT_TRUE(contains(result.errors, "No such file")) << result.errors;
}

/* A directory with no entries is dumped, not reported as an allocation
 * failure: _TIFFmalloc(0) returns NULL. */
TEST(TiffdumpListing, EmptyDirectoryIsDumped)
{
    tifftest::ScratchFiles scratch;
    const std::string file = scratch.add("tool_tiffdump_empty_ifd.tif");
    /* Little-endian header, IFD at offset 8 with no entries and no next
     * IFD. */
    static const char bytes[] = "II*\0\x08\0\0\0"
                                "\0\0"
                                "\0\0\0\0";
    ASSERT_TRUE(
        tifftest::writeTextFile(file, std::string(bytes, sizeof(bytes) - 1)));

    ToolResult result = runTool("tiffdump", {file});
    EXPECT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_FALSE(contains(result.errors, "No space")) << result.errors;
    EXPECT_TRUE(contains(result.output, "Directory 0: offset 8 (0x8) next 0"))
        << result.output;
}

} // namespace

/* ---------------------- command-line argument tests ---------------------- */
/* The rows of the argument matrix in tool_cli.h that apply to tiffdump. */

namespace
{
const char *const kCliUsage = "[-h] [-o offset] [-m maxitems] file.tif ...";
} // namespace

TEST(TiffdumpCli, NoArgumentsShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiffdump", {}), 1,
                                     tifftest::Stream::Err, kCliUsage));
}

TEST(TiffdumpCli, HIsHexNotHelp)
{
    /* -h selects hexadecimal output, so on its own it leaves no file. */
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiffdump", {"-h"}), 1,
                                     tifftest::Stream::Err, kCliUsage));
    const ToolResult hex =
        runTool("tiffdump", {"-h", imagePath("minisblack-1c-8b.tiff")});
    EXPECT_EQ(hex.exitCode, 0) << hex.errors;
    /* 157 in hexadecimal; the default listing prints "1<157>". */
    EXPECT_TRUE(
        tifftest::contains(hex.output, "ImageWidth (256) SHORT (3) 1<0x9d>"))
        << hex.output;
}

TEST(TiffdumpCli, UnknownOptionShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(
        runTool("tiffdump", {"-Q", imagePath("minisblack-1c-8b.tiff")}), 1,
        tifftest::Stream::Err, kCliUsage));
}

TEST(TiffdumpCli, MissingOptionValueShowsUsageAndFails)
{
    EXPECT_TRUE(tifftest::showsUsage(runTool("tiffdump", {"-o"}), 1,
                                     tifftest::Stream::Err, kCliUsage));
}

TEST(TiffdumpCli, NegativeOptionValuesShowUsageAndFail)
{
    for (const char *option : {"-o", "-m"})
    {
        EXPECT_TRUE(tifftest::showsUsage(
            runTool("tiffdump",
                    {option, "-1", imagePath("minisblack-1c-8b.tiff")}),
            1, tifftest::Stream::Err, kCliUsage))
            << option;
    }
}

TEST(TiffdumpCli, MissingFileDiagnosticOmitsTheFileName)
{
    /* Characterisation: the open failure is reported with
     * perror(argv[0]), which names the program but not the file. */
    const ToolResult result =
        runTool("tiffdump", {"tool_tiffdump_cli_no_such.tif"});
    EXPECT_TRUE(tifftest::failsWith(result, 1, "No such file"));
    EXPECT_FALSE(
        tifftest::contains(result.errors, "tool_tiffdump_cli_no_such.tif"))
        << result.errors;
}

TEST(TiffdumpCli, NonTiffInputFails)
{
    tifftest::ScratchFiles scratch;
    const std::string junk = scratch.add("tool_tiffdump_cli_junk.tif");
    ASSERT_TRUE(tifftest::writeTextFile(junk, "not a TIFF file"));
    EXPECT_TRUE(
        tifftest::failsWith(runTool("tiffdump", {junk}), 1, "Not a TIFF"));
}

/*
 * Black-box tests of the fax2ps command-line tool (tools/fax2ps.c), run as
 * a child process through tool_runner.h.
 *
 * fax2ps writes PostScript for every bilevel page of its inputs to
 * standard output; with no operands it reads a TIFF from standard input
 * (the null device under tool_runner.h).
 *
 * Pinned departures from the usual command-line contract:
 *  - problems with an input never change the exit status: an input
 *    that cannot be opened, one that is not bilevel (skipped without a
 *    message) or a -p page that does not exist all exit 0, and the
 *    PostScript trailer is still written;
 *  - with no operands and empty standard input the run exits 0;
 *  - several inputs produce one stream with a PostScript header per
 *    input.
 *
 * The facsimile tests use test/images/testfax4.tiff and are skipped when
 * the CCITT Group 4 codec is not configured.
 */

#include <cstddef>
#include <string>

#include <gtest/gtest.h>

#include "tiff_image_compare.h"
#include "tiffio.h"
#include "tool_cli.h"
#include "tool_runner.h"

using tifftest::contains;
using tifftest::imagePath;
using tifftest::runTool;
using tifftest::showsUsage;
using tifftest::Stream;
using tifftest::ToolResult;

namespace
{

const char *const kUsage = "usage: fax2ps [options] [input.tif ...]";
const char *const kFax = "testfax4.tiff";

#define SKIP_WITHOUT_FAX4()                                                    \
    do                                                                         \
    {                                                                          \
        if (!TIFFIsCODECConfigured(COMPRESSION_CCITTFAX4))                     \
            GTEST_SKIP() << "CCITT Group 4 support is not configured";         \
    } while (0)

size_t countOccurrences(const std::string &text, const std::string &phrase)
{
    size_t count = 0;
    for (size_t at = text.find(phrase); at != std::string::npos;
         at = text.find(phrase, at + phrase.size()))
    {
        count++;
    }
    return count;
}

/* The run produced a complete PostScript trailer for @p pages pages. */
void expectTrailer(const ToolResult &result, int pages)
{
    EXPECT_TRUE(contains(result.output, "%%Trailer\n")) << result.output;
    EXPECT_TRUE(
        contains(result.output, "%%Pages: " + std::to_string(pages) + "\n"))
        << result.output;
    EXPECT_TRUE(contains(result.output, "%%EOF\n")) << result.output;
}

} // namespace

/* ------------------------------ fax2ps CLI ------------------------------ */

TEST(Fax2PsCli, HelpPrintsUsageOnStdoutAndSucceeds)
{
    EXPECT_TRUE(showsUsage(runTool("fax2ps", {"-h"}), 0, Stream::Out, kUsage));
}

TEST(Fax2PsCli, UnknownOptionShowsUsageAndFails)
{
    EXPECT_TRUE(showsUsage(runTool("fax2ps", {"-Q", "in.tif"}), 1, Stream::Err,
                           kUsage));
}

TEST(Fax2PsCli, MissingOptionValueShowsUsageAndFails)
{
    EXPECT_TRUE(showsUsage(runTool("fax2ps", {"-p"}), 1, Stream::Err, kUsage));
}

TEST(Fax2PsCli, NoOperandsReadsEmptyStdinAndExitsZero)
{
    /* Characterisation: empty standard input is not a TIFF, yet the
     * run exits 0. */
    const ToolResult result = runTool("fax2ps", {});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(contains(result.errors, "Can not open, or not a TIFF file."))
        << result.errors;
    expectTrailer(result, 0);
}

TEST(Fax2PsCli, MissingInputExitsZero)
{
    /* Characterisation: the input problem does not change the exit
     * status. */
    const ToolResult result = runTool("fax2ps", {"tool_fax2ps_no_such.tif"});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(contains(result.errors, "tool_fax2ps_no_such.tif: Can not "
                                        "open, or not a TIFF file."))
        << result.errors;
    expectTrailer(result, 0);
}

TEST(Fax2PsCli, NonBilevelInputIsSkippedSilently)
{
    /* Characterisation: the input problem does not change the exit
     * status. */
    const ToolResult result =
        runTool("fax2ps", {imagePath("minisblack-1c-8b.tiff")});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(result.errors.empty()) << result.errors;
    expectTrailer(result, 0);
}

TEST(Fax2PsCli, MissingPageExitsZero)
{
    /* Characterisation: the input problem does not change the exit
     * status. */
    SKIP_WITHOUT_FAX4();
    const ToolResult result = runTool("fax2ps", {"-p", "9", imagePath(kFax)});
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_FALSE(result.signalled);
    EXPECT_TRUE(contains(result.errors, "No page number 9")) << result.errors;
    expectTrailer(result, 0);
}

/* ---------------------------- fax2ps convert ---------------------------- */

TEST(Fax2PsConvert, ProducesPostScript)
{
    SKIP_WITHOUT_FAX4();
    const ToolResult result = runTool("fax2ps", {imagePath(kFax)});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_TRUE(result.errors.empty()) << result.errors;
    EXPECT_EQ(result.output.rfind("%!PS-Adobe-3.0\n", 0), 0u)
        << result.output.substr(0, 80);
    EXPECT_TRUE(contains(result.output, "%%Creator: fax2ps\n"));
    EXPECT_TRUE(contains(result.output, "%%EndProlog\n"));
    EXPECT_TRUE(contains(result.output, "showpage"));
    expectTrailer(result, 1);
}

TEST(Fax2PsConvert, PageSelection)
{
    SKIP_WITHOUT_FAX4();
    const ToolResult result = runTool("fax2ps", {"-p", "1", imagePath(kFax)});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    EXPECT_TRUE(result.errors.empty()) << result.errors;
    expectTrailer(result, 1);
}

TEST(Fax2PsConvert, MultipleInputsCountPagesAndRepeatTheHeader)
{
    SKIP_WITHOUT_FAX4();
    const ToolResult result =
        runTool("fax2ps", {imagePath(kFax), imagePath(kFax)});
    ASSERT_EQ(result.exitCode, 0) << result.errors;
    expectTrailer(result, 2);
    /* Characterisation: one header per input in a single stream. */
    EXPECT_EQ(countOccurrences(result.output, "%!PS-Adobe-3.0"), 2u);
    EXPECT_EQ(countOccurrences(result.output, "%%Trailer"), 1u);
}

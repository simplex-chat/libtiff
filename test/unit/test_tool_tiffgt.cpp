/*
 * Command-line argument tests of the tiffgt viewer (tools/tiffgt.c), run
 * as a child process through tool_runner.h.
 *
 * tiffgt opens a GLUT window once its options and operands have been
 * checked, which needs a display, so only the paths that end before
 * glutInit() are tested: no operands, -h, an unknown option, an option
 * missing its value and a negative -o offset.  The suite is built only
 * when tiffgt is (OpenGL and GLUT available).
 *
 * A tiffgt that is built may still be unable to start: Windows Server Core
 * containers have no opengl32.dll, which freeglut.dll needs, so the
 * loader fails before main() runs.  The suite is skipped in that case.
 */

#include <string>

#include <gtest/gtest.h>

#include "tool_cli.h"
#include "tool_runner.h"

using tifftest::runTool;
using tifftest::showsUsage;
using tifftest::Stream;

namespace
{

const char *const kUsage = "usage: tiffgt [options] file.tif";

class TiffgtCli : public ::testing::Test
{
  protected:
    static void SetUpTestSuite()
    {
        cannotLoad_ = tifftest::failedToLoad(runTool("tiffgt", {"-h"}));
    }

    void SetUp() override
    {
        if (cannotLoad_)
        {
            GTEST_SKIP() << "tiffgt cannot be started here: a DLL it needs "
                            "is missing (no OpenGL runtime)";
        }
    }

  private:
    static bool cannotLoad_;
};

bool TiffgtCli::cannotLoad_ = false;

} // namespace

TEST_F(TiffgtCli, NoArgumentsShowsUsageAndFails)
{
    EXPECT_TRUE(showsUsage(runTool("tiffgt", {}), 1, Stream::Err, kUsage));
}

TEST_F(TiffgtCli, HelpPrintsUsageOnStdoutAndSucceeds)
{
    EXPECT_TRUE(showsUsage(runTool("tiffgt", {"-h"}), 0, Stream::Out, kUsage));
}

TEST_F(TiffgtCli, UnknownOptionShowsUsageAndFails)
{
    EXPECT_TRUE(showsUsage(runTool("tiffgt", {"-Q", "tool_tiffgt_unused.tif"}),
                           1, Stream::Err, kUsage));
}

TEST_F(TiffgtCli, MissingOptionValueShowsUsageAndFails)
{
    EXPECT_TRUE(showsUsage(runTool("tiffgt", {"-d"}), 1, Stream::Err, kUsage));
}

TEST_F(TiffgtCli, NegativeOffsetShowsUsageAndFails)
{
    EXPECT_TRUE(
        showsUsage(runTool("tiffgt", {"-o", "-1", "tool_tiffgt_unused.tif"}), 1,
                   Stream::Err, kUsage));
}

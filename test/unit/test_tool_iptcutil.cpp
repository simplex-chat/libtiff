/*
 * Black-box tests of the iptcutil contrib tool (contrib/iptcutil), run as
 * a child process through tool_runner.h.
 *
 * iptcutil converts IPTC records between their binary form (-b, the
 * default) and a text form (-t), in which a record is written as
 * dataset#record#name="value".  In a text value, control characters are
 * written as numeric character references such as "&#9;" and "&#127;",
 * and the text form also accepts named references such as "&amp;".
 *
 * The cases convert text records to binary and check the record's bytes:
 * a complete numeric reference ("&#", one to three decimal digits and
 * ";", for a value of at most 255) is replaced by its character, and
 * anything else, including an incomplete reference at the end of the
 * value, is left unchanged.  A round trip checks that control characters,
 * DEL among them, survive conversion to text and back.
 *
 * Files are named "tool_iptcutil_<test>_*" in the working directory and
 * removed before and after each test.
 */

#include <cstdint>
#include <fstream>
#include <iterator>
#include <ostream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tool_cli.h"
#include "tool_runner.h"

using tifftest::runTool;
using tifftest::ScratchFiles;
using tifftest::ToolResult;

namespace
{

/* The bytes of the file @p path; empty if it cannot be read. */
std::string readFile(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in),
            std::istreambuf_iterator<char>()};
}

/* A binary IPTC record 2:120 (caption) holding @p value. */
std::string captionRecord(const std::string &value)
{
    std::string record = {'\x1c', '\x02', '\x78', '\x00'};
    record += static_cast<char>(value.size());
    return record + value;
}

/* Convert the text caption @p value to binary with "iptcutil -t". */
std::string textToBinary(const std::string &name, const std::string &value)
{
    ScratchFiles files;
    const std::string input = files.add("tool_iptcutil_" + name + "_in.txt");
    const std::string output = files.add("tool_iptcutil_" + name + "_out.bin");
    EXPECT_TRUE(
        tifftest::writeTextFile(input, "2#120#Caption=\"" + value + "\"\n"));
    const ToolResult r = runTool("iptcutil", {"-t", "-i", input, "-o", output});
    EXPECT_EQ(r.exitCode, 0) << r.errors;
    return readFile(output);
}

struct ReferenceCase
{
    const char *name;
    const char *text;    /* the caption in the text form */
    const char *decoded; /* the caption in the binary form */
    size_t decodedSize;
};

/* Name a failing case by its text, rather than by its bytes. */
void PrintTo(const ReferenceCase &c, std::ostream *os)
{
    *os << '"' << c.text << '"';
}

class IptcutilReferences : public ::testing::TestWithParam<ReferenceCase>
{
};

TEST_P(IptcutilReferences, TextToBinary)
{
    const ReferenceCase &c = GetParam();
    EXPECT_EQ(textToBinary(c.name, c.text),
              captionRecord(std::string(c.decoded, c.decodedSize)));
}

INSTANTIATE_TEST_SUITE_P(
    Converted, IptcutilReferences,
    ::testing::Values(ReferenceCase{"OneDigit", "a&#9;b", "a\tb", 3},
                      ReferenceCase{"TwoDigits", "a&#12;b", "a\014b", 3},
                      ReferenceCase{"ThreeDigits", "a&#127;b", "a\177b", 3},
                      ReferenceCase{"Largest", "a&#255;b", "a\377b", 3},
                      ReferenceCase{"AtStart", "&#9;b", "\tb", 2},
                      ReferenceCase{"AtEnd", "a&#9;", "a\t", 2},
                      ReferenceCase{"Named", "a&amp;b&#9;c", "a&b\tc", 5}),
    [](const ::testing::TestParamInfo<ReferenceCase> &info)
    { return std::string(info.param.name); });

/* Anything but a complete reference is copied as it is. */
INSTANTIATE_TEST_SUITE_P(
    Unchanged, IptcutilReferences,
    ::testing::Values(ReferenceCase{"NonDigit", "a&#1x;b", "a&#1x;b", 7},
                      ReferenceCase{"FourDigits", "a&#1234;b", "a&#1234;b", 9},
                      ReferenceCase{"Above255", "a&#300;b", "a&#300;b", 8},
                      ReferenceCase{"NoDigits", "a&#;b", "a&#;b", 5},
                      ReferenceCase{"Sign", "a&#-5;b", "a&#-5;b", 7},
                      ReferenceCase{"Space", "a&# 5;b", "a&# 5;b", 7},
                      ReferenceCase{"Unterminated", "a&#12", "a&#12", 5},
                      ReferenceCase{"UnterminatedThreeDigits", "a&#127",
                                    "a&#127", 6}),
    [](const ::testing::TestParamInfo<ReferenceCase> &info)
    { return std::string(info.param.name); });

/* Control characters, written as numeric references, convert back. */
TEST(Iptcutil, ControlCharactersRoundTrip)
{
    ScratchFiles files;
    const std::string binary = files.add("tool_iptcutil_RoundTrip_in.bin");
    const std::string text = files.add("tool_iptcutil_RoundTrip.txt");
    const std::string back = files.add("tool_iptcutil_RoundTrip_out.bin");
    const std::string record =
        captionRecord(std::string("a\001\tb\037\177c", 7));
    ASSERT_TRUE(tifftest::writeTextFile(binary, record));

    ToolResult r = runTool("iptcutil", {"-b", "-i", binary, "-o", text});
    ASSERT_EQ(r.exitCode, 0) << r.errors;
    EXPECT_TRUE(tifftest::contains(readFile(text), "&#127;"));

    r = runTool("iptcutil", {"-t", "-i", text, "-o", back});
    ASSERT_EQ(r.exitCode, 0) << r.errors;
    EXPECT_EQ(readFile(back), record);
}

/* Bytes 0x80-0xFF are written to the text unchanged (they are not
 * control characters), and read back as the same bytes.  iscntrl() was
 * given them as negative values where char is signed. */
TEST(Iptcutil, HighBytesRoundTrip)
{
    ScratchFiles files;
    const std::string binary = files.add("tool_iptcutil_HighBytes_in.bin");
    const std::string text = files.add("tool_iptcutil_HighBytes.txt");
    const std::string back = files.add("tool_iptcutil_HighBytes_out.bin");
    const std::string value("a\x80\xA9\xC3\xA9\xFF"
                            "b",
                            7);
    const std::string record = captionRecord(value);
    ASSERT_TRUE(tifftest::writeTextFile(binary, record));

    ToolResult r = runTool("iptcutil", {"-b", "-i", binary, "-o", text});
    ASSERT_EQ(r.exitCode, 0) << r.errors;
    EXPECT_TRUE(tifftest::contains(readFile(text), "\"" + value + "\""));

    r = runTool("iptcutil", {"-t", "-i", text, "-o", back});
    ASSERT_EQ(r.exitCode, 0) << r.errors;
    EXPECT_EQ(readFile(back), record);
}

} // namespace

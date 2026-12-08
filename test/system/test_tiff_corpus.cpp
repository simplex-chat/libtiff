/*
 * System tests for external TIFF files and independently serialized
 * reference fixtures. Only the installed libtiff API is used.
 */

#include "tiffio.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

namespace
{

using Tiff = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

Tiff open(const std::filesystem::path &path)
{
    return {TIFFOpen(path.string().c_str(), "r"), TIFFClose};
}

Tiff openFixture(const char *name)
{
    return open(std::filesystem::path(TIFFTEST_CORPUS_DIR) / name);
}

void expectDimensions(TIFF *tif, uint32_t expectedWidth,
                      uint32_t expectedHeight)
{
    uint32_t width = 0;
    uint32_t height = 0;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &width), 1);
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &height), 1);
    EXPECT_EQ(width, expectedWidth);
    EXPECT_EQ(height, expectedHeight);
}

void expectSampleType(TIFF *tif, uint16_t expectedBits, uint16_t expectedFormat)
{
    uint16_t bits = 0;
    uint16_t format = 0;
    uint16_t samples = 0;
    ASSERT_EQ(TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE, &bits), 1);
    ASSERT_EQ(TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLEFORMAT, &format), 1);
    ASSERT_EQ(TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLESPERPIXEL, &samples), 1);
    EXPECT_EQ(bits, expectedBits);
    EXPECT_EQ(format, expectedFormat);
    EXPECT_EQ(samples, 1);
}

constexpr uint64_t fnvOffset = 0xcbf29ce484222325;
constexpr uint64_t fnvPrime = 0x100000001b3;

uint64_t hashBytes(uint64_t hash, std::span<const uint8_t> data)
{
    for (const uint8_t byte : data)
    {
        hash = (hash ^ byte) * fnvPrime;
    }
    return hash;
}

/* Oracles were calculated from the source strip payloads, without libtiff.
 * Hash components in little-endian order and keep exact float encodings.
 * For the complex formats, the libtiff reader swaps each real/imaginary
 * component individually (see the SAMPLEFORMAT handling in tif_dir.c). */
void expectScanlines(TIFF *tif, uint32_t height, size_t rowSize,
                     size_t componentSize, uint64_t expected)
{
    ASSERT_EQ(TIFFScanlineSize64(tif), rowSize);
    std::vector<uint8_t> row(rowSize);
    uint64_t hash = fnvOffset;
    for (uint32_t y = 0; y < height; ++y)
    {
        ASSERT_EQ(TIFFReadScanline(tif, row.data(), y, 0), 1) << "Row " << y;
        if constexpr (std::endian::native == std::endian::big)
        {
            auto bytes = std::span(row);
            for (size_t i = 0; i < rowSize; i += componentSize)
            {
                std::ranges::reverse(bytes.subspan(i, componentSize));
            }
        }
        hash = hashBytes(hash, row);
    }
    EXPECT_EQ(hash, expected);
}

void expectByteTile(TIFF *tif, uint32_t tileSide, uint32_t width,
                    uint32_t height, uint64_t expected)
{
    uint32_t tileWidth = 0;
    uint32_t tileHeight = 0;
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_TILEWIDTH, &tileWidth), 1);
    ASSERT_EQ(TIFFGetField(tif, TIFFTAG_TILELENGTH, &tileHeight), 1);
    ASSERT_EQ(tileWidth, tileSide);
    ASSERT_EQ(tileHeight, tileSide);
    ASSERT_EQ(TIFFNumberOfTiles(tif), 1U);
    const auto size = static_cast<tmsize_t>(tileSide) * tileSide;
    ASSERT_EQ(TIFFTileSize(tif), size);
    std::vector<uint8_t> tile(static_cast<size_t>(size));
    ASSERT_EQ(TIFFReadEncodedTile(tif, 0, tile.data(), size), size);
    uint64_t hash = fnvOffset;
    const std::span<const uint8_t> pixels(tile);
    for (uint32_t y = 0; y < height; ++y)
    {
        hash = hashBytes(
            hash, pixels.subspan(static_cast<size_t>(tileSide) * y, width));
    }
    EXPECT_EQ(hash, expected);
}

constexpr uint64_t baseRaster = 0x8d2fe3e533be1aa5;

TEST(TiffCorpus, BigEndianBigTiffShortStripOffsets)
{
    const auto tif = openFixture("gdal/bigtiff_four_strip_be_short.tif");
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(TIFFIsBigEndian(tif.get()));
    EXPECT_TRUE(TIFFIsBigTIFF(tif.get()));
    expectDimensions(tif.get(), 1, 4);
    expectSampleType(tif.get(), 8, SAMPLEFORMAT_UINT);
    ASSERT_EQ(TIFFNumberOfStrips(tif.get()), 4U);
    for (uint32_t strip = 0; strip < 4; ++strip)
    {
        EXPECT_EQ(TIFFGetStrileOffset(tif.get(), strip), 316 + strip);
        EXPECT_EQ(TIFFGetStrileByteCount(tif.get(), strip), 1U);
        uint8_t pixel = 0;
        ASSERT_EQ(TIFFReadEncodedStrip(tif.get(), strip, &pixel, 1), 1);
        EXPECT_EQ(pixel, 132 + strip);
    }
}

TEST(TiffCorpus, LittleEndianBigTiffLong8TileOffset)
{
    const auto tif = openFixture("gdal/bigtiff_one_block_long8.tif");
    ASSERT_NE(tif, nullptr);
    EXPECT_FALSE(TIFFIsBigEndian(tif.get()));
    EXPECT_TRUE(TIFFIsBigTIFF(tif.get()));
    expectDimensions(tif.get(), 1, 1);
    expectSampleType(tif.get(), 8, SAMPLEFORMAT_UINT);
    EXPECT_EQ(TIFFGetStrileOffset(tif.get(), 0), 272U);
    EXPECT_EQ(TIFFGetStrileByteCount(tif.get(), 0), 256U);
    const std::array<uint8_t, 1> pixel = {115};
    expectByteTile(tif.get(), 16, 1, 1, hashBytes(fnvOffset, pixel));
}

TEST(TiffCorpus, ComplexAndCompactFloatingPointSamples)
{
    constexpr struct
    {
        const char *path;
        uint16_t bits;
        uint16_t format;
        size_t componentSize;
        uint64_t raster;
    } cases[] = {
        {"gdal/cint16.tif", 32, SAMPLEFORMAT_COMPLEXINT, 2, 0x6648a02f14466e1b},
        {"gdal/cfloat32.tif", 64, SAMPLEFORMAT_COMPLEXIEEEFP, 4,
         0x1302129c4f35dbb2},
        {"gdal/float16.tif", 16, SAMPLEFORMAT_IEEEFP, 2, 0xa19d641b57382480},
        {"gdal/float24.tif", 24, SAMPLEFORMAT_IEEEFP, 3, 0x760f5d91c70e3590},
    };
    for (const auto &sample : cases)
    {
        SCOPED_TRACE(sample.path);
        const auto tif = openFixture(sample.path);
        ASSERT_NE(tif, nullptr);
        expectDimensions(tif.get(), 20, 20);
        expectSampleType(tif.get(), sample.bits, sample.format);
        expectScanlines(tif.get(), 20, 20 * sample.bits / 8,
                        sample.componentSize, sample.raster);
    }
}

TEST(TiffCorpus, BigEndianComplexSamplesKeepComponentOrder)
{
    // Distinct real and imaginary values catch a whole-sample byte swap.
    const auto tif = openFixture("complex-big-endian.tif");
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(TIFFIsBigEndian(tif.get()));
    EXPECT_EQ(TIFFIsByteSwapped(tif.get()),
              std::endian::native == std::endian::little);

    expectDimensions(tif.get(), 1, 1);
    expectSampleType(tif.get(), 32, SAMPLEFORMAT_COMPLEXINT);
    std::array<int16_t, 2> integer{};
    ASSERT_EQ(TIFFScanlineSize64(tif.get()), sizeof(integer));
    ASSERT_EQ(TIFFReadScanline(tif.get(), integer.data(), 0, 0), 1);
    EXPECT_EQ(integer, (std::array<int16_t, 2>{0x1234, -0x1234}));

    ASSERT_TRUE(TIFFReadDirectory(tif.get()));
    expectDimensions(tif.get(), 1, 1);
    expectSampleType(tif.get(), 64, SAMPLEFORMAT_COMPLEXIEEEFP);
    std::array<float, 2> floating{};
    ASSERT_EQ(TIFFScanlineSize64(tif.get()), sizeof(floating));
    ASSERT_EQ(TIFFReadScanline(tif.get(), floating.data(), 0, 0), 1);
    EXPECT_EQ(floating, (std::array<float, 2>{1.25F, -13.5F}));
    EXPECT_TRUE(TIFFLastDirectory(tif.get()));
}

template <class T, size_t Count>
void expectGeoArray(TIFF *tif, uint32_t tag, TIFFDataType type,
                    const std::array<T, Count> &expected)
{
    const TIFFField *field = TIFFFindField(tif, tag, type);
    ASSERT_NE(field, nullptr);
    ASSERT_TRUE(TIFFFieldPassCount(field));
    ASSERT_EQ(TIFFFieldSetGetCountSize(field), 4);
    uint32_t count = 0;
    void *values = nullptr;
    ASSERT_EQ(TIFFGetField(tif, tag, &count, &values), 1);
    ASSERT_EQ(count, Count);
    ASSERT_NE(values, nullptr);
    EXPECT_TRUE(std::ranges::equal(
        std::span(static_cast<const T *>(values), expected.size()), expected));
}

TEST(TiffCorpus, StrippedGeoTiffTagsAndPixels)
{
    const auto tif = openFixture("gdal/byte.tif");
    ASSERT_NE(tif, nullptr);
    EXPECT_FALSE(TIFFIsBigTIFF(tif.get()));
    EXPECT_FALSE(TIFFIsTiled(tif.get()));
    expectDimensions(tif.get(), 20, 20);
    expectSampleType(tif.get(), 8, SAMPLEFORMAT_UINT);
    expectGeoArray(tif.get(), 33550, TIFF_DOUBLE, std::array{60.0, 60.0, 0.0});
    expectGeoArray(tif.get(), 33922, TIFF_DOUBLE,
                   std::array{0.0, 0.0, 0.0, 440720.0, 3751320.0, 0.0});
    expectGeoArray(
        tif.get(), 34735, TIFF_SHORT,
        std::to_array<uint16_t>({1,    1, 0, 5,     1024, 0,     1,  1,
                                 1025, 0, 1, 1,     1026, 34737, 21, 0,
                                 3072, 0, 1, 26711, 3076, 0,     1,  9001}));
    expectScanlines(tif.get(), 20, 20, 1, baseRaster);
}

TEST(TiffCorpus, TiledLzwGeoTiffMatchesStrippedRaster)
{
    if (!TIFFIsCODECConfigured(COMPRESSION_LZW))
    {
        GTEST_SKIP() << "LZW codec unavailable";
    }

    const auto tif = openFixture("gdal/byte_little_endian_golden.tif");
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(TIFFIsTiled(tif.get()));
    expectDimensions(tif.get(), 20, 20);
    expectSampleType(tif.get(), 8, SAMPLEFORMAT_UINT);
    uint16_t compression = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_COMPRESSION, &compression), 1);
    EXPECT_EQ(compression, COMPRESSION_LZW);
    expectByteTile(tif.get(), 512, 20, 20, baseRaster);
}

TEST(TiffCorpus, GeoTiffOverviewsAreMainChainDirectories)
{
    const auto tif = openFixture("gdal/byte_with_ovr.tif");
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFNumberOfDirectories(tif.get()), 3U);
    ASSERT_TRUE(TIFFSetDirectory(tif.get(), 0));
    EXPECT_FALSE(TIFFIsTiled(tif.get()));
    expectDimensions(tif.get(), 20, 20);
    expectScanlines(tif.get(), 20, 20, 1, baseRaster);

    const std::array<uint64_t, 2> raster = {0x8674811f46c26945,
                                            0xe669f4c5cf722dc1};
    uint32_t side = 20;
    for (const auto expected : raster)
    {
        side /= 2;
        ASSERT_TRUE(TIFFReadDirectory(tif.get()));
        EXPECT_TRUE(TIFFIsTiled(tif.get()));
        expectDimensions(tif.get(), side, side);
        uint32_t subfileType = 0;
        ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_SUBFILETYPE, &subfileType),
                  1);
        EXPECT_EQ(subfileType, uint32_t{FILETYPE_REDUCEDIMAGE});
        expectByteTile(tif.get(), 128, side, side, expected);
    }
    EXPECT_TRUE(TIFFLastDirectory(tif.get()));
}

TEST(TiffCorpus, MicroscopyChannelFiles)
{
    constexpr struct
    {
        const char *file;
        const char *uuid;
        uint64_t raster;
    } channels[] = {
        {"tubhiswt_C0.ome.tif", "urn:uuid:cb8b431f-ab4e-4e54-8351-96d4eb785014",
         0xc8d4dff836f969a2},
        {"tubhiswt_C1.ome.tif", "urn:uuid:85a5ab3e-0ead-498f-b2cb-3531ea0788ef",
         0x470cfcde8a01220a},
    };
    for (const auto &channel : channels)
    {
        SCOPED_TRACE(channel.file);
        const auto path = std::string("tubhiswt-2D/") + channel.file;
        const auto tif = openFixture(path.c_str());
        ASSERT_NE(tif, nullptr);
        EXPECT_TRUE(TIFFLastDirectory(tif.get()));
        EXPECT_FALSE(TIFFIsBigTIFF(tif.get()));
        expectDimensions(tif.get(), 512, 512);
        expectSampleType(tif.get(), 8, SAMPLEFORMAT_UINT);
        expectScanlines(tif.get(), 512, 512, 1, channel.raster);

        const char *description = nullptr;
        ASSERT_EQ(
            TIFFGetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, &description), 1);
        ASSERT_NE(description, nullptr);
        const std::string_view xml(description);
        for (const auto &companion : channels)
        {
            const auto reference = std::string("FileName=\"") + companion.file +
                                   "\">" + companion.uuid + "</UUID>";
            EXPECT_NE(xml.find(reference), std::string_view::npos);
        }
    }
}

TEST(TiffCorpus, StoredOrientationAndAlpha)
{
    const auto tif = openFixture("orientation-alpha.tif");
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFNumberOfDirectories(tif.get()), 11U);

    const std::array<uint8_t, 9> firstRow = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    for (uint16_t orientation = 1; orientation <= 8; ++orientation)
    {
        ASSERT_TRUE(TIFFSetDirectory(tif.get(), orientation - 1));
        expectDimensions(tif.get(), 3, 2);
        uint16_t tag = 0;
        ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_ORIENTATION, &tag), 1);
        EXPECT_EQ(tag, orientation);
        std::array<uint8_t, 9> row{};
        ASSERT_EQ(TIFFScanlineSize64(tif.get()), row.size());
        ASSERT_EQ(TIFFReadScanline(tif.get(), row.data(), 0, 0), 1);
        EXPECT_EQ(row, firstRow);
    }

    for (uint16_t extra = 0; extra <= 2; ++extra)
    {
        ASSERT_TRUE(TIFFSetDirectory(tif.get(), 8 + extra));
        uint16_t count = 0;
        const uint16_t *types = nullptr;
        ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXTRASAMPLES, &count, &types),
                  1);
        ASSERT_EQ(count, 1);
        ASSERT_NE(types, nullptr);
        EXPECT_EQ(types[0], extra);
        std::array<uint8_t, 12> row{};
        ASSERT_EQ(TIFFScanlineSize64(tif.get()), row.size());
        ASSERT_EQ(TIFFReadScanline(tif.get(), row.data(), 0, 0), 1);
        auto expected = std::to_array<uint8_t>(
            {128, 0, 0, 0, 128, 0, 0, 128, 128, 0, 0, 255});
        if (extra == EXTRASAMPLE_ASSOCALPHA)
        {
            expected[0] = 0;
            expected[4] = 64;
        }
        EXPECT_EQ(row, expected);

        if (extra != EXTRASAMPLE_UNSPECIFIED)
        {
            std::array<uint32_t, 3> rgba{};
            ASSERT_TRUE(TIFFReadRGBAImageOriented(tif.get(), 3, 1, rgba.data(),
                                                  ORIENTATION_TOPLEFT, 1));
            EXPECT_EQ(TIFFGetR(rgba[0]), 0U);
            EXPECT_EQ(TIFFGetR(rgba[1]), 64U);
            EXPECT_EQ(TIFFGetR(rgba[2]), 128U);
            EXPECT_EQ(TIFFGetA(rgba[0]), 0U);
            EXPECT_EQ(TIFFGetA(rgba[1]), 128U);
            EXPECT_EQ(TIFFGetA(rgba[2]), 255U);
        }
    }
}

uint8_t pyramidPixel(uint32_t x, uint32_t y, uint32_t level)
{
    return static_cast<uint8_t>((x + 3 * y + 17 * level) & 255);
}

void expectTiledLevel(TIFF *tif, uint32_t width, uint32_t height,
                      uint32_t level)
{
    expectDimensions(tif, width, height);
    ASSERT_TRUE(TIFFIsTiled(tif));
    ASSERT_EQ(TIFFTileSize(tif), 256);
    for (uint32_t top = 0; top < height; top += 16)
    {
        for (uint32_t left = 0; left < width; left += 16)
        {
            SCOPED_TRACE(::testing::Message()
                         << "Tile at " << left << ',' << top);
            std::array<uint8_t, 256> tile{};
            ASSERT_EQ(TIFFReadTile(tif, tile.data(), left, top, 0, 0),
                      static_cast<tmsize_t>(tile.size()));
            for (uint32_t y = top; y < std::min(top + 16, height); ++y)
            {
                for (uint32_t x = left; x < std::min(left + 16, width); ++x)
                {
                    EXPECT_EQ(tile[(y - top) * 16 + x - left],
                              pyramidPixel(x, y, level));
                }
            }
        }
    }
}

void expectStrippedLevel(TIFF *tif, uint32_t width, uint32_t height,
                         uint32_t level)
{
    expectDimensions(tif, width, height);
    ASSERT_FALSE(TIFFIsTiled(tif));
    ASSERT_EQ(TIFFScanlineSize64(tif), width);
    std::vector<uint8_t> row(width);
    for (uint32_t y = 0; y < height; ++y)
    {
        ASSERT_EQ(TIFFReadScanline(tif, row.data(), y, 0), 1);
        for (uint32_t x = 0; x < width; ++x)
        {
            EXPECT_EQ(row[x], pyramidPixel(x, y, level));
        }
    }
}

TEST(TiffCorpus, PyramidSubIfdsThumbnailAndMask)
{
    const auto tif = openFixture("pyramid-mask.tif");
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(TIFFNumberOfDirectories(tif.get()), 3U);
    expectTiledLevel(tif.get(), 35, 21, 0);

    uint16_t count = 0;
    const uint64_t *offsets = nullptr;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_SUBIFD, &count, &offsets), 1);
    ASSERT_EQ(count, 2);
    ASSERT_NE(offsets, nullptr);
    const std::array<uint64_t, 2> children = {offsets[0], offsets[1]};
    ASSERT_TRUE(TIFFSetSubDirectory(tif.get(), children[0]));
    EXPECT_TRUE(TIFFLastDirectory(tif.get()));
    expectTiledLevel(tif.get(), 17, 10, 1);
    ASSERT_TRUE(TIFFSetSubDirectory(tif.get(), children[1]));
    EXPECT_TRUE(TIFFLastDirectory(tif.get()));
    expectTiledLevel(tif.get(), 8, 5, 2);

    ASSERT_TRUE(TIFFSetDirectory(tif.get(), 1));
    expectStrippedLevel(tif.get(), 7, 4, 3);
    ASSERT_TRUE(TIFFReadDirectory(tif.get()));
    expectDimensions(tif.get(), 35, 21);
    uint32_t flags = 0;
    uint16_t photo = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_SUBFILETYPE, &flags), 1);
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_PHOTOMETRIC, &photo), 1);
    EXPECT_EQ(flags, uint32_t{FILETYPE_MASK});
    EXPECT_EQ(photo, PHOTOMETRIC_MASK);
    ASSERT_EQ(TIFFScanlineSize64(tif.get()), 5U);
    std::array<uint8_t, 5> row{};
    for (uint32_t y = 0; y < 21; ++y)
    {
        ASSERT_EQ(TIFFReadScanline(tif.get(), row.data(), y, 0), 1);
        for (uint32_t x = 0; x < 35; ++x)
        {
            EXPECT_EQ((row[x / 8] >> (7 - x % 8)) & 1U, (x + y) % 2);
        }
    }
    EXPECT_TRUE(TIFFLastDirectory(tif.get()));
}

TEST(TiffCorpus, OverviewSidecarIsASeparateTiff)
{
    const auto tif = openFixture("external-overview.tif");
    ASSERT_NE(tif, nullptr);
    EXPECT_TRUE(TIFFLastDirectory(tif.get()));
    expectStrippedLevel(tif.get(), 35, 21, 0);

    const auto overviews = openFixture("external-overview.tif.ovr");
    ASSERT_NE(overviews, nullptr);
    EXPECT_EQ(TIFFNumberOfDirectories(overviews.get()), 2U);
    expectStrippedLevel(overviews.get(), 17, 10, 1);
    ASSERT_TRUE(TIFFReadDirectory(overviews.get()));
    expectStrippedLevel(overviews.get(), 8, 5, 2);
    EXPECT_TRUE(TIFFLastDirectory(overviews.get()));
}

TEST(TiffCorpus, PackedFillOrderAndFaxRle)
{
    const auto tif = openFixture("packed-fax.tif");
    ASSERT_NE(tif, nullptr);
    for (const uint16_t compression : {COMPRESSION_NONE, COMPRESSION_CCITTRLE})
    {
        if (!TIFFIsCODECConfigured(compression))
        {
            continue;
        }
        const tdir_t first = compression == COMPRESSION_NONE ? 0 : 2;
        for (uint16_t fill = 1; fill <= 2; ++fill)
        {
            ASSERT_TRUE(TIFFSetDirectory(tif.get(), first + fill - 1));
            expectDimensions(tif.get(), 13, 3);
            uint16_t storedFill = 0;
            ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_FILLORDER, &storedFill),
                      1);
            EXPECT_EQ(storedFill, fill);
            ASSERT_EQ(TIFFScanlineSize64(tif.get()), 2U);
            for (uint32_t y = 0; y < 3; ++y)
            {
                std::array<uint8_t, 2> row{};
                ASSERT_EQ(TIFFReadScanline(tif.get(), row.data(), y, 0), 1);
                EXPECT_EQ(row[0], 0x18);
                EXPECT_EQ(row[1] & 0xf8, 0x40);
            }
        }
    }
}

TEST(ExtendedTiffCorpus, DigitalCameraTiffs)
{
    const char *corpus = std::getenv("TIFF_CORPUS_PICS_DIR");
    if (!corpus || !*corpus)
    {
        GTEST_SKIP() << "Set TIFF_CORPUS_PICS_DIR to the libtiff-pics snapshot";
    }

    constexpr struct
    {
        const char *file;
        const char *model;
        uint16_t photometric;
        tdir_t directoryCount;
        uint64_t raster;
    } cameras[] = {
        {"dscf0013.tif", "MX-2900ZOOM", PHOTOMETRIC_YCBCR, 2,
         0xf0b736bda036d525},
        {"pc260001.tif", "C7070WZ", PHOTOMETRIC_RGB, 1, 0x96a076eb2d865140},
    };
    for (const auto &camera : cameras)
    {
        SCOPED_TRACE(camera.file);
        const auto tif = open(std::filesystem::path(corpus) / camera.file);
        ASSERT_NE(tif, nullptr);
        expectDimensions(tif.get(), 640, 480);
        EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), camera.directoryCount);
        const char *model = nullptr;
        ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_MODEL, &model), 1);
        EXPECT_STREQ(model, camera.model);
        uint16_t photo = 0;
        ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_PHOTOMETRIC, &photo), 1);
        EXPECT_EQ(photo, camera.photometric);

        /* Check every decoded strile, including the final partial strip. */
        ASSERT_FALSE(TIFFIsTiled(tif.get()));
        const tmsize_t capacity = TIFFStripSize(tif.get());
        ASSERT_GT(capacity, 0);
        std::vector<uint8_t> strip(static_cast<size_t>(capacity));
        uint64_t hash = fnvOffset;
        const auto stripCount = TIFFNumberOfStrips(tif.get());
        for (uint32_t stripIndex = 0; stripIndex < stripCount; ++stripIndex)
        {
            const auto read = TIFFReadEncodedStrip(tif.get(), stripIndex,
                                                   strip.data(), capacity);
            ASSERT_GT(read, 0) << "Strip " << stripIndex;
            hash = hashBytes(hash,
                             std::span(strip).first(static_cast<size_t>(read)));
        }
        EXPECT_EQ(hash, camera.raster);

        uint64_t exifOffset = 0;
        ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exifOffset), 1);
        ASSERT_TRUE(TIFFReadEXIFDirectory(tif.get(), exifOffset));
        if (camera.directoryCount == 2)
        {
            ASSERT_TRUE(TIFFSetDirectory(tif.get(), 1));
            expectDimensions(tif.get(), 160, 120);
        }
    }
}

} // namespace

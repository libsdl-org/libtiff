/*
 * Reference checks for the TIFF image directories in the mounted extended
 * corpora. The archived expectations come from tifffile and imagecodecs.
 */

#include "tiffio.h"

#include <bit>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace
{

constexpr uint64_t strileLimit = 16 * 1024 * 1024;

struct Directory
{
    tdir_t index = 0;
    uint64_t offset = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint16_t bits = 0;
    uint16_t samples = 0;
    uint16_t format = 0;
    uint16_t photo = 0;
    uint16_t compression = 0;
    uint16_t planar = 0;
    uint32_t subfile = 0;
    uint32_t tileWidth = 0;
    uint32_t rows = 0;
    uint32_t striles = 0;
    uint16_t subIfds = 0;
};

void expectDirectory(TIFF *tif, const Directory &expected)
{
    auto check = [tif](uint32_t tag, auto value)
    {
        decltype(value) actual{};
        ASSERT_EQ(TIFFGetFieldDefaulted(tif, tag, &actual), 1) << "Tag " << tag;
        EXPECT_EQ(actual, value) << "Tag " << tag;
    };

    EXPECT_EQ(TIFFCurrentDirOffset(tif), expected.offset);
    check(TIFFTAG_IMAGEWIDTH, expected.width);
    check(TIFFTAG_IMAGELENGTH, expected.height);
    check(TIFFTAG_BITSPERSAMPLE, expected.bits);
    check(TIFFTAG_SAMPLESPERPIXEL, expected.samples);
    check(TIFFTAG_SAMPLEFORMAT, expected.format);
    check(TIFFTAG_PHOTOMETRIC, expected.photo);
    check(TIFFTAG_COMPRESSION, expected.compression);
    check(TIFFTAG_PLANARCONFIG, expected.planar);
    uint32_t subfile = 0;
    (void)TIFFGetField(tif, TIFFTAG_SUBFILETYPE, &subfile);
    EXPECT_EQ(subfile, expected.subfile);

    const bool tiled = expected.tileWidth > 0;
    ASSERT_EQ(TIFFIsTiled(tif) != 0, tiled);
    if (tiled)
    {
        check(TIFFTAG_TILEWIDTH, expected.tileWidth);
        check(TIFFTAG_TILELENGTH, expected.rows);
        EXPECT_EQ(TIFFNumberOfTiles(tif), expected.striles);
    }
    else
    {
        check(TIFFTAG_ROWSPERSTRIP, expected.rows);
        EXPECT_EQ(TIFFNumberOfStrips(tif), expected.striles);
    }

    uint16_t subIfds = 0;
    const uint64_t *offsets = nullptr;
    (void)TIFFGetField(tif, TIFFTAG_SUBIFD, &subIfds, &offsets);
    EXPECT_EQ(subIfds, expected.subIfds);
}

void expectStrile(TIFF *tif, const Directory &directory, std::istream &values)
{
    uint32_t index = 0;
    uint64_t offset = 0;
    uint64_t size = 0;
    uint64_t rawHash = 0;
    unsigned sampleCount = 0;
    ASSERT_TRUE(values >> index >> offset >> size >> rawHash >> sampleCount);
    ASSERT_LT(index, directory.striles);
    ASSERT_GT(size, 0U);
    ASSERT_LE(size, strileLimit);
    EXPECT_EQ(TIFFGetStrileOffset(tif, index), offset);
    EXPECT_EQ(TIFFGetStrileByteCount(tif, index), size);

    const bool tiled = directory.tileWidth > 0;
    // The old JPEG codec reconstructs a stream from multiple TIFF fields.
    // The archive checksum still covers its physical strile bytes.
    if (directory.compression != COMPRESSION_OJPEG)
    {
        const auto rawSize = static_cast<tmsize_t>(size);
        std::vector<uint8_t> raw(static_cast<size_t>(rawSize));
        const tmsize_t bytesRead =
            tiled ? TIFFReadRawTile(tif, index, raw.data(), rawSize)
                  : TIFFReadRawStrip(tif, index, raw.data(), rawSize);
        ASSERT_EQ(bytesRead, rawSize);
        uint64_t hash = 0xcbf29ce484222325;
        for (const auto byte : raw)
        {
            hash = (hash ^ byte) * 0x100000001b3;
        }
        EXPECT_EQ(hash, rawHash);
    }

    if (sampleCount == 0)
    {
        return;
    }
#ifndef TIFFTEST_HAVE_JPEG16
    // 16-bit (lossless) JPEG needs libjpeg-turbo 3.0 or later.
    if (directory.compression == COMPRESSION_JPEG && directory.bits == 16)
    {
        std::string skipped;
        std::getline(values, skipped);
        return;
    }
#endif
    ASSERT_TRUE(TIFFIsCODECConfigured(directory.compression));
    if (directory.compression == COMPRESSION_JPEG &&
        directory.photo == PHOTOMETRIC_YCBCR)
    {
        ASSERT_EQ(TIFFSetField(tif, TIFFTAG_JPEGCOLORMODE, JPEGCOLORMODE_RGB),
                  1);
    }
    const tmsize_t capacity = tiled ? TIFFTileSize(tif) : TIFFStripSize(tif);
    ASSERT_GT(capacity, 0);
    ASSERT_LE(static_cast<uint64_t>(capacity), strileLimit);
    std::vector<uint8_t> decoded(static_cast<size_t>(capacity));
    const tmsize_t decodedBytes =
        tiled ? TIFFReadEncodedTile(tif, index, decoded.data(), capacity)
              : TIFFReadEncodedStrip(tif, index, decoded.data(), capacity);
    ASSERT_GT(decodedBytes, 0);
    ASSERT_LE(decodedBytes, capacity);

    for (unsigned i = 0; i < sampleCount; ++i)
    {
        size_t byteOffset = 0;
        int expected = 0;
        int tolerance = 0;
        ASSERT_TRUE(values >> byteOffset >> expected >> tolerance);
        if constexpr (std::endian::native == std::endian::big)
        {
            const auto sampleBytes = static_cast<size_t>(directory.bits / 8);
            if (directory.bits % 8 == 0 && sampleBytes > 1)
            {
                const size_t withinSample = byteOffset % sampleBytes;
                byteOffset =
                    byteOffset - withinSample + sampleBytes - 1 - withinSample;
            }
        }
        ASSERT_LT(byteOffset, static_cast<size_t>(decodedBytes));
        EXPECT_NEAR(decoded[byteOffset], expected, tolerance)
            << "Decoded byte at " << byteOffset;
    }
}

void expectReference(const char *root, const char *reference,
                     const char *unpacked = nullptr)
{
    ASSERT_TRUE(reference && *reference) << "Set the corpus reference TSV";
    std::ifstream manifest(reference);
    ASSERT_TRUE(manifest) << "Could not read " << reference;
    std::string line;
    std::string source;
    std::unique_ptr<TIFF, decltype(&TIFFClose)> tif(nullptr, TIFFClose);
    Directory directory;
    unsigned files = 0;
    tdir_t directories = 0;
    tdir_t nextIndex = 0;
    bool haveDirectory = false;

    for (unsigned lineNumber = 1; std::getline(manifest, line); ++lineNumber)
    {
        if (line.empty() || line.front() == '#')
        {
            continue;
        }
        SCOPED_TRACE(::testing::Message() << "Reference line " << lineNumber);
        std::istringstream values(line);
        std::string kind;
        ASSERT_TRUE(values >> kind);
        if (kind == "file")
        {
            EXPECT_EQ(nextIndex, directories) << source;
            nextIndex = 0;
            uint64_t bytes = 0;
            bool bigTiff = false;
            bool bigEndian = false;
            ASSERT_EQ(values.get(), '\t');
            ASSERT_TRUE(std::getline(values, source, '\t'));
            ASSERT_TRUE(values >> bytes >> bigTiff >> bigEndian >> directories);
            SCOPED_TRACE(source);
            auto path = std::filesystem::path(root) / source;
            const auto separator = source.find('!');
            if (separator != std::string::npos)
            {
                ASSERT_NE(unpacked, nullptr)
                    << "Run test/system/run-extended.sh";
                path = std::filesystem::path(unpacked) /
                       source.substr(0, separator) /
                       source.substr(separator + 1);
            }
            std::error_code ec;
            EXPECT_EQ(std::filesystem::file_size(path, ec), bytes);
            ASSERT_FALSE(ec) << ec.message();
            // Disable strip chopping to compare the original on-disk layout.
            tif.reset(TIFFOpen(path.string().c_str(), "rc"));
            ASSERT_NE(tif, nullptr);
            EXPECT_EQ(TIFFIsBigTIFF(tif.get()) != 0, bigTiff);
            EXPECT_EQ(TIFFIsBigEndian(tif.get()) != 0, bigEndian);
            EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), directories);
            haveDirectory = false;
            ++files;
        }
        else if (kind == "directory")
        {
            SCOPED_TRACE(source);
            ASSERT_NE(tif, nullptr);
            ASSERT_TRUE(values >> directory.index >> directory.offset >>
                        directory.width >> directory.height >> directory.bits >>
                        directory.samples >> directory.format >>
                        directory.photo >> directory.compression >>
                        directory.planar >> directory.subfile >>
                        directory.tileWidth >> directory.rows >>
                        directory.striles >> directory.subIfds);
            SCOPED_TRACE(directory.index);
            ASSERT_EQ(directory.index, nextIndex);
            ++nextIndex;
            ASSERT_TRUE(TIFFSetDirectory(tif.get(), directory.index));
            expectDirectory(tif.get(), directory);
            haveDirectory = true;
        }
        else if (kind == "strile")
        {
            SCOPED_TRACE(source);
            SCOPED_TRACE(directory.index);
            ASSERT_TRUE(haveDirectory);
            ASSERT_NO_FATAL_FAILURE(expectStrile(tif.get(), directory, values));
        }
        else
        {
            FAIL() << "Unknown reference record: " << kind;
        }
        values >> std::ws;
        EXPECT_TRUE(values.eof()) << "Trailing fields in reference record";
    }
    ASSERT_TRUE(manifest.eof());
    EXPECT_EQ(nextIndex, directories) << source;
    EXPECT_GT(files, 0U) << "Empty reference manifest";
}

TEST(ExtendedTiffCorpus, OpenSlideReference)
{
    const char *root = std::getenv("TIFF_CORPUS_OPENSLIDE_DIR");
    if (!root || !*root)
    {
        GTEST_SKIP()
            << "Set TIFF_CORPUS_OPENSLIDE_DIR to the OpenSlide archive";
    }
    expectReference(root, std::getenv("TIFF_CORPUS_OPENSLIDE_REFERENCE"),
                    std::getenv("TIFF_CORPUS_OPENSLIDE_UNPACKED"));
}

TEST(ExtendedTiffCorpus, LibtiffPicsReference)
{
    const char *root = std::getenv("TIFF_CORPUS_PICS_DIR");
    const char *reference = std::getenv("TIFF_CORPUS_PICS_REFERENCE");
    if (!root || !*root || !reference || !*reference)
    {
        GTEST_SKIP()
            << "Set TIFF_CORPUS_PICS_DIR and TIFF_CORPUS_PICS_REFERENCE";
    }
    expectReference(root, reference);
}

} // namespace

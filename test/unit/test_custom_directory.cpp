/*
 * Black-box tests for custom, EXIF and GPS directories (tif_dir.c,
 * tif_dirread.c, tif_dirwrite.c): TIFFCreateCustomDirectory,
 * TIFFCreateEXIFDirectory, TIFFCreateGPSDirectory, TIFFWriteCustomDirectory,
 * TIFFReadCustomDirectory, TIFFReadEXIFDirectory and TIFFReadGPSDirectory.
 *
 * These tests characterise the current behaviour of the public API before
 * any internal refactoring.  Where the behaviour is surprising, the test
 * records it with a comment rather than asserting what might be preferable.
 *
 * Scope: TIFFFieldArray is opaque in tiffio.h and no public function
 * returns one (the EXIF and GPS arrays are only reachable through the
 * internal _TIFFGetExifFields()/_TIFFGetGpsFields()).  A black-box caller
 * can therefore only reach TIFFCreateCustomDirectory() with a NULL array,
 * and TIFFReadCustomDirectory() not at all (it asserts a non-NULL array).
 * Their behaviour with a real field array is pinned here through the
 * TIFFCreateEXIFDirectory/TIFFCreateGPSDirectory and
 * TIFFReadEXIFDirectory/TIFFReadGPSDirectory wrappers, which are thin
 * forwarders to them; linkage of both is pinned in test_api_signatures.cpp.
 *
 * Every file has a main IFD with a distinct ImageDescription and a single
 * strip of known content, so that losing or corrupting the main IFD while
 * moving to and from a custom directory is detected exactly.
 *
 * All I/O goes through the in-memory MemoryTiff fixture, and every handle is
 * opened with an ErrorCapture so that no diagnostic reaches stderr.
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tiff_test_support.h"
#include "tiffio.h"

/* For the TIFFField/TIFFFieldArray struct definitions used by the ported
 * custom_dir.c case; every symbol used is exported. */
#include "tif_dir.h"

namespace
{

using tifftest::ErrorCapture;
using tifftest::isDiag;
using tifftest::MemoryTiff;

/* Owns a TIFF handle so that a failed ASSERT cannot leak it. */
using TiffPtr = std::unique_ptr<TIFF, decltype(&TIFFClose)>;

TiffPtr adopt(TIFF *tif) { return TiffPtr(tif, &TIFFClose); }

/* A position in the captured diagnostics, to look only at newer ones. */
struct Mark
{
    size_t errors;
    size_t warnings;
};

Mark mark(ErrorCapture &cap)
{
    return {cap.errors().size(), cap.warnings().size()};
}

std::vector<std::string> errorsSince(ErrorCapture &cap, const Mark &m)
{
    return {cap.errors().begin() + static_cast<std::ptrdiff_t>(m.errors),
            cap.errors().end()};
}

size_t warningsSince(ErrorCapture &cap, const Mark &m)
{
    return cap.warnings().size() - m.warnings;
}

/* All the given messages, one per line, for failure output. */
std::string joined(const std::vector<std::string> &v)
{
    std::string out;
    for (const auto &s : v)
    {
        out += s + "\n";
    }
    return out;
}

/* TIFFCurrentDirectory() when no main-chain directory is current. */
constexpr tdir_t kNoDir = static_cast<tdir_t>(-1);

/* ===================================================================
 * Image and custom directory helpers
 * =================================================================== */

/* The main image is 4x2 pixels of 8-bit grey in one strip of 8 bytes. */
constexpr uint32_t kWidth = 4;
constexpr uint32_t kLength = 2;
constexpr size_t kStripBytes = size_t{kWidth} * kLength;
constexpr uint8_t kFill = 0x5A;
const char *const kMainDesc = "main";

/* The custom directory values written and expected back. */
const uint8_t kExifVersion[4] = {'0', '2', '3', '1'};
/* Exactly representable as a float and as a rational. */
constexpr double kExposureTime = 0.125;
const uint8_t kGpsVersion[4] = {2, 3, 0, 0};

/* Which predefined custom directory a test uses. */
enum class Kind
{
    Exif,
    Gps
};

const char *kindName(Kind k) { return k == Kind::Exif ? "EXIF" : "GPS"; }

/* The main-IFD tag that points at the custom directory of the given kind. */
uint32_t pointerTag(Kind k)
{
    return k == Kind::Exif ? TIFFTAG_EXIFIFD : TIFFTAG_GPSIFD;
}

/* Set the tags for the one-strip 8-bit grey main image. */
void setImage(TIFF *tif)
{
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, kWidth), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGELENGTH, kLength), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t{1}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t{8}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_PHOTOMETRIC,
                           uint16_t{PHOTOMETRIC_MINISBLACK}),
              1);
    ASSERT_EQ(
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, uint16_t{PLANARCONFIG_CONTIG}),
        1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, kLength), 1);
    ASSERT_EQ(
        TIFFSetField(tif, TIFFTAG_COMPRESSION, uint16_t{COMPRESSION_NONE}), 1);
    ASSERT_EQ(TIFFSetField(tif, TIFFTAG_IMAGEDESCRIPTION, kMainDesc), 1);
}

/* Write the main image tags and strip (the directory is not finished). */
void writeMainImage(TIFF *tif)
{
    ASSERT_NO_FATAL_FAILURE(setImage(tif));
    std::vector<uint8_t> buf(kStripBytes, kFill);
    ASSERT_EQ(TIFFWriteEncodedStrip(tif, 0, buf.data(),
                                    static_cast<tmsize_t>(buf.size())),
              static_cast<tmsize_t>(buf.size()));
}

/* Create a custom directory of the given kind; returns the result code. */
int createCustom(TIFF *tif, Kind k)
{
    return k == Kind::Exif ? TIFFCreateEXIFDirectory(tif)
                           : TIFFCreateGPSDirectory(tif);
}

/* Read a custom directory of the given kind; returns the result code. */
int readCustom(TIFF *tif, Kind k, toff_t off)
{
    return k == Kind::Exif ? TIFFReadEXIFDirectory(tif, off)
                           : TIFFReadGPSDirectory(tif, off);
}

/* Set the test values in the current (just created) custom directory. */
void setCustomValues(TIFF *tif, Kind k)
{
    if (k == Kind::Exif)
    {
        ASSERT_EQ(TIFFSetField(tif, EXIFTAG_EXIFVERSION, kExifVersion), 1);
        ASSERT_EQ(TIFFSetField(tif, EXIFTAG_EXPOSURETIME, kExposureTime), 1);
    }
    else
    {
        ASSERT_EQ(TIFFSetField(tif, GPSTAG_VERSIONID, kGpsVersion), 1);
    }
}

/* Check that the current directory holds the test values of kind k. */
void expectCustomValues(TIFF *tif, Kind k)
{
    if (k == Kind::Exif)
    {
        const uint8_t *version = nullptr;
        ASSERT_EQ(TIFFGetField(tif, EXIFTAG_EXIFVERSION, &version), 1);
        ASSERT_NE(version, nullptr);
        EXPECT_EQ(std::memcmp(version, kExifVersion, sizeof kExifVersion), 0);
        /* Set as a double; ExposureTime is stored and returned as float. */
        float exposure = 0.0f;
        ASSERT_EQ(TIFFGetField(tif, EXIFTAG_EXPOSURETIME, &exposure), 1);
        EXPECT_EQ(exposure, static_cast<float>(kExposureTime));
    }
    else
    {
        const uint8_t *version = nullptr;
        ASSERT_EQ(TIFFGetField(tif, GPSTAG_VERSIONID, &version), 1);
        ASSERT_NE(version, nullptr);
        EXPECT_EQ(std::memcmp(version, kGpsVersion, sizeof kGpsVersion), 0);
    }
}

/* The current directory's ImageDescription, or "<unset>". */
std::string desc(TIFF *tif)
{
    const char *value = nullptr;
    if (TIFFGetField(tif, TIFFTAG_IMAGEDESCRIPTION, &value) != 1 ||
        value == nullptr)
    {
        return "<unset>";
    }
    return value;
}

/* Check that the current directory is the main IFD, tags and pixels. */
void expectMain(TIFF *tif)
{
    EXPECT_EQ(desc(tif), kMainDesc);
    uint32_t width = 0;
    EXPECT_EQ(TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &width), 1);
    EXPECT_EQ(width, kWidth);
    std::vector<uint8_t> buf(kStripBytes, 0xEE);
    ASSERT_EQ(TIFFReadEncodedStrip(tif, 0, buf.data(),
                                   static_cast<tmsize_t>(buf.size())),
              static_cast<tmsize_t>(buf.size()));
    EXPECT_TRUE(std::all_of(buf.begin(), buf.end(),
                            [](uint8_t b) { return b == kFill; }));
}

/*
 * Write a file whose main IFD points at custom directories of the given
 * kinds, following the documented sequence (TIFFCustomDirectory(3tiff)):
 * placeholder pointer tag, write the main IFD, create and write each custom
 * directory, return to the main IFD, set the real pointer and write again.
 * The offset returned by TIFFWriteCustomDirectory() for each kind is
 * stored in offs (indexed as kinds).
 */
void writeWithCustom(MemoryTiff &mt, const char *mode,
                     const std::vector<Kind> &kinds,
                     std::vector<uint64_t> &offs)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open(mode, cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(writeMainImage(tif.get()));
    for (Kind k : kinds)
    {
        ASSERT_EQ(TIFFSetField(tif.get(), pointerTag(k), uint64_t{0}), 1);
    }
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);

    offs.assign(kinds.size(), 0);
    for (size_t i = 0; i < kinds.size(); i++)
    {
        /*
         * Surprise: the create functions return 0 on success (and 1 when
         * given a NULL field array), unlike most of the API.
         */
        ASSERT_EQ(createCustom(tif.get(), kinds[i]), 0) << kindName(kinds[i]);
        ASSERT_NO_FATAL_FAILURE(setCustomValues(tif.get(), kinds[i]));
        ASSERT_EQ(TIFFWriteCustomDirectory(tif.get(), &offs[i]), 1)
            << kindName(kinds[i]);
        EXPECT_NE(offs[i], 0u) << kindName(kinds[i]);
    }

    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
    for (size_t i = 0; i < kinds.size(); i++)
    {
        ASSERT_EQ(TIFFSetField(tif.get(), pointerTag(kinds[i]), offs[i]), 1);
    }
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    tif.reset();
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
}

/* Write a file with a single custom directory of kind k. */
void writeWithCustom(MemoryTiff &mt, const char *mode, Kind k, uint64_t &off)
{
    std::vector<uint64_t> offs;
    ASSERT_NO_FATAL_FAILURE(writeWithCustom(mt, mode, {k}, offs));
    off = offs.at(0);
}

/* ===================================================================
 * Raw file access, for checking the written custom IFD
 * =================================================================== */

bool bigEndian(const std::vector<uint8_t> &d) { return d[0] == 'M'; }

uint64_t getN(const std::vector<uint8_t> &d, size_t off, size_t n)
{
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++)
    {
        const size_t idx = bigEndian(d) ? off + i : off + n - 1 - i;
        v = (v << 8) | d.at(idx);
    }
    return v;
}

bool isBig(const std::vector<uint8_t> &d) { return getN(d, 2, 2) == 43; }

size_t countSize(const std::vector<uint8_t> &d) { return isBig(d) ? 8 : 2; }
size_t entrySize(const std::vector<uint8_t> &d) { return isBig(d) ? 20 : 12; }
size_t linkSize(const std::vector<uint8_t> &d) { return isBig(d) ? 8 : 4; }

/* The entry count and the next-IFD link of the IFD at off. */
void rawIfd(const std::vector<uint8_t> &d, uint64_t off, uint64_t &count,
            uint64_t &next)
{
    count = getN(d, static_cast<size_t>(off), countSize(d));
    next =
        getN(d, static_cast<size_t>(off + countSize(d) + count * entrySize(d)),
             linkSize(d));
}

/* ===================================================================
 * Full write/read cycle, per kind, byte order and file format
 * =================================================================== */

struct CycleParam
{
    Kind kind;
    const char *mode;
};

std::string cycleName(const ::testing::TestParamInfo<CycleParam> &info)
{
    std::string m = info.param.mode;
    const char *fmt = m == "wl"   ? "LittleEndian"
                      : m == "wb" ? "BigEndian"
                                  : "BigTiff";
    return std::string(kindName(info.param.kind)) + "_" + fmt;
}

class Cycle : public ::testing::TestWithParam<CycleParam>
{
  protected:
    void SetUp() override
    {
        ASSERT_NO_FATAL_FAILURE(
            writeWithCustom(mt, GetParam().mode, GetParam().kind, off));
    }

    Kind kind() const { return GetParam().kind; }

    MemoryTiff mt;
    uint64_t off = 0;
};

TEST_P(Cycle, PointerTagHoldsTheWrittenOffset)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    uint64_t read = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), pointerTag(kind()), &read), 1);
    EXPECT_EQ(read, off);
    EXPECT_LT(off, mt.data().size());
    /* IFDs are word-aligned. */
    EXPECT_EQ(off % 2, 0u);
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
}

TEST_P(Cycle, ReadCustomDirectoryRoundTripsTheValues)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    uint64_t read = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), pointerTag(kind()), &read), 1);
    ASSERT_EQ(readCustom(tif.get(), kind(), read), 1);
    ASSERT_NO_FATAL_FAILURE(expectCustomValues(tif.get(), kind()));
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
}

TEST_P(Cycle, CustomDirectoryHasOnlyItsOwnTags)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(readCustom(tif.get(), kind(), off), 1);
    /* The main IFD's tags are not visible in the custom directory. */
    EXPECT_EQ(desc(tif.get()), "<unset>");
    uint32_t width = 0;
    EXPECT_EQ(TIFFGetField(tif.get(), TIFFTAG_IMAGEWIDTH, &width), 0);
    /* Nor are the other kind's tags. */
    const uint8_t *version = nullptr;
    EXPECT_EQ(TIFFGetField(tif.get(),
                           kind() == Kind::Exif ? GPSTAG_VERSIONID
                                                : EXIFTAG_EXIFVERSION,
                           &version),
              0);
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
}

TEST_P(Cycle, SetDirectoryZeroRestoresTheMainIfd)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(readCustom(tif.get(), kind(), off), 1);
    /*
     * Surprise: reading a custom directory leaves TIFFCurrentDirectory()
     * reporting the main IFD that was current before, although its tags
     * are no longer loaded.  (TIFFCreate*Directory() resets it instead;
     * see CreateCustomDirectory.)
     */
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    ASSERT_NO_FATAL_FAILURE(expectMain(tif.get()));
    uint64_t read = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), pointerTag(kind()), &read), 1);
    EXPECT_EQ(read, off);
    /* And the custom directory can be read again from there. */
    ASSERT_EQ(readCustom(tif.get(), kind(), read), 1);
    ASSERT_NO_FATAL_FAILURE(expectCustomValues(tif.get(), kind()));
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
}

TEST_P(Cycle, CustomDirectoryIsOutsideTheMainChain)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), 1u);
    EXPECT_EQ(TIFFReadDirectory(tif.get()), 0);
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
}

TEST_P(Cycle, CustomIfdHasNoNextLink)
{
    /* TIFFCustomDirectory(3tiff): NextIFD of custom directories is zero. */
    uint64_t count = 0;
    uint64_t next = 1;
    ASSERT_NO_FATAL_FAILURE(rawIfd(mt.data(), off, count, next));
    EXPECT_EQ(count, kind() == Kind::Exif ? 2u : 1u);
    EXPECT_EQ(next, 0u);
}

INSTANTIATE_TEST_SUITE_P(CustomDirectory, Cycle,
                         ::testing::Values(CycleParam{Kind::Exif, "wl"},
                                           CycleParam{Kind::Exif, "wb"},
                                           CycleParam{Kind::Exif, "w8"},
                                           CycleParam{Kind::Gps, "wl"},
                                           CycleParam{Kind::Gps, "wb"},
                                           CycleParam{Kind::Gps, "w8"}),
                         cycleName);

/* ===================================================================
 * EXIF and GPS directories in the same file
 * =================================================================== */

TEST(CustomDirectory, ExifAndGpsCoexist)
{
    MemoryTiff mt;
    std::vector<uint64_t> offs;
    ASSERT_NO_FATAL_FAILURE(
        writeWithCustom(mt, "wl", {Kind::Exif, Kind::Gps}, offs));
    EXPECT_NE(offs[0], offs[1]);

    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), 1u);
    uint64_t exifOff = 0;
    uint64_t gpsOff = 0;
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_EXIFIFD, &exifOff), 1);
    ASSERT_EQ(TIFFGetField(tif.get(), TIFFTAG_GPSIFD, &gpsOff), 1);
    EXPECT_EQ(exifOff, offs[0]);
    EXPECT_EQ(gpsOff, offs[1]);

    /* One custom directory can be read directly after the other. */
    ASSERT_EQ(TIFFReadGPSDirectory(tif.get(), gpsOff), 1);
    ASSERT_NO_FATAL_FAILURE(expectCustomValues(tif.get(), Kind::Gps));
    ASSERT_EQ(TIFFReadEXIFDirectory(tif.get(), exifOff), 1);
    ASSERT_NO_FATAL_FAILURE(expectCustomValues(tif.get(), Kind::Exif));
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
    ASSERT_NO_FATAL_FAILURE(expectMain(tif.get()));
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
}

/* ===================================================================
 * Creating a custom directory
 * =================================================================== */

TEST(CreateCustomDirectory, ExifContextKnowsOnlyExifTags)
{
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(writeMainImage(tif.get()));
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    ASSERT_EQ(TIFFCreateEXIFDirectory(tif.get()), 0);
    /* Not a main-chain directory. */
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), kNoDir);

    Mark m = mark(cap);
    EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, "x"), 0);
    auto errs = errorsSince(cap, m);
    ASSERT_EQ(errs.size(), 1u) << joined(errs);
    EXPECT_TRUE(isDiag(errs[0], "TIFFSetField", {"Unknown tag 270"}));

    m = mark(cap);
    EXPECT_EQ(TIFFSetField(tif.get(), GPSTAG_VERSIONID, kGpsVersion), 0);
    errs = errorsSince(cap, m);
    ASSERT_EQ(errs.size(), 1u) << joined(errs);
    EXPECT_TRUE(isDiag(errs[0], "TIFFSetField", {"Unknown tag 0"}));

    EXPECT_EQ(TIFFSetField(tif.get(), EXIFTAG_EXIFVERSION, kExifVersion), 1);
    uint64_t off = 0;
    ASSERT_EQ(TIFFWriteCustomDirectory(tif.get(), &off), 1);
    /* Return to the main IFD before closing; see CloseRightAfterWriting. */
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
    tif.reset();
    EXPECT_EQ(cap.errors().size(), 2u) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
}

TEST(CreateCustomDirectory, GpsContextKnowsOnlyGpsTags)
{
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(writeMainImage(tif.get()));
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    ASSERT_EQ(TIFFCreateGPSDirectory(tif.get()), 0);
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), kNoDir);

    const Mark m = mark(cap);
    EXPECT_EQ(TIFFSetField(tif.get(), EXIFTAG_EXPOSURETIME, kExposureTime), 0);
    const auto errs = errorsSince(cap, m);
    ASSERT_EQ(errs.size(), 1u) << joined(errs);
    EXPECT_TRUE(isDiag(errs[0], "TIFFSetField", {"Unknown tag 33434"}));

    EXPECT_EQ(TIFFSetField(tif.get(), GPSTAG_VERSIONID, kGpsVersion), 1);
    uint64_t off = 0;
    ASSERT_EQ(TIFFWriteCustomDirectory(tif.get(), &off), 1);
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
    tif.reset();
    EXPECT_EQ(cap.errors().size(), 1u) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
}

TEST(CreateCustomDirectory, CloseRightAfterWritingReportsAnError)
{
    /*
     * Suspected bug: closing the handle while the just-written custom
     * directory is still current makes TIFFClose() flush it again as if it
     * were a main-chain IFD, which fails with a spurious diagnostic.  The
     * documented sequence always returns to the main IFD first, which
     * avoids this.  The file itself is still usable.
     */
    MemoryTiff mt;
    ErrorCapture cap;
    auto tif = adopt(mt.open("wl", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_NO_FATAL_FAILURE(writeMainImage(tif.get()));
    ASSERT_EQ(TIFFWriteDirectory(tif.get()), 1);
    ASSERT_EQ(TIFFCreateEXIFDirectory(tif.get()), 0);
    ASSERT_NO_FATAL_FAILURE(setCustomValues(tif.get(), Kind::Exif));
    uint64_t off = 0;
    ASSERT_EQ(TIFFWriteCustomDirectory(tif.get(), &off), 1);
    EXPECT_TRUE(cap.errors().empty()) << joined(cap.errors());
    tif.reset();
    ASSERT_EQ(cap.errors().size(), 1u) << joined(cap.errors());
    EXPECT_TRUE(isDiag(cap.errors()[0], "TIFFRewriteDirectory", {"IFD loop"}));
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());

    /* The main IFD and the custom IFD are both intact on disk. */
    ErrorCapture rcap;
    tif = adopt(mt.open("r", rcap.options()));
    ASSERT_NE(tif, nullptr);
    EXPECT_EQ(TIFFNumberOfDirectories(tif.get()), 1u);
    ASSERT_NO_FATAL_FAILURE(expectMain(tif.get()));
    ASSERT_EQ(TIFFReadEXIFDirectory(tif.get(), off), 1);
    ASSERT_NO_FATAL_FAILURE(expectCustomValues(tif.get(), Kind::Exif));
    tif.reset();
    EXPECT_TRUE(rcap.errors().empty()) << joined(rcap.errors());
    EXPECT_TRUE(rcap.warnings().empty()) << joined(rcap.warnings());
}

TEST(CreateCustomDirectory, NullFieldArrayReportsAnError)
{
    /*
     * The only TIFFCreateCustomDirectory() call reachable black-box.  The
     * NULL case is handled deliberately (issue #916, test/custom_dir.c): an
     * error is reported and a default (main image) directory is set up.
     */
    MemoryTiff mt;
    uint64_t off = 0;
    ASSERT_NO_FATAL_FAILURE(writeWithCustom(mt, "wl", Kind::Exif, off));
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);

    const Mark m = mark(cap);
    /* Surprise: failure is signalled by 1, success by 0. */
    EXPECT_EQ(TIFFCreateCustomDirectory(tif.get(), nullptr), 1);
    const auto errs = errorsSince(cap, m);
    ASSERT_EQ(errs.size(), 1u) << joined(errs);
    EXPECT_TRUE(isDiag(errs[0], "TIFFCreateCustomDirectory",
                       {"TIFFFieldArray", "NULL"}));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), kNoDir);

    /* The main directory's values are gone, but its tags are known. */
    EXPECT_EQ(desc(tif.get()), "<unset>");
    EXPECT_EQ(TIFFSetField(tif.get(), TIFFTAG_IMAGEDESCRIPTION, "default"), 1);
    EXPECT_EQ(desc(tif.get()), "default");

    /* The main IFD in the file is untouched and can be returned to. */
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
    ASSERT_NO_FATAL_FAILURE(expectMain(tif.get()));
    EXPECT_EQ(cap.errors().size(), 1u) << joined(cap.errors());
    EXPECT_TRUE(cap.warnings().empty()) << joined(cap.warnings());
}

/* ===================================================================
 * Reading a custom directory at a bad offset
 * =================================================================== */

class BadOffset : public ::testing::TestWithParam<Kind>
{
  protected:
    void SetUp() override
    {
        ASSERT_NO_FATAL_FAILURE(writeWithCustom(mt, "wl", GetParam(), off));
    }

    MemoryTiff mt;
    uint64_t off = 0;
};

TEST_P(BadOffset, BogusOffsetFails)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const Mark m = mark(cap);
    /* Offset 10 lies inside the main image's pixel data. */
    EXPECT_EQ(readCustom(tif.get(), GetParam(), 10), 0);
    const auto errs = errorsSince(cap, m);
    ASSERT_EQ(errs.size(), 2u) << joined(errs);
    EXPECT_TRUE(isDiag(errs[0], "TIFFFetchDirectory",
                       {"Sanity check on directory count"}));
    EXPECT_TRUE(isDiag(errs[1], "TIFFReadCustomDirectory", {"offset 10"}));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    /* The failure leaves the main IFD current and intact. */
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    ASSERT_NO_FATAL_FAILURE(expectMain(tif.get()));
    /* The real custom directory can still be read. */
    ASSERT_EQ(readCustom(tif.get(), GetParam(), off), 1);
    ASSERT_NO_FATAL_FAILURE(expectCustomValues(tif.get(), GetParam()));
    EXPECT_EQ(cap.errors().size(), 2u) << joined(cap.errors());
}

TEST_P(BadOffset, OffsetPastEndOfFileFails)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const uint64_t bad = mt.data().size() + 1000;
    const Mark m = mark(cap);
    EXPECT_EQ(readCustom(tif.get(), GetParam(), bad), 0);
    const auto errs = errorsSince(cap, m);
    ASSERT_EQ(errs.size(), 2u) << joined(errs);
    EXPECT_TRUE(isDiag(errs[0], "TIFFFetchDirectory",
                       {"Can not read TIFF directory count"}));
    EXPECT_TRUE(isDiag(errs[1], "TIFFReadCustomDirectory",
                       {"offset " + std::to_string(bad)}));
    EXPECT_EQ(warningsSince(cap, m), 0u);
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    ASSERT_NO_FATAL_FAILURE(expectMain(tif.get()));
    EXPECT_EQ(cap.errors().size(), 2u) << joined(cap.errors());
}

TEST_P(BadOffset, FailureAfterACustomDirectoryKeepsIt)
{
    ErrorCapture cap;
    auto tif = adopt(mt.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    ASSERT_EQ(readCustom(tif.get(), GetParam(), off), 1);
    const Mark m = mark(cap);
    EXPECT_EQ(readCustom(tif.get(), GetParam(), 10), 0);
    EXPECT_EQ(errorsSince(cap, m).size(), 2u) << joined(errorsSince(cap, m));
    /* The previously read custom directory is still current. */
    ASSERT_NO_FATAL_FAILURE(expectCustomValues(tif.get(), GetParam()));
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1);
    ASSERT_NO_FATAL_FAILURE(expectMain(tif.get()));
    EXPECT_EQ(cap.errors().size(), 2u) << joined(cap.errors());
}

TEST_P(BadOffset, SetDirectoryAfterAFailedReadUsesAbsoluteOffsets)
{
    /* Issue #980: the failed read moved tif_diroff to the bad custom-IFD
     * offset, and TIFFSetDirectory() then stepped from there to reach a
     * main IFD that is not in the IFD offset cache yet. */
    MemoryTiff two;
    {
        ErrorCapture wcap;
        auto w = adopt(two.open("w", wcap.options()));
        ASSERT_NE(w, nullptr);
        for (int i = 0; i < 2; i++)
        {
            ASSERT_NO_FATAL_FAILURE(writeMainImage(w.get()));
            ASSERT_EQ(TIFFWriteDirectory(w.get()), 1);
        }
    }
    ErrorCapture cap;
    auto tif = adopt(two.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    const uint64_t bad = two.data().size() + 1000;
    EXPECT_EQ(readCustom(tif.get(), GetParam(), bad), 0);
    EXPECT_EQ(cap.errors().size(), 2u) << joined(cap.errors());
    const Mark m = mark(cap);
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 1), 1) << joined(cap.errors());
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), 1u);
    ASSERT_NO_FATAL_FAILURE(expectMain(tif.get()));
    ASSERT_EQ(TIFFSetDirectory(tif.get(), 0), 1) << joined(cap.errors());
    EXPECT_EQ(TIFFCurrentDirectory(tif.get()), 0u);
    ASSERT_NO_FATAL_FAILURE(expectMain(tif.get()));
    EXPECT_TRUE(errorsSince(cap, m).empty()) << joined(errorsSince(cap, m));
    EXPECT_EQ(warningsSince(cap, m), 0u);
}

INSTANTIATE_TEST_SUITE_P(CustomDirectory, BadOffset,
                         ::testing::Values(Kind::Exif, Kind::Gps),
                         [](const ::testing::TestParamInfo<Kind> &info)
                         { return std::string(kindName(info.param)); });

/* ===================================================================== */
/* Ported plain-C custom-directory programs (gtest consolidation batch   */
/* 5).                                                                   */
/* ===================================================================== */

/* ported from test/custom_dir.c
 *
 * A custom directory whose field array reuses mainline tag numbers with
 * different types (the "Custom1" pseudo-ImageWidth), the
 * TIFFCreateCustomDirectory(tif, NULL) regression (issue #916), and an
 * EXIF IFD plus SubIFD round trip.  The TIFFFieldArray deliberately
 * declares a count of 2 for its 3-entry array, as the original did. */

constexpr uint32_t kTagSint8 = 65100;

TIFFField kConflictingCustomFields[] = {
    {TIFFTAG_IMAGEWIDTH, -1, -1, TIFF_ASCII, 0, TIFF_SETGET_ASCII, FIELD_CUSTOM,
     1, 0, const_cast<char *>("Custom1"), nullptr},
    {TIFFTAG_DOTRANGE, -1, -1, TIFF_ASCII, 0, TIFF_SETGET_ASCII, FIELD_CUSTOM,
     1, 0, const_cast<char *>("Custom2"), nullptr},
    {kTagSint8, -1, -1, TIFF_SBYTE, 0, TIFF_SETGET_SINT8, FIELD_CUSTOM, 1, 0,
     const_cast<char *>("SINT8"), nullptr},
};

TIFFFieldArray kConflictingCustomFieldArray = {tfiatOther, 0, 2,
                                               kConflictingCustomFields};

TEST(CustomDirFile, ConflictingTagsAndNullFieldArray)
{
    MemoryTiff mem;
    ErrorCapture cap;
    uint64_t dirOffset = 0;
    uint64_t dirOffset2 = 0;
    {
        TiffPtr tif = adopt(mem.open("w+", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        unsigned char buf[3] = {0, 127, 255};
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 1), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGELENGTH, 1), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 3), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 1), 1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG),
                  1);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB), 1);
        ASSERT_NE(TIFFWriteScanline(t, buf, 0, 0), -1);
        ASSERT_EQ(TIFFWriteDirectory(t), 1);

        /* An EXIF directory. */
        ASSERT_EQ(TIFFCreateEXIFDirectory(t), 0);
        ASSERT_EQ(TIFFSetField(t, EXIFTAG_SPECTRALSENSITIVITY,
                               "EXIF Spectral Sensitivity"),
                  1);
        ASSERT_EQ(TIFFWriteCustomDirectory(t, &dirOffset), 1);

        /* A NULL TIFFFieldArray is an error (issue #916); a default
         * directory is returned on error, on which mainline tags work but
         * the custom SINT8 tag does not. */
        EXPECT_NE(TIFFCreateCustomDirectory(t, nullptr), 0)
            << "NULL field array was not handled as an error";
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 1), 1);
        EXPECT_EQ(TIFFSetField(t, kTagSint8, 15), 0)
            << "TIFFSetField() for the unmerged SINT8 tag did not fail";

        /* A custom directory with tags that conflict with mainline TIFF
         * tags. */
        TIFFFreeDirectory(t);
        ASSERT_EQ(TIFFCreateCustomDirectory(t, &kConflictingCustomFieldArray),
                  0);
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_IMAGEWIDTH, "*Custom1"), 1)
            << "can't write pseudo-ImageWidth";
        ASSERT_EQ(TIFFSetField(t, TIFFTAG_DOTRANGE, "*Custom2"), 1)
            << "can't write pseudo-DotRange";
        ASSERT_EQ(TIFFWriteCustomDirectory(t, &dirOffset2), 1);

        /* Back to the first directory for the EXIFIFD and SubIFD
         * pointers. */
        TIFFSetDirectory(t, 0);
        TIFFSetField(t, TIFFTAG_EXIFIFD, dirOffset);
        TIFFSetField(t, TIFFTAG_SUBIFD, 1, &dirOffset2);
    }

    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();

    uint64_t readDirOffset = 0;
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_EXIFIFD, &readDirOffset), 1);
    EXPECT_EQ(readDirOffset, dirOffset);

    uint16_t count16 = 0;
    uint64_t *dirOffset2Ptr = nullptr;
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_SUBIFD, &count16, &dirOffset2Ptr), 1);
    ASSERT_NE(dirOffset2Ptr, nullptr);
    EXPECT_EQ(count16, 1);
    EXPECT_EQ(dirOffset2Ptr[0], dirOffset2);

    char *ascii = nullptr;
    ASSERT_EQ(TIFFReadEXIFDirectory(t, readDirOffset), 1);
    ASSERT_EQ(TIFFGetField(t, EXIFTAG_SPECTRALSENSITIVITY, &ascii), 1);
    EXPECT_STREQ(ascii, "EXIF Spectral Sensitivity");

    ASSERT_EQ(
        TIFFReadCustomDirectory(t, dirOffset2, &kConflictingCustomFieldArray),
        1);
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_IMAGEWIDTH, &ascii), 1);
    EXPECT_STREQ(ascii, "*Custom1");
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_DOTRANGE, &ascii), 1);
    EXPECT_STREQ(ascii, "*Custom2");
}

/* ported from test/test_exif_custom_ifd.c
 *
 * The custom-IFD default-field lookup in TIFFReadCustomDirectory()
 * (merge request !1023): tags not in the custom directory's field array
 * consult the default TIFF field array before an anonymous field is
 * created, but only for FIELD_CUSTOM descriptors with a usable get/set
 * convention and a compatible on-disk type. */

/* Whether the tag is present as an anonymous passcount field readable
 * with the (count, pointer) convention. */
::testing::AssertionResult isAnonymousTag(TIFF *tif, uint32_t tag)
{
    const TIFFField *fld = TIFFFieldWithTag(tif, tag);
    if (fld == nullptr)
    {
        return ::testing::AssertionFailure()
               << "tag " << tag << " not registered";
    }
    if (!TIFFFieldIsAnonymous(fld))
    {
        return ::testing::AssertionFailure()
               << "tag " << tag << " not anonymous";
    }
    if (!TIFFFieldPassCount(fld))
    {
        return ::testing::AssertionFailure()
               << "tag " << tag << " not passcount";
    }
    uint32_t count = 0;
    void *data = nullptr;
    if (!TIFFGetField(tif, tag, &count, &data) || count == 0 || data == nullptr)
    {
        return ::testing::AssertionFailure()
               << "tag " << tag << " not readable as an anonymous field";
    }
    return ::testing::AssertionSuccess();
}

TEST(ExifCustomIfd, MainIfdTagsStayAnonymous)
{
    /* Write a palette ClassicTIFF and read IFD 0 as an EXIF custom
     * directory: none of its tags are in the EXIF field array, so every
     * entry takes the default-field lookup path.  ColorMap and
     * TransferFunction are TIFF_SETGET_OTHER (pre-fix: assert abort in
     * TIFFFetchNormalTag()); StripOffsets/StripByteCounts are
     * TIFF_SETGET_UNDEFINED; Compression would invoke
     * TIFFSetCompressionScheme() if merged.  All must fall back to
     * anonymous fields and the main IFD must stay readable. */
    MemoryTiff mem;
    ErrorCapture cap;
    {
        TiffPtr tif = adopt(mem.open("w", cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 1);
        TIFFSetField(t, TIFFTAG_IMAGELENGTH, 1);
        TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8);
        TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1);
        TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 1);
        TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_PALETTE);
        TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
        std::vector<uint16_t> cmap(3 * 256, 0);
        TIFFSetField(t, TIFFTAG_COLORMAP, cmap.data(), cmap.data() + 256,
                     cmap.data() + 512);
        std::vector<uint16_t> tf(256, 0);
        TIFFSetField(t, TIFFTAG_TRANSFERFUNCTION, tf.data());
        TIFFSetField(t, TIFFTAG_DOTRANGE, 0, 255);
        unsigned char pixel = 42;
        TIFFWriteEncodedStrip(t, 0, &pixel, 1);
        TIFFWriteDirectory(t);
    }

    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    const uint64_t ifd0Off = TIFFCurrentDirOffset(t);
    /* Pre-fix this hit assert(set_get_field_type != TIFF_SETGET_OTHER). */
    ASSERT_EQ(TIFFReadEXIFDirectory(t, ifd0Off), 1);
    EXPECT_TRUE(isAnonymousTag(t, TIFFTAG_COLORMAP));
    EXPECT_TRUE(isAnonymousTag(t, TIFFTAG_TRANSFERFUNCTION));
    EXPECT_TRUE(isAnonymousTag(t, TIFFTAG_STRIPOFFSETS));
    EXPECT_TRUE(isAnonymousTag(t, TIFFTAG_STRIPBYTECOUNTS));
    EXPECT_TRUE(isAnonymousTag(t, TIFFTAG_COMPRESSION));
    EXPECT_TRUE(isAnonymousTag(t, TIFFTAG_IMAGEWIDTH));
    EXPECT_TRUE(isAnonymousTag(t, TIFFTAG_DOTRANGE));

    /* The main IFD stays readable after being visited as a custom
     * directory. */
    ASSERT_EQ(TIFFSetDirectory(t, 0), 1);
    unsigned char readPixel = 0;
    ASSERT_EQ(TIFFReadEncodedStrip(t, 0, &readPixel, 1), 1);
    EXPECT_EQ(readPixel, 42);
}

/* GPSIFD/EXIFIFD read from a directory that does not define them use the
 * default scalar descriptor (TIFF_SETGET_UINT64, no passcount) instead of
 * an anonymous field, in ClassicTIFF (on-disk TIFF_LONG/TIFF_IFD against
 * a declared TIFF_LONG8) and BigTIFF. */
void runGpsIfdScalar(const char *mode)
{
    MemoryTiff mem;
    ErrorCapture cap;
    uint64_t gpsOffWrite = 0;
    {
        TiffPtr tif = adopt(mem.open(mode, cap.options()));
        ASSERT_NE(tif, nullptr);
        TIFF *t = tif.get();
        TIFFSetField(t, TIFFTAG_IMAGEWIDTH, 1);
        TIFFSetField(t, TIFFTAG_IMAGELENGTH, 1);
        TIFFSetField(t, TIFFTAG_BITSPERSAMPLE, 8);
        TIFFSetField(t, TIFFTAG_SAMPLESPERPIXEL, 1);
        TIFFSetField(t, TIFFTAG_ROWSPERSTRIP, 1);
        TIFFSetField(t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
        TIFFSetField(t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(t, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
        /* Reserve space for GPSIFD and EXIFIFD in IFD 0. */
        TIFFSetField(t, TIFFTAG_GPSIFD, (uint64_t)0);
        TIFFSetField(t, TIFFTAG_EXIFIFD, (uint64_t)0);
        unsigned char pixel = 0;
        TIFFWriteEncodedStrip(t, 0, &pixel, 1);
        TIFFWriteDirectory(t);
        /* A non-empty GPS sub-IFD. */
        TIFFCreateGPSDirectory(t);
        TIFFSetField(t, GPSTAG_LATITUDEREF, "N");
        TIFFWriteCustomDirectory(t, &gpsOffWrite);
        TIFFSetDirectory(t, 0);
        TIFFSetField(t, TIFFTAG_GPSIFD, gpsOffWrite);
        TIFFSetField(t, TIFFTAG_EXIFIFD, gpsOffWrite);
        TIFFWriteDirectory(t);
    }

    TiffPtr tif = adopt(mem.open("r", cap.options()));
    ASSERT_NE(tif, nullptr);
    TIFF *t = tif.get();
    uint64_t gpsOffRead = 0;
    ASSERT_EQ(TIFFGetField(t, TIFFTAG_GPSIFD, &gpsOffRead), 1);
    ASSERT_EQ(gpsOffRead, gpsOffWrite);

    /* Read IFD 0 as a custom (EXIF) directory: GPSIFD and EXIFIFD hit the
     * default-field lookup and must come out as scalars. */
    const uint64_t ifd0Off = TIFFCurrentDirOffset(t);
    ASSERT_EQ(TIFFReadEXIFDirectory(t, ifd0Off), 1);
    for (const uint32_t tag : {TIFFTAG_GPSIFD, TIFFTAG_EXIFIFD})
    {
        SCOPED_TRACE(tag == TIFFTAG_GPSIFD ? "GPSIFD" : "EXIFIFD");
        const TIFFField *fld = TIFFFieldWithTag(t, tag);
        ASSERT_NE(fld, nullptr);
        EXPECT_FALSE(TIFFFieldIsAnonymous(fld))
            << "not registered with the default scalar definition";
        EXPECT_FALSE(TIFFFieldPassCount(fld));
        uint64_t off = 0;
        ASSERT_EQ(TIFFGetField(t, tag, &off), 1);
        EXPECT_EQ(off, gpsOffWrite);
    }
}

TEST(ExifCustomIfd, GpsIfdScalarClassic) { runGpsIfdScalar("w"); }

TEST(ExifCustomIfd, GpsIfdScalarBigTiff) { runGpsIfdScalar("w8"); }

} // namespace

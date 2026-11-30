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

namespace
{

using tifftest::ErrorCapture;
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

/*
 * Whether `msg` is a diagnostic reported by `module` that contains each of
 * `phrases`.  Only the reporting module and discriminating phrases are
 * checked: the full wording of a diagnostic is not part of the API.
 */
::testing::AssertionResult isDiag(const std::string &msg,
                                  const std::string &module,
                                  std::initializer_list<std::string> phrases)
{
    if (msg.compare(0, module.size() + 2, module + ": ") != 0)
        return ::testing::AssertionFailure()
               << "\"" << msg << "\" is not reported by " << module;
    for (const auto &p : phrases)
        if (msg.find(p) == std::string::npos)
            return ::testing::AssertionFailure()
                   << "\"" << msg << "\" does not contain \"" << p << "\"";
    return ::testing::AssertionSuccess();
}

/* All the given messages, one per line, for failure output. */
std::string joined(const std::vector<std::string> &v)
{
    std::string out;
    for (const auto &s : v)
        out += s + "\n";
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
        return "<unset>";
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
        ASSERT_EQ(TIFFSetField(tif.get(), pointerTag(k), uint64_t{0}), 1);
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
        ASSERT_EQ(TIFFSetField(tif.get(), pointerTag(kinds[i]), offs[i]), 1);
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

INSTANTIATE_TEST_SUITE_P(CustomDirectory, BadOffset,
                         ::testing::Values(Kind::Exif, Kind::Gps),
                         [](const ::testing::TestParamInfo<Kind> &info)
                         { return std::string(kindName(info.param)); });

} // namespace

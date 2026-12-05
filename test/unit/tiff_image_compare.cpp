/*
 * Whole-image decoding and comparison helpers for the unit tests; see
 * tiff_image_compare.h.
 */

#include "tiff_image_compare.h"

#include <cstdlib>
#include <sstream>

#include "tiff_test_support.h"
#include "tiffio.h"

namespace tifftest
{

namespace
{

/* Open the file read-only with capturing handlers, so diagnostics are
 * collected instead of reaching stderr. */
TIFF *openCaptured(const std::string &path, ErrorCapture &capture)
{
    return TIFFOpenExt(path.c_str(), "r", capture.options());
}

std::string joinedErrors(ErrorCapture &capture, const char *fallback)
{
    if (capture.errors().empty())
    {
        return fallback;
    }
    std::ostringstream text;
    for (const std::string &error : capture.errors())
    {
        if (text.tellp() > 0)
        {
            text << "; ";
        }
        text << error;
    }
    return text.str();
}

} // namespace

std::optional<DecodedImage> decodeRGBA(const std::string &path,
                                       uint16_t dirIndex, std::string *error)
{
    ErrorCapture capture;
    TIFF *tif = openCaptured(path, capture);
    if (tif == nullptr)
    {
        if (error != nullptr)
        {
            *error = joinedErrors(capture, "cannot open file");
        }
        return std::nullopt;
    }

    std::optional<DecodedImage> result;
    if (TIFFSetDirectory(tif, dirIndex) != 1)
    {
        if (error != nullptr)
        {
            *error = joinedErrors(capture, "cannot select directory");
        }
    }
    else
    {
        char reason[1024] = "";
        if (TIFFRGBAImageOK(tif, reason) != 1)
        {
            if (error != nullptr)
            {
                *error = reason[0] != '\0' ? reason : "not RGBA-decodable";
            }
        }
        else
        {
            DecodedImage image;
            uint32_t width = 0;
            uint32_t height = 0;
            (void)TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &width);
            (void)TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &height);
            image.width = width;
            image.height = height;
            image.pixels.resize(static_cast<size_t>(width) * height);
            if (width == 0 || height == 0 ||
                TIFFReadRGBAImageOriented(tif, width, height,
                                          image.pixels.data(),
                                          ORIENTATION_TOPLEFT, 0) != 1)
            {
                if (error != nullptr)
                {
                    *error = joinedErrors(capture, "RGBA decode failed");
                }
            }
            else
            {
                result = std::move(image);
                if (error != nullptr)
                {
                    error->clear();
                }
            }
        }
    }
    TIFFClose(tif);
    return result;
}

testing::AssertionResult structurallySound(const std::string &path)
{
    ErrorCapture capture;
    TIFF *tif = openCaptured(path, capture);
    if (tif == nullptr)
    {
        return testing::AssertionFailure()
               << path
               << ": open failed: " << joinedErrors(capture, "no diagnostic");
    }

    unsigned directory = 0;
    do
    {
        if (TIFFIsTiled(tif))
        {
            tmsize_t tileSize = TIFFTileSize(tif);
            if (tileSize <= 0)
            {
                TIFFClose(tif);
                return testing::AssertionFailure()
                       << path << " directory " << directory
                       << ": invalid tile size";
            }
            std::vector<uint8_t> buffer(static_cast<size_t>(tileSize));
            uint32_t tiles = TIFFNumberOfTiles(tif);
            for (uint32_t tile = 0; tile < tiles; tile++)
            {
                if (TIFFReadEncodedTile(tif, tile, buffer.data(), tileSize) < 0)
                {
                    TIFFClose(tif);
                    return testing::AssertionFailure()
                           << path << " directory " << directory << " tile "
                           << tile << ": read failed: "
                           << joinedErrors(capture, "no diagnostic");
                }
            }
        }
        else
        {
            tmsize_t stripSize = TIFFStripSize(tif);
            if (stripSize <= 0)
            {
                TIFFClose(tif);
                return testing::AssertionFailure()
                       << path << " directory " << directory
                       << ": invalid strip size";
            }
            std::vector<uint8_t> buffer(static_cast<size_t>(stripSize));
            uint32_t strips = TIFFNumberOfStrips(tif);
            for (uint32_t strip = 0; strip < strips; strip++)
            {
                if (TIFFReadEncodedStrip(tif, strip, buffer.data(), stripSize) <
                    0)
                {
                    TIFFClose(tif);
                    return testing::AssertionFailure()
                           << path << " directory " << directory << " strip "
                           << strip << ": read failed: "
                           << joinedErrors(capture, "no diagnostic");
                }
            }
        }
        directory++;
    } while (TIFFReadDirectory(tif) == 1);

    TIFFClose(tif);
    return testing::AssertionSuccess();
}

namespace
{

testing::AssertionResult geometryMatches(const DecodedImage &a,
                                         const DecodedImage &b)
{
    if (a.width != b.width || a.height != b.height)
    {
        return testing::AssertionFailure()
               << "geometry differs: " << a.width << "x" << a.height << " vs "
               << b.width << "x" << b.height;
    }
    if (a.pixels.size() != b.pixels.size())
    {
        return testing::AssertionFailure()
               << "raster size differs: " << a.pixels.size() << " vs "
               << b.pixels.size();
    }
    return testing::AssertionSuccess();
}

} // namespace

testing::AssertionResult imagesIdentical(const DecodedImage &a,
                                         const DecodedImage &b)
{
    testing::AssertionResult geometry = geometryMatches(a, b);
    if (!geometry)
    {
        return geometry;
    }
    for (size_t i = 0; i < a.pixels.size(); i++)
    {
        if (a.pixels[i] != b.pixels[i])
        {
            uint32_t x = static_cast<uint32_t>(i % a.width);
            uint32_t y = static_cast<uint32_t>(i / a.width);
            std::ostringstream message;
            message << "first differing pixel at (x, y) = (" << x << ", " << y
                    << "): " << std::hex << std::showbase << a.pixels[i]
                    << " vs " << b.pixels[i];
            return testing::AssertionFailure() << message.str();
        }
    }
    return testing::AssertionSuccess();
}

testing::AssertionResult imagesClose(const DecodedImage &a,
                                     const DecodedImage &b, int tolerance)
{
    testing::AssertionResult geometry = geometryMatches(a, b);
    if (!geometry)
    {
        return geometry;
    }
    int worst = 0;
    size_t worstIndex = 0;
    for (size_t i = 0; i < a.pixels.size(); i++)
    {
        uint32_t pa = a.pixels[i];
        uint32_t pb = b.pixels[i];
        int diffs[4] = {
            std::abs(static_cast<int>(TIFFGetR(pa)) -
                     static_cast<int>(TIFFGetR(pb))),
            std::abs(static_cast<int>(TIFFGetG(pa)) -
                     static_cast<int>(TIFFGetG(pb))),
            std::abs(static_cast<int>(TIFFGetB(pa)) -
                     static_cast<int>(TIFFGetB(pb))),
            std::abs(static_cast<int>(TIFFGetA(pa)) -
                     static_cast<int>(TIFFGetA(pb))),
        };
        for (int diff : diffs)
        {
            if (diff > worst)
            {
                worst = diff;
                worstIndex = i;
            }
        }
    }
    if (worst > tolerance)
    {
        uint32_t x = static_cast<uint32_t>(worstIndex % a.width);
        uint32_t y = static_cast<uint32_t>(worstIndex / a.width);
        std::ostringstream message;
        message << "worst channel difference " << worst << " > tolerance "
                << tolerance << " at (x, y) = (" << x << ", " << y
                << "): " << std::hex << std::showbase << a.pixels[worstIndex]
                << " vs " << b.pixels[worstIndex];
        return testing::AssertionFailure() << message.str();
    }
    return testing::AssertionSuccess();
}

std::string imagePath(const char *name)
{
    return std::string(TIFFTEST_IMAGES_DIR) + "/" + name;
}

std::string refPath(const char *name)
{
    return std::string(TIFFTEST_REFS_DIR) + "/" + name;
}

unsigned directoryCount(const std::string &path)
{
    ErrorCapture capture;
    TIFF *tif = openCaptured(path, capture);
    if (tif == nullptr)
    {
        return 0;
    }
    unsigned count = TIFFNumberOfDirectories(tif);
    TIFFClose(tif);
    return count;
}

} // namespace tifftest

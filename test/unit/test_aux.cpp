// Unit tests for the checked arithmetic and clamping helpers in tif_aux.c.
// These are characterization tests of existing behaviour.

#include "tiff_test_support.h"
#include "tiffiop.h"
#include <gtest/gtest.h>

#include <cfloat>
#include <cmath>
#include <cstdint>
#include <limits>

namespace
{

// A writable in-memory TIFF whose diagnostics are captured.  The TIFF
// handle is only used by the functions under test for error reporting.
class AuxTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        tif_ = mem_.open("w", capture_.options());
        ASSERT_NE(tif_, nullptr);
    }

    void TearDown() override
    {
        if (tif_)
            TIFFClose(tif_);
    }

    tifftest::ErrorCapture capture_;
    tifftest::MemoryTiff mem_;
    TIFF *tif_ = nullptr;
};

} // namespace

/* ---- _TIFFMultiply32 ------------------------------------------------- */

TEST_F(AuxTest, Multiply32Normal)
{
    EXPECT_EQ(_TIFFMultiply32(tif_, 6, 7, "mod"), 42u);
    EXPECT_EQ(_TIFFMultiply32(tif_, 0, 12345, "mod"), 0u);
    EXPECT_EQ(_TIFFMultiply32(tif_, 12345, 0, "mod"), 0u);
    EXPECT_EQ(_TIFFMultiply32(tif_, UINT32_MAX, 1, "mod"), UINT32_MAX);
    EXPECT_EQ(_TIFFMultiply32(tif_, 65536, 65535, "mod"), 0xFFFF0000u);
    EXPECT_TRUE(capture_.errors().empty());
}

TEST_F(AuxTest, Multiply32Overflow)
{
    EXPECT_EQ(_TIFFMultiply32(tif_, 65536, 65536, "Mult32Module"), 0u);
    EXPECT_TRUE(capture_.errorsContain("Mult32Module"));
    EXPECT_TRUE(capture_.errorsContain("Integer overflow"));
    EXPECT_EQ(_TIFFMultiply32(tif_, UINT32_MAX, 2, "Mult32Module"), 0u);
    EXPECT_EQ(capture_.errors().size(), 2u);
}

TEST(AuxNullTiff, Multiply32NullTiffNoCrash)
{
    // Default handler may print to stderr on the overflow path.
    EXPECT_EQ(_TIFFMultiply32(nullptr, 3, 4, "mod"), 12u);
    EXPECT_EQ(_TIFFMultiply32(nullptr, UINT32_MAX, 2, "mod"), 0u);
}

/* ---- _TIFFMultiply64 ------------------------------------------------- */

TEST_F(AuxTest, Multiply64Normal)
{
    EXPECT_EQ(_TIFFMultiply64(tif_, 6, 7, "mod"), 42u);
    EXPECT_EQ(_TIFFMultiply64(tif_, 0, UINT64_MAX, "mod"), 0u);
    EXPECT_EQ(_TIFFMultiply64(tif_, UINT64_MAX, 1, "mod"), UINT64_MAX);
    EXPECT_EQ(
        _TIFFMultiply64(tif_, UINT64_C(1) << 32, UINT64_C(1) << 31, "mod"),
        UINT64_C(1) << 63);
    EXPECT_TRUE(capture_.errors().empty());
}

TEST_F(AuxTest, Multiply64Overflow)
{
    EXPECT_EQ(_TIFFMultiply64(tif_, UINT64_C(1) << 32, UINT64_C(1) << 32,
                              "Mult64Module"),
              0u);
    EXPECT_TRUE(capture_.errorsContain("Mult64Module"));
    EXPECT_TRUE(capture_.errorsContain("Integer overflow"));
    EXPECT_EQ(_TIFFMultiply64(tif_, UINT64_MAX, 2, "Mult64Module"), 0u);
    EXPECT_EQ(capture_.errors().size(), 2u);
}

TEST(AuxNullTiff, Multiply64NullTiffNoCrash)
{
    EXPECT_EQ(_TIFFMultiply64(nullptr, 3, 4, "mod"), 12u);
    EXPECT_EQ(_TIFFMultiply64(nullptr, UINT64_MAX, 2, "mod"), 0u);
}

/* ---- _TIFFAdd64 ------------------------------------------------------ */

TEST_F(AuxTest, Add64Normal)
{
    EXPECT_EQ(_TIFFAdd64(tif_, 1, 2, "mod"), 3u);
    EXPECT_EQ(_TIFFAdd64(tif_, 0, 0, "mod"), 0u);
    EXPECT_EQ(_TIFFAdd64(tif_, UINT64_MAX, 0, "mod"), UINT64_MAX);
    EXPECT_EQ(_TIFFAdd64(tif_, UINT64_MAX - 5, 5, "mod"), UINT64_MAX);
    EXPECT_TRUE(capture_.errors().empty());
}

TEST_F(AuxTest, Add64OverflowReportsError)
{
    EXPECT_EQ(_TIFFAdd64(tif_, UINT64_MAX, 1, "Add64Module"), 0u);
    EXPECT_TRUE(capture_.errorsContain("Add64Module"));
    EXPECT_TRUE(capture_.errorsContain("Integer overflow"));
}

TEST_F(AuxTest, Add64OverflowNullWhereIsSilent)
{
    // With a NULL module string no error is reported, but the result is
    // still 0.
    EXPECT_EQ(_TIFFAdd64(tif_, UINT64_MAX, 1, nullptr), 0u);
    EXPECT_TRUE(capture_.errors().empty());
}

TEST(AuxNullTiff, Add64NullTiffIsSilent)
{
    // Unlike the multiply functions, a NULL tif suppresses the error.
    EXPECT_EQ(_TIFFAdd64(nullptr, 1, 2, "mod"), 3u);
    EXPECT_EQ(_TIFFAdd64(nullptr, UINT64_MAX, 1, "mod"), 0u);
}

/* ---- _TIFFClampDoubleToFloat ----------------------------------------- */

TEST(AuxClamp, DoubleToFloatInRange)
{
    EXPECT_EQ(_TIFFClampDoubleToFloat(0.0), 0.0f);
    EXPECT_EQ(_TIFFClampDoubleToFloat(1.5), 1.5f);
    EXPECT_EQ(_TIFFClampDoubleToFloat(-2.25), -2.25f);
    EXPECT_EQ(_TIFFClampDoubleToFloat(static_cast<double>(FLT_MAX)), FLT_MAX);
    EXPECT_EQ(_TIFFClampDoubleToFloat(-static_cast<double>(FLT_MAX)), -FLT_MAX);
}

TEST(AuxClamp, DoubleToFloatOutOfRange)
{
    EXPECT_EQ(_TIFFClampDoubleToFloat(1e300), FLT_MAX);
    EXPECT_EQ(_TIFFClampDoubleToFloat(-1e300), -FLT_MAX);
    EXPECT_EQ(_TIFFClampDoubleToFloat(static_cast<double>(FLT_MAX) * 2.0),
              FLT_MAX);
    // Infinities are clamped to the finite extremes.
    EXPECT_EQ(_TIFFClampDoubleToFloat(std::numeric_limits<double>::infinity()),
              FLT_MAX);
    EXPECT_EQ(_TIFFClampDoubleToFloat(-std::numeric_limits<double>::infinity()),
              -FLT_MAX);
}

TEST(AuxClamp, DoubleToFloatNaNPropagates)
{
    // NaN fails both range comparisons and passes through the cast.
    EXPECT_TRUE(std::isnan(
        _TIFFClampDoubleToFloat(std::numeric_limits<double>::quiet_NaN())));
}

/* ---- _TIFFClampDoubleToUInt32 ---------------------------------------- */

TEST(AuxClamp, DoubleToUInt32InRange)
{
    EXPECT_EQ(_TIFFClampDoubleToUInt32(0.0), 0u);
    EXPECT_EQ(_TIFFClampDoubleToUInt32(12345.0), 12345u);
    EXPECT_EQ(_TIFFClampDoubleToUInt32(3.99), 3u); // truncates
    EXPECT_EQ(_TIFFClampDoubleToUInt32(4294967295.0), UINT32_MAX);
}

TEST(AuxClamp, DoubleToUInt32Negative)
{
    EXPECT_EQ(_TIFFClampDoubleToUInt32(-1.0), 0u);
    EXPECT_EQ(_TIFFClampDoubleToUInt32(-1e300), 0u);
    EXPECT_EQ(
        _TIFFClampDoubleToUInt32(-std::numeric_limits<double>::infinity()), 0u);
}

TEST(AuxClamp, DoubleToUInt32TooLarge)
{
    EXPECT_EQ(_TIFFClampDoubleToUInt32(4294967296.0), UINT32_MAX);
    EXPECT_EQ(_TIFFClampDoubleToUInt32(1e300), UINT32_MAX);
    EXPECT_EQ(_TIFFClampDoubleToUInt32(std::numeric_limits<double>::infinity()),
              UINT32_MAX);
}

TEST(AuxClamp, DoubleToUInt32NaNIsMax)
{
    EXPECT_EQ(
        _TIFFClampDoubleToUInt32(std::numeric_limits<double>::quiet_NaN()),
        UINT32_MAX);
}

// Unit tests for the public rational value API in tif_rational.c: the
// TIFFRational and TIFFSRational types, the TIFFRationalStatus values, and
// the validity, conversion, reduction and comparison functions.  These are
// black-box tests of the exported interface.

#include "tiffio.h"
#include <gtest/gtest.h>

#include "rational_golden.h"

#include <bit>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <random>
#include <vector>

/* ---- Types and status values ----------------------------------------- */

TEST(Rational, TypeLayout)
{
    EXPECT_EQ(sizeof(TIFFRational), 8u);
    EXPECT_EQ(offsetof(TIFFRational, numerator), 0u);
    EXPECT_EQ(offsetof(TIFFRational, denominator), 4u);
    EXPECT_EQ(sizeof(TIFFSRational), 8u);
    EXPECT_EQ(offsetof(TIFFSRational, numerator), 0u);
    EXPECT_EQ(offsetof(TIFFSRational, denominator), 4u);
}

TEST(Rational, StatusValues)
{
    EXPECT_EQ(static_cast<int>(TIFF_RATIONAL_EXACT), 0);
    EXPECT_EQ(static_cast<int>(TIFF_RATIONAL_ROUNDED), 1);
    EXPECT_EQ(static_cast<int>(TIFF_RATIONAL_RANGE), 2);
    EXPECT_EQ(static_cast<int>(TIFF_RATIONAL_UNDEFINED), 3);
    EXPECT_EQ(static_cast<int>(TIFF_RATIONAL_INVALID_ARGUMENT), 4);
}

TEST(Rational, IsValid)
{
    EXPECT_EQ(TIFFRationalIsValid({1, 0}), 0);
    EXPECT_EQ(TIFFRationalIsValid({0, 0}), 0);
    EXPECT_EQ(TIFFRationalIsValid({0, 1}), 1);
    EXPECT_EQ(TIFFRationalIsValid({UINT32_MAX, UINT32_MAX}), 1);
    EXPECT_EQ(TIFFSRationalIsValid({INT32_MIN, 0}), 0);
    EXPECT_EQ(TIFFSRationalIsValid({0, 0}), 0);
    EXPECT_EQ(TIFFSRationalIsValid({-1, -2}), 1);
    EXPECT_EQ(TIFFSRationalIsValid({1, INT32_MIN}), 1);
}

#ifndef TIFF_DISABLE_DEPRECATED
#ifdef __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
// The deprecated TIFFRational_t remains usable with its original fields.
TEST(Rational, DeprecatedTypeStillUsable)
{
    TIFFRational_t r = {3, 4};
    EXPECT_EQ(r.uNum, 3u);
    EXPECT_EQ(r.uDenom, 4u);
    EXPECT_EQ(sizeof(TIFFRational_t), 8u);
}
#ifdef __GNUC__
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif
#endif

/* ---- Conversion to double and float ----------------------------------- */

TEST(RationalToReal, ExactAndRoundedDouble)
{
    double v = 42.0;
    EXPECT_EQ(TIFFRationalToDouble({1, 2}, &v), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(v, 0.5);
    EXPECT_EQ(TIFFRationalToDouble({1, 3}, &v), TIFF_RATIONAL_ROUNDED);
    EXPECT_EQ(v, 0x1.5555555555555p-2);
    EXPECT_EQ(TIFFRationalToDouble({UINT32_MAX, 1}, &v), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(v, 4294967295.0);
    EXPECT_EQ(TIFFRationalToDouble({1, UINT32_MAX}, &v), TIFF_RATIONAL_ROUNDED);
    EXPECT_EQ(TIFFRationalToDouble({6, 4}, &v), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(v, 1.5);
    EXPECT_EQ(TIFFRationalToDouble({0, 7}, &v), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(v, 0.0);
    EXPECT_FALSE(std::signbit(v));
}

TEST(RationalToReal, FloatTiesAndSticky)
{
    float f = 42.0f;
    EXPECT_EQ(TIFFRationalToFloat({16777217, 1}, &f), TIFF_RATIONAL_ROUNDED);
    EXPECT_EQ(f, 16777216.0f); // tie to even
    EXPECT_EQ(TIFFRationalToFloat({16777219, 1}, &f), TIFF_RATIONAL_ROUNDED);
    EXPECT_EQ(f, 16777220.0f); // tie to even
    EXPECT_EQ(TIFFRationalToFloat({33554433, 2}, &f), TIFF_RATIONAL_ROUNDED);
    EXPECT_EQ(f, 16777216.0f); // below the halfway point
    EXPECT_EQ(TIFFRationalToFloat({33554435, 2}, &f), TIFF_RATIONAL_ROUNDED);
    EXPECT_EQ(f, 16777218.0f); // above the halfway point
    EXPECT_EQ(TIFFRationalToFloat({UINT32_MAX, 1}, &f), TIFF_RATIONAL_ROUNDED);
    EXPECT_EQ(f, 4294967296.0f);
    EXPECT_EQ(TIFFRationalToFloat({1, 2147483648u}, &f), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(f, 0x1p-31f);
    EXPECT_EQ(TIFFRationalToFloat({3, 4}, &f), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(f, 0.75f);
}

TEST(RationalToReal, SignedEdgeCases)
{
    double v = 42.0;
    EXPECT_EQ(TIFFSRationalToDouble({INT32_MIN, 1}, &v), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(v, -2147483648.0);
    EXPECT_EQ(TIFFSRationalToDouble({INT32_MIN, -1}, &v), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(v, 2147483648.0);
    EXPECT_EQ(TIFFSRationalToDouble({1, INT32_MIN}, &v), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(v, -0x1p-31);
    EXPECT_EQ(TIFFSRationalToDouble({INT32_MIN, INT32_MIN}, &v),
              TIFF_RATIONAL_EXACT);
    EXPECT_EQ(v, 1.0);
    EXPECT_EQ(TIFFSRationalToDouble({-1, -2}, &v), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(v, 0.5);
    EXPECT_EQ(TIFFSRationalToDouble({1, -3}, &v), TIFF_RATIONAL_ROUNDED);
    EXPECT_EQ(v, -0x1.5555555555555p-2);
    EXPECT_EQ(TIFFSRationalToDouble({0, -5}, &v), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(v, 0.0);
    EXPECT_FALSE(std::signbit(v));

    float f = 42.0f;
    EXPECT_EQ(TIFFSRationalToFloat({INT32_MIN, -1}, &f), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(f, 2147483648.0f);
    EXPECT_EQ(TIFFSRationalToFloat({-16777217, 1}, &f), TIFF_RATIONAL_ROUNDED);
    EXPECT_EQ(f, -16777216.0f);
    EXPECT_EQ(TIFFSRationalToFloat({0, INT32_MIN}, &f), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(f, 0.0f);
    EXPECT_FALSE(std::signbit(f));
}

TEST(RationalToReal, ZeroDenominatorLeavesOutputUnchanged)
{
    double v = 42.0;
    float f = 42.0f;
    EXPECT_EQ(TIFFRationalToDouble({5, 0}, &v), TIFF_RATIONAL_UNDEFINED);
    EXPECT_EQ(TIFFSRationalToDouble({INT32_MIN, 0}, &v),
              TIFF_RATIONAL_UNDEFINED);
    EXPECT_EQ(TIFFRationalToFloat({0, 0}, &f), TIFF_RATIONAL_UNDEFINED);
    EXPECT_EQ(TIFFSRationalToFloat({-1, 0}, &f), TIFF_RATIONAL_UNDEFINED);
    EXPECT_EQ(v, 42.0);
    EXPECT_EQ(f, 42.0f);
}

TEST(RationalToReal, NullOutput)
{
    EXPECT_EQ(TIFFRationalToDouble({1, 2}, nullptr),
              TIFF_RATIONAL_INVALID_ARGUMENT);
    EXPECT_EQ(TIFFSRationalToDouble({1, 2}, nullptr),
              TIFF_RATIONAL_INVALID_ARGUMENT);
    EXPECT_EQ(TIFFRationalToFloat({1, 2}, nullptr),
              TIFF_RATIONAL_INVALID_ARGUMENT);
    EXPECT_EQ(TIFFSRationalToFloat({1, 2}, nullptr),
              TIFF_RATIONAL_INVALID_ARGUMENT);
    // A NULL output takes precedence over an undefined value.
    EXPECT_EQ(TIFFRationalToDouble({0, 0}, nullptr),
              TIFF_RATIONAL_INVALID_ARGUMENT);
    EXPECT_EQ(TIFFSRationalToFloat({0, 0}, nullptr),
              TIFF_RATIONAL_INVALID_ARGUMENT);
}

TEST(RationalToReal, GoldenUnsigned)
{
    for (const auto &row : kToRealUnsigned)
    {
        SCOPED_TRACE(::testing::Message()
                     << row.numerator << "/" << row.denominator);
        double v = 0.0;
        float f = 0.0f;
        EXPECT_EQ(TIFFRationalToDouble({row.numerator, row.denominator}, &v),
                  row.double_status);
        EXPECT_EQ(std::bit_cast<uint64_t>(v), row.double_bits);
        EXPECT_EQ(TIFFRationalToFloat({row.numerator, row.denominator}, &f),
                  row.float_status);
        EXPECT_EQ(std::bit_cast<uint32_t>(f), row.float_bits);
    }
}

TEST(RationalToReal, GoldenSigned)
{
    for (const auto &row : kToRealSigned)
    {
        SCOPED_TRACE(::testing::Message()
                     << row.numerator << "/" << row.denominator);
        double v = 0.0;
        float f = 0.0f;
        EXPECT_EQ(TIFFSRationalToDouble({row.numerator, row.denominator}, &v),
                  row.double_status);
        EXPECT_EQ(std::bit_cast<uint64_t>(v), row.double_bits);
        EXPECT_EQ(TIFFSRationalToFloat({row.numerator, row.denominator}, &f),
                  row.float_status);
        EXPECT_EQ(std::bit_cast<uint32_t>(f), row.float_bits);
    }
}

/* ---- Conversion from double ------------------------------------------- */

namespace
{

struct FromCase
{
    double x;
    TIFFRationalStatus status;
    int64_t numerator;
    int64_t denominator;
};

constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

void CheckUnsigned(const FromCase &c)
{
    SCOPED_TRACE(::testing::Message() << std::hexfloat << c.x);
    TIFFRational r{42, 42};
    EXPECT_EQ(TIFFRationalFromDouble(c.x, &r), c.status);
    if (c.status == TIFF_RATIONAL_EXACT || c.status == TIFF_RATIONAL_ROUNDED)
    {
        EXPECT_EQ(static_cast<int64_t>(r.numerator), c.numerator);
        EXPECT_EQ(static_cast<int64_t>(r.denominator), c.denominator);
    }
    else
    {
        EXPECT_EQ(r.numerator, 42u);
        EXPECT_EQ(r.denominator, 42u);
    }
}

void CheckSigned(const FromCase &c)
{
    SCOPED_TRACE(::testing::Message() << std::hexfloat << c.x);
    TIFFSRational r{42, 42};
    EXPECT_EQ(TIFFSRationalFromDouble(c.x, &r), c.status);
    if (c.status == TIFF_RATIONAL_EXACT || c.status == TIFF_RATIONAL_ROUNDED)
    {
        EXPECT_EQ(static_cast<int64_t>(r.numerator), c.numerator);
        EXPECT_EQ(static_cast<int64_t>(r.denominator), c.denominator);
    }
    else
    {
        EXPECT_EQ(r.numerator, 42);
        EXPECT_EQ(r.denominator, 42);
    }
}

} // namespace

TEST(RationalFromDouble, Unsigned)
{
    const FromCase cases[] = {
        {0.5, TIFF_RATIONAL_EXACT, 1, 2},
        {-0.0, TIFF_RATIONAL_EXACT, 0, 1},
        {0.0, TIFF_RATIONAL_EXACT, 0, 1},
        {3.0, TIFF_RATIONAL_EXACT, 3, 1},
        {0.1, TIFF_RATIONAL_ROUNDED, 1, 10},
        {4294967295.0, TIFF_RATIONAL_EXACT, 4294967295, 1},
        // Tie: equal distances; smaller numerator wins.
        {4294967294.5, TIFF_RATIONAL_ROUNDED, 4294967294, 1},
        // Tie with 4294967295/2: equal distances; smaller denominator wins.
        {2147483647.75, TIFF_RATIONAL_ROUNDED, 2147483648, 1},
        {0x1p-31, TIFF_RATIONAL_EXACT, 1, 2147483648},
        {0x1p-32, TIFF_RATIONAL_ROUNDED, 1, 4294967295},
        {0x1p-33, TIFF_RATIONAL_ROUNDED, 0, 1},
        {1e-300, TIFF_RATIONAL_ROUNDED, 0, 1},
        {4.9e-324, TIFF_RATIONAL_ROUNDED, 0, 1},
        {0.999999999999, TIFF_RATIONAL_ROUNDED, 1, 1},
        {3.141592653589793, TIFF_RATIONAL_ROUNDED, 2698940791, 859099536},
        {4294967295.25, TIFF_RATIONAL_RANGE, 0, 0},
        {4294967296.0, TIFF_RATIONAL_RANGE, 0, 0},
        {std::nextafter(4294967295.0, kInf), TIFF_RATIONAL_RANGE, 0, 0},
        {DBL_MAX, TIFF_RATIONAL_RANGE, 0, 0},
        {-1e-300, TIFF_RATIONAL_RANGE, 0, 0},
        {-1.0, TIFF_RATIONAL_RANGE, 0, 0},
        {kInf, TIFF_RATIONAL_RANGE, 0, 0},
        {-kInf, TIFF_RATIONAL_RANGE, 0, 0},
        {kNaN, TIFF_RATIONAL_UNDEFINED, 0, 0},
    };
    for (const auto &c : cases)
    {
        CheckUnsigned(c);
    }
}

TEST(RationalFromDouble, Signed)
{
    const FromCase cases[] = {
        {-0.5, TIFF_RATIONAL_EXACT, -1, 2},
        {-0.0, TIFF_RATIONAL_EXACT, 0, 1},
        {-2147483648.0, TIFF_RATIONAL_EXACT, INT32_MIN, 1},
        {2147483647.0, TIFF_RATIONAL_EXACT, INT32_MAX, 1},
        {2147483646.5, TIFF_RATIONAL_ROUNDED, 2147483646, 1},
        // Tie: equal distances; smaller magnitude wins.
        {-2147483647.5, TIFF_RATIONAL_ROUNDED, -2147483647, 1},
        // Tie with -2147483647/2: equal distances; smaller denominator wins.
        {-1073741823.25, TIFF_RATIONAL_ROUNDED, -1073741823, 1},
        {0x1p-31, TIFF_RATIONAL_ROUNDED, 1, 2147483647},
        {-0x1p-31, TIFF_RATIONAL_ROUNDED, -1, 2147483647},
        {-1e-300, TIFF_RATIONAL_ROUNDED, 0, 1},
        {3.141592653589793, TIFF_RATIONAL_ROUNDED, 1881244168, 598818617},
        {-3.141592653589793, TIFF_RATIONAL_ROUNDED, -1881244168, 598818617},
        {2147483648.0, TIFF_RATIONAL_RANGE, 0, 0},
        {-2147483648.5, TIFF_RATIONAL_RANGE, 0, 0},
        {std::nextafter(-2147483648.0, -kInf), TIFF_RATIONAL_RANGE, 0, 0},
        {-DBL_MAX, TIFF_RATIONAL_RANGE, 0, 0},
        {kInf, TIFF_RATIONAL_RANGE, 0, 0},
        {-kInf, TIFF_RATIONAL_RANGE, 0, 0},
        {kNaN, TIFF_RATIONAL_UNDEFINED, 0, 0},
    };
    for (const auto &c : cases)
    {
        CheckSigned(c);
    }
}

TEST(RationalFromDouble, NullOutput)
{
    EXPECT_EQ(TIFFRationalFromDouble(0.5, nullptr),
              TIFF_RATIONAL_INVALID_ARGUMENT);
    EXPECT_EQ(TIFFSRationalFromDouble(0.5, nullptr),
              TIFF_RATIONAL_INVALID_ARGUMENT);
    EXPECT_EQ(TIFFRationalFromDouble(kNaN, nullptr),
              TIFF_RATIONAL_INVALID_ARGUMENT);
    EXPECT_EQ(TIFFSRationalFromDouble(-kInf, nullptr),
              TIFF_RATIONAL_INVALID_ARGUMENT);
}

TEST(RationalFromDouble, GoldenUnsigned)
{
    for (const auto &row : kFromDoubleUnsigned)
    {
        CheckUnsigned({std::bit_cast<double>(row.bits), row.status,
                       row.numerator, row.denominator});
    }
}

TEST(RationalFromDouble, GoldenSigned)
{
    for (const auto &row : kFromDoubleSigned)
    {
        CheckSigned({std::bit_cast<double>(row.bits), row.status, row.numerator,
                     row.denominator});
    }
}

// An exact conversion converts back to the same double.
TEST(RationalFromDouble, ExactResultsRoundTrip)
{
    for (const auto &row : kFromDoubleUnsigned)
    {
        if (row.status != TIFF_RATIONAL_EXACT)
        {
            continue;
        }
        const double x = std::bit_cast<double>(row.bits);
        SCOPED_TRACE(::testing::Message() << std::hexfloat << x);
        TIFFRational r{};
        double back = 0.0;
        ASSERT_EQ(TIFFRationalFromDouble(x, &r), TIFF_RATIONAL_EXACT);
        EXPECT_EQ(TIFFRationalToDouble(r, &back), TIFF_RATIONAL_EXACT);
        EXPECT_EQ(back, x);
    }
    for (const auto &row : kFromDoubleSigned)
    {
        if (row.status != TIFF_RATIONAL_EXACT)
        {
            continue;
        }
        const double x = std::bit_cast<double>(row.bits);
        SCOPED_TRACE(::testing::Message() << std::hexfloat << x);
        TIFFSRational r{};
        double back = 0.0;
        ASSERT_EQ(TIFFSRationalFromDouble(x, &r), TIFF_RATIONAL_EXACT);
        EXPECT_EQ(TIFFSRationalToDouble(r, &back), TIFF_RATIONAL_EXACT);
        EXPECT_EQ(back, x);
    }
}

/* ---- Reduction --------------------------------------------------------- */

TEST(RationalReduce, Unsigned)
{
    TIFFRational o{42, 42};
    EXPECT_EQ(TIFFRationalReduce({6, 4}, &o), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(o.numerator, 3u);
    EXPECT_EQ(o.denominator, 2u);
    EXPECT_EQ(TIFFRationalReduce({0, 9}, &o), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(o.numerator, 0u);
    EXPECT_EQ(o.denominator, 1u);
    EXPECT_EQ(TIFFRationalReduce({UINT32_MAX, UINT32_MAX}, &o),
              TIFF_RATIONAL_EXACT);
    EXPECT_EQ(o.numerator, 1u);
    EXPECT_EQ(o.denominator, 1u);
    EXPECT_EQ(TIFFRationalReduce({7, 1}, &o), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(o.numerator, 7u);
    EXPECT_EQ(o.denominator, 1u);
    o = {42, 42};
    EXPECT_EQ(TIFFRationalReduce({1, 0}, &o), TIFF_RATIONAL_UNDEFINED);
    EXPECT_EQ(o.numerator, 42u);
    EXPECT_EQ(o.denominator, 42u);
}

TEST(RationalReduce, Signed)
{
    TIFFSRational o{42, 42};
    EXPECT_EQ(TIFFSRationalReduce({6, -4}, &o), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(o.numerator, -3);
    EXPECT_EQ(o.denominator, 2);
    EXPECT_EQ(TIFFSRationalReduce({-6, -4}, &o), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(o.numerator, 3);
    EXPECT_EQ(o.denominator, 2);
    EXPECT_EQ(TIFFSRationalReduce({0, -7}, &o), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(o.numerator, 0);
    EXPECT_EQ(o.denominator, 1);
    EXPECT_EQ(TIFFSRationalReduce({INT32_MIN, INT32_MIN}, &o),
              TIFF_RATIONAL_EXACT);
    EXPECT_EQ(o.numerator, 1);
    EXPECT_EQ(o.denominator, 1);
    EXPECT_EQ(TIFFSRationalReduce({INT32_MIN, 2}, &o), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(o.numerator, -1073741824);
    EXPECT_EQ(o.denominator, 1);
    EXPECT_EQ(TIFFSRationalReduce({INT32_MIN, 1}, &o), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(o.numerator, INT32_MIN);
    EXPECT_EQ(o.denominator, 1);

    // The value 2^31 is outside the range.
    o = {42, 42};
    EXPECT_EQ(TIFFSRationalReduce({INT32_MIN, -1}, &o), TIFF_RATIONAL_RANGE);
    EXPECT_EQ(o.numerator, 42);
    EXPECT_EQ(o.denominator, 42);

    // In range, but the canonical form does not fit: rounded.
    EXPECT_EQ(TIFFSRationalReduce({INT32_MIN, -3}, &o), TIFF_RATIONAL_ROUNDED);
    EXPECT_EQ(o.numerator, 1431655765);
    EXPECT_EQ(o.denominator, 2);
    EXPECT_EQ(TIFFSRationalReduce({1, INT32_MIN}, &o), TIFF_RATIONAL_ROUNDED);
    EXPECT_EQ(o.numerator, -1);
    EXPECT_EQ(o.denominator, 2147483647);

    o = {42, 42};
    EXPECT_EQ(TIFFSRationalReduce({5, 0}, &o), TIFF_RATIONAL_UNDEFINED);
    EXPECT_EQ(o.numerator, 42);
    EXPECT_EQ(o.denominator, 42);
}

TEST(RationalReduce, GoldenSigned)
{
    for (const auto &row : kReduceSigned)
    {
        SCOPED_TRACE(::testing::Message()
                     << row.numerator << "/" << row.denominator);
        TIFFSRational o{42, 42};
        EXPECT_EQ(TIFFSRationalReduce({row.numerator, row.denominator}, &o),
                  row.status);
        if (row.status == TIFF_RATIONAL_RANGE)
        {
            EXPECT_EQ(o.numerator, 42);
            EXPECT_EQ(o.denominator, 42);
            continue;
        }
        EXPECT_EQ(o.numerator, row.result_numerator);
        EXPECT_EQ(o.denominator, row.result_denominator);
    }
}

/* ---- Comparison -------------------------------------------------------- */

TEST(RationalCompare, Unsigned)
{
    int c = 42;
    EXPECT_EQ(TIFFRationalCompare({1, 2}, {2, 4}, &c), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(c, 0);
    EXPECT_EQ(TIFFRationalCompare({1, 3}, {1, 2}, &c), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(c, -1);
    EXPECT_EQ(TIFFRationalCompare({UINT32_MAX, 1}, {UINT32_MAX - 1, 1}, &c),
              TIFF_RATIONAL_EXACT);
    EXPECT_EQ(c, 1);
    // Differ only beyond double precision.
    EXPECT_EQ(TIFFRationalCompare({UINT32_MAX - 1, UINT32_MAX},
                                  {UINT32_MAX - 2, UINT32_MAX - 1}, &c),
              TIFF_RATIONAL_EXACT);
    EXPECT_EQ(c, 1);
    EXPECT_EQ(TIFFRationalCompare({0, 5}, {0, 1}, &c), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(c, 0);
    c = 42;
    EXPECT_EQ(TIFFRationalCompare({1, 0}, {1, 2}, &c), TIFF_RATIONAL_UNDEFINED);
    EXPECT_EQ(TIFFRationalCompare({1, 2}, {0, 0}, &c), TIFF_RATIONAL_UNDEFINED);
    EXPECT_EQ(c, 42);
}

TEST(RationalCompare, Signed)
{
    int c = 42;
    EXPECT_EQ(TIFFSRationalCompare({-1, 2}, {1, -2}, &c), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(c, 0);
    EXPECT_EQ(TIFFSRationalCompare({-1, -2}, {1, 2}, &c), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(c, 0);
    EXPECT_EQ(TIFFSRationalCompare({INT32_MIN, 1}, {INT32_MAX, 1}, &c),
              TIFF_RATIONAL_EXACT);
    EXPECT_EQ(c, -1);
    EXPECT_EQ(TIFFSRationalCompare({INT32_MIN, -1}, {INT32_MAX, 1}, &c),
              TIFF_RATIONAL_EXACT);
    EXPECT_EQ(c, 1);
    EXPECT_EQ(TIFFSRationalCompare({1, INT32_MIN}, {0, 1}, &c),
              TIFF_RATIONAL_EXACT);
    EXPECT_EQ(c, -1);
    EXPECT_EQ(TIFFSRationalCompare({INT32_MIN, INT32_MIN}, {1, 1}, &c),
              TIFF_RATIONAL_EXACT);
    EXPECT_EQ(c, 0);
    EXPECT_EQ(TIFFSRationalCompare({0, -3}, {0, 5}, &c), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(c, 0);
    c = 42;
    EXPECT_EQ(TIFFSRationalCompare({INT32_MIN, 0}, {1, 2}, &c),
              TIFF_RATIONAL_UNDEFINED);
    EXPECT_EQ(TIFFSRationalCompare({1, 2}, {-1, 0}, &c),
              TIFF_RATIONAL_UNDEFINED);
    EXPECT_EQ(c, 42);
}

TEST(RationalCompare, GoldenUnsigned)
{
    for (const auto &row : kCompareUnsigned)
    {
        SCOPED_TRACE(::testing::Message()
                     << row.a_numerator << "/" << row.a_denominator << " vs "
                     << row.b_numerator << "/" << row.b_denominator);
        int c = 42;
        EXPECT_EQ(TIFFRationalCompare({row.a_numerator, row.a_denominator},
                                      {row.b_numerator, row.b_denominator}, &c),
                  row.status);
        EXPECT_EQ(c, row.status == TIFF_RATIONAL_EXACT ? row.result : 42);
    }
}

TEST(RationalCompare, GoldenSigned)
{
    for (const auto &row : kCompareSigned)
    {
        SCOPED_TRACE(::testing::Message()
                     << row.a_numerator << "/" << row.a_denominator << " vs "
                     << row.b_numerator << "/" << row.b_denominator);
        int c = 42;
        EXPECT_EQ(TIFFSRationalCompare({row.a_numerator, row.a_denominator},
                                       {row.b_numerator, row.b_denominator},
                                       &c),
                  row.status);
        EXPECT_EQ(c, row.status == TIFF_RATIONAL_EXACT ? row.result : 42);
    }
}

/* ---- Signed and unsigned conversion ----------------------------------- */

TEST(RationalSignConversion, ToSigned)
{
    TIFFSRational o{42, 42};
    EXPECT_EQ(TIFFRationalToSRational({6, 4}, &o), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(o.numerator, 3);
    EXPECT_EQ(o.denominator, 2);
    EXPECT_EQ(TIFFRationalToSRational({4294967294u, 2}, &o),
              TIFF_RATIONAL_EXACT);
    EXPECT_EQ(o.numerator, INT32_MAX);
    EXPECT_EQ(o.denominator, 1);
    EXPECT_EQ(TIFFRationalToSRational({0, UINT32_MAX}, &o),
              TIFF_RATIONAL_EXACT);
    EXPECT_EQ(o.numerator, 0);
    EXPECT_EQ(o.denominator, 1);
    // Denominator too large: rounded.
    EXPECT_EQ(TIFFRationalToSRational({1, 3000000000u}, &o),
              TIFF_RATIONAL_ROUNDED);
    EXPECT_EQ(o.numerator, 1);
    EXPECT_EQ(o.denominator, INT32_MAX);
    // Numerator too large although the value is in range: rounded. Tie
    // between 1500000000/1 and 1500000001/1: the smaller numerator wins.
    EXPECT_EQ(TIFFRationalToSRational({3000000001u, 2}, &o),
              TIFF_RATIONAL_ROUNDED);
    EXPECT_EQ(o.numerator, 1500000000);
    EXPECT_EQ(o.denominator, 1);
    // Tie between 0/1 and 1/2147483647: the smaller denominator wins.
    EXPECT_EQ(TIFFRationalToSRational({1, 4294967294u}, &o),
              TIFF_RATIONAL_ROUNDED);
    EXPECT_EQ(o.numerator, 0);
    EXPECT_EQ(o.denominator, 1);
    o = {42, 42};
    EXPECT_EQ(TIFFRationalToSRational({2147483648u, 1}, &o),
              TIFF_RATIONAL_RANGE);
    EXPECT_EQ(TIFFRationalToSRational({5, 0}, &o), TIFF_RATIONAL_UNDEFINED);
    EXPECT_EQ(o.numerator, 42);
    EXPECT_EQ(o.denominator, 42);
}

TEST(RationalSignConversion, ToSignedGolden)
{
    for (const auto &row : kToSigned)
    {
        SCOPED_TRACE(::testing::Message()
                     << row.numerator << "/" << row.denominator);
        TIFFSRational o{42, 42};
        EXPECT_EQ(TIFFRationalToSRational({row.numerator, row.denominator}, &o),
                  row.status);
        if (row.status == TIFF_RATIONAL_RANGE)
        {
            EXPECT_EQ(o.numerator, 42);
            EXPECT_EQ(o.denominator, 42);
            continue;
        }
        EXPECT_EQ(o.numerator, row.result_numerator);
        EXPECT_EQ(o.denominator, row.result_denominator);
    }
}

TEST(RationalSignConversion, ToUnsigned)
{
    TIFFRational o{42, 42};
    EXPECT_EQ(TIFFSRationalToRational({-6, -4}, &o), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(o.numerator, 3u);
    EXPECT_EQ(o.denominator, 2u);
    EXPECT_EQ(TIFFSRationalToRational({INT32_MIN, -1}, &o),
              TIFF_RATIONAL_EXACT);
    EXPECT_EQ(o.numerator, 2147483648u);
    EXPECT_EQ(o.denominator, 1u);
    EXPECT_EQ(TIFFSRationalToRational({-1, INT32_MIN}, &o),
              TIFF_RATIONAL_EXACT);
    EXPECT_EQ(o.numerator, 1u);
    EXPECT_EQ(o.denominator, 2147483648u);
    EXPECT_EQ(TIFFSRationalToRational({0, -3}, &o), TIFF_RATIONAL_EXACT);
    EXPECT_EQ(o.numerator, 0u);
    EXPECT_EQ(o.denominator, 1u);
    o = {42, 42};
    EXPECT_EQ(TIFFSRationalToRational({-1, 2}, &o), TIFF_RATIONAL_RANGE);
    EXPECT_EQ(TIFFSRationalToRational({1, -2}, &o), TIFF_RATIONAL_RANGE);
    EXPECT_EQ(TIFFSRationalToRational({1, 0}, &o), TIFF_RATIONAL_UNDEFINED);
    EXPECT_EQ(o.numerator, 42u);
    EXPECT_EQ(o.denominator, 42u);
}

TEST(RationalNullOutput, ReduceCompareAndConvert)
{
    EXPECT_EQ(TIFFRationalReduce({1, 2}, nullptr),
              TIFF_RATIONAL_INVALID_ARGUMENT);
    EXPECT_EQ(TIFFSRationalReduce({1, 2}, nullptr),
              TIFF_RATIONAL_INVALID_ARGUMENT);
    EXPECT_EQ(TIFFRationalCompare({1, 2}, {1, 3}, nullptr),
              TIFF_RATIONAL_INVALID_ARGUMENT);
    EXPECT_EQ(TIFFSRationalCompare({1, 2}, {1, 3}, nullptr),
              TIFF_RATIONAL_INVALID_ARGUMENT);
    EXPECT_EQ(TIFFRationalToSRational({1, 2}, nullptr),
              TIFF_RATIONAL_INVALID_ARGUMENT);
    EXPECT_EQ(TIFFSRationalToRational({1, 2}, nullptr),
              TIFF_RATIONAL_INVALID_ARGUMENT);
    // A NULL output takes precedence over an undefined value.
    EXPECT_EQ(TIFFRationalReduce({1, 0}, nullptr),
              TIFF_RATIONAL_INVALID_ARGUMENT);
    EXPECT_EQ(TIFFSRationalCompare({1, 0}, {1, 0}, nullptr),
              TIFF_RATIONAL_INVALID_ARGUMENT);
}

/* ---- Properties --------------------------------------------------------- */

namespace
{

std::vector<TIFFSRational> SignedSample()
{
    const int32_t special[] = {0,
                               1,
                               2,
                               3,
                               INT32_MAX,
                               INT32_MIN,
                               -1,
                               -2,
                               -3,
                               INT32_MAX - 1,
                               INT32_MIN + 1};
    std::vector<TIFFSRational> v;
    for (int32_t n : special)
    {
        for (int32_t d : special)
        {
            v.push_back({n, d});
        }
    }
    // NOLINTNEXTLINE(bugprone-random-generator-seed): reproducible data
    std::mt19937 rng(1112);
    std::uniform_int_distribution<int32_t> dist(INT32_MIN, INT32_MAX);
    for (int i = 0; i < 100000; i++)
    {
        v.push_back({dist(rng), dist(rng)});
    }
    return v;
}

std::vector<TIFFRational> UnsignedSample()
{
    const uint32_t special[] = {
        0, 1, 2, 3, 2147483647u, 2147483648u, UINT32_MAX, UINT32_MAX - 1};
    std::vector<TIFFRational> v;
    for (uint32_t n : special)
    {
        for (uint32_t d : special)
        {
            v.push_back({n, d});
        }
    }
    // NOLINTNEXTLINE(bugprone-random-generator-seed): reproducible data
    std::mt19937 rng(1113);
    std::uniform_int_distribution<uint32_t> dist(0, UINT32_MAX);
    for (int i = 0; i < 100000; i++)
    {
        v.push_back({dist(rng), dist(rng)});
    }
    return v;
}

bool Canonical(TIFFSRational r)
{
    if (r.denominator <= 0)
    {
        return false;
    }
    const uint64_t n = static_cast<uint64_t>(
        r.numerator < 0 ? -static_cast<int64_t>(r.numerator) : r.numerator);
    return std::gcd(n, static_cast<uint64_t>(r.denominator)) == 1;
}

bool Canonical(TIFFRational r)
{
    return r.denominator != 0 && std::gcd(r.numerator, r.denominator) == 1;
}

} // namespace

TEST(RationalProperties, SignedReduceCompareAndRoundTrip)
{
    for (const auto &r : SignedSample())
    {
        SCOPED_TRACE(::testing::Message()
                     << r.numerator << "/" << r.denominator);
        TIFFSRational red{};
        const TIFFRationalStatus st = TIFFSRationalReduce(r, &red);
        if (r.denominator == 0)
        {
            EXPECT_EQ(st, TIFF_RATIONAL_UNDEFINED);
            continue;
        }
        if (st == TIFF_RATIONAL_RANGE)
        {
            continue; // only INT32_MIN/-1
        }
        EXPECT_TRUE(Canonical(red));
        int c = 42;
        EXPECT_EQ(TIFFSRationalCompare(r, red, &c), TIFF_RATIONAL_EXACT);
        if (st == TIFF_RATIONAL_EXACT)
        {
            EXPECT_EQ(c, 0);
        }
        else
        {
            EXPECT_NE(c, 0);
        }

        // Antisymmetry against a fixed second value.
        const TIFFSRational b{1, 3};
        int ab = 42, ba = 42;
        EXPECT_EQ(TIFFSRationalCompare(r, b, &ab), TIFF_RATIONAL_EXACT);
        EXPECT_EQ(TIFFSRationalCompare(b, r, &ba), TIFF_RATIONAL_EXACT);
        EXPECT_EQ(ab, -ba);

        double x = 0.0;
        if (TIFFSRationalToDouble(r, &x) == TIFF_RATIONAL_EXACT &&
            st == TIFF_RATIONAL_EXACT)
        {
            TIFFSRational back{};
            EXPECT_EQ(TIFFSRationalFromDouble(x, &back), TIFF_RATIONAL_EXACT);
            EXPECT_EQ(back.numerator, red.numerator);
            EXPECT_EQ(back.denominator, red.denominator);
        }
    }
}

TEST(RationalProperties, UnsignedReduceCompareAndConvert)
{
    TIFFRational prev{0, 1};
    for (const auto &r : UnsignedSample())
    {
        SCOPED_TRACE(::testing::Message()
                     << r.numerator << "/" << r.denominator);
        TIFFRational red{};
        const TIFFRationalStatus st = TIFFRationalReduce(r, &red);
        if (r.denominator == 0)
        {
            EXPECT_EQ(st, TIFF_RATIONAL_UNDEFINED);
            continue;
        }
        EXPECT_EQ(st, TIFF_RATIONAL_EXACT);
        EXPECT_TRUE(Canonical(red));
        int c = 42;
        EXPECT_EQ(TIFFRationalCompare(r, red, &c), TIFF_RATIONAL_EXACT);
        EXPECT_EQ(c, 0);

        // Compare agrees with the order of the doubles where they differ.
        double x = 0.0, y = 0.0;
        TIFFRationalToDouble(r, &x);
        TIFFRationalToDouble(prev, &y);
        EXPECT_EQ(TIFFRationalCompare(r, prev, &c), TIFF_RATIONAL_EXACT);
        if (x < y)
        {
            EXPECT_EQ(c, -1);
        }
        else if (x > y)
        {
            EXPECT_EQ(c, 1);
        }
        prev = r;

        // Signed round trip of an exact conversion gives the reduced value.
        TIFFSRational s{};
        if (TIFFRationalToSRational(r, &s) == TIFF_RATIONAL_EXACT)
        {
            TIFFRational back{};
            EXPECT_EQ(TIFFSRationalToRational(s, &back), TIFF_RATIONAL_EXACT);
            EXPECT_EQ(back.numerator, red.numerator);
            EXPECT_EQ(back.denominator, red.denominator);
        }

        if (st == TIFF_RATIONAL_EXACT &&
            TIFFRationalToDouble(r, &x) == TIFF_RATIONAL_EXACT)
        {
            TIFFRational back{};
            EXPECT_EQ(TIFFRationalFromDouble(x, &back), TIFF_RATIONAL_EXACT);
            EXPECT_EQ(back.numerator, red.numerator);
            EXPECT_EQ(back.denominator, red.denominator);
        }
    }
}

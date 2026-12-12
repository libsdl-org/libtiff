// Unit tests for the number parsing functions shared by the command-line
// tools (tools/tiff_tools.c), which replace atoi(), atol() and atof().

#include "tiff_tools.h"
#include <gtest/gtest.h>

#include <cstdint>
#include <limits>

/* ---- TIFFToolsParseInt64 ---------------------------------------------- */

TEST(ToolsParseInt64, AcceptsDecimal)
{
    int64_t v = 0;
    EXPECT_EQ(TIFFToolsParseInt64("42", nullptr, 0, 100, &v), 1);
    EXPECT_EQ(v, 42);
    EXPECT_EQ(TIFFToolsParseInt64("-7", nullptr, -10, 10, &v), 1);
    EXPECT_EQ(v, -7);
    EXPECT_EQ(TIFFToolsParseInt64("+7", nullptr, -10, 10, &v), 1);
    EXPECT_EQ(v, 7);
}

TEST(ToolsParseInt64, AcceptsSurroundingWhiteSpace)
{
    int64_t v = 0;
    EXPECT_EQ(TIFFToolsParseInt64("  12\t", nullptr, 0, 100, &v), 1);
    EXPECT_EQ(v, 12);
}

TEST(ToolsParseInt64, IsDecimalNotOctalOrHex)
{
    // atoi() is decimal, so a leading zero is not octal.
    int64_t v = 0;
    EXPECT_EQ(TIFFToolsParseInt64("010", nullptr, 0, 100, &v), 1);
    EXPECT_EQ(v, 10);
    EXPECT_EQ(TIFFToolsParseInt64("0x10", nullptr, 0, 100, &v), 0);
}

TEST(ToolsParseInt64, RejectsMissingNumber)
{
    int64_t v = 5;
    EXPECT_EQ(TIFFToolsParseInt64("", nullptr, 0, 100, &v), 0);
    EXPECT_EQ(TIFFToolsParseInt64("   ", nullptr, 0, 100, &v), 0);
    EXPECT_EQ(TIFFToolsParseInt64("-", nullptr, -10, 100, &v), 0);
    EXPECT_EQ(TIFFToolsParseInt64("abc", nullptr, 0, 100, &v), 0);
    EXPECT_EQ(TIFFToolsParseInt64(".5", nullptr, 0, 100, &v), 0);
    EXPECT_EQ(v, 5);
}

TEST(ToolsParseInt64, RejectsTrailingCharacters)
{
    int64_t v = 5;
    EXPECT_EQ(TIFFToolsParseInt64("16x", nullptr, 0, 100, &v), 0);
    EXPECT_EQ(TIFFToolsParseInt64("1.5", nullptr, 0, 100, &v), 0);
    EXPECT_EQ(TIFFToolsParseInt64("1 2", nullptr, 0, 100, &v), 0);
    EXPECT_EQ(v, 5);
}

TEST(ToolsParseInt64, RangeIsInclusive)
{
    int64_t v = 0;
    EXPECT_EQ(TIFFToolsParseInt64("1", nullptr, 1, 3, &v), 1);
    EXPECT_EQ(TIFFToolsParseInt64("3", nullptr, 1, 3, &v), 1);
    EXPECT_EQ(TIFFToolsParseInt64("0", nullptr, 1, 3, &v), 0);
    EXPECT_EQ(TIFFToolsParseInt64("4", nullptr, 1, 3, &v), 0);
}

TEST(ToolsParseInt64, RejectsOverflow)
{
    int64_t v = 5;
    const int64_t lo = std::numeric_limits<int64_t>::min();
    const int64_t hi = std::numeric_limits<int64_t>::max();
    EXPECT_EQ(TIFFToolsParseInt64("9223372036854775807", nullptr, lo, hi, &v),
              1);
    EXPECT_EQ(v, hi);
    EXPECT_EQ(TIFFToolsParseInt64("9223372036854775808", nullptr, lo, hi, &v),
              0);
    EXPECT_EQ(TIFFToolsParseInt64("-9223372036854775809", nullptr, lo, hi, &v),
              0);
    EXPECT_EQ(v, hi);
}

TEST(ToolsParseInt64, EndPointerStopsAfterNumber)
{
    const char *str = "90:r";
    const char *end = nullptr;
    int64_t v = 0;
    EXPECT_EQ(TIFFToolsParseInt64(str, &end, 0, 100, &v), 1);
    EXPECT_EQ(v, 90);
    EXPECT_EQ(end, str + 2);
}

TEST(ToolsParseInt64, EndPointerUnchangedOnFailure)
{
    const char *str = "x";
    const char *end = str;
    int64_t v = 5;
    EXPECT_EQ(TIFFToolsParseInt64(str, &end, 0, 100, &v), 0);
    EXPECT_EQ(end, str);
    EXPECT_EQ(TIFFToolsParseInt64("200:x", &end, 0, 100, &v), 0);
    EXPECT_EQ(end, str);
    EXPECT_EQ(v, 5);
}

TEST(ToolsParseInt64, RejectsNullArguments)
{
    int64_t v = 0;
    EXPECT_EQ(TIFFToolsParseInt64(nullptr, nullptr, 0, 1, &v), 0);
    EXPECT_EQ(TIFFToolsParseInt64("1", nullptr, 0, 1, nullptr), 0);
}

/* ---- TIFFToolsParseUInt64 --------------------------------------------- */

TEST(ToolsParseUInt64, AcceptsFullRange)
{
    uint64_t v = 0;
    const uint64_t hi = std::numeric_limits<uint64_t>::max();
    EXPECT_EQ(TIFFToolsParseUInt64("18446744073709551615", nullptr, 0, hi, &v),
              1);
    EXPECT_EQ(v, hi);
    EXPECT_EQ(TIFFToolsParseUInt64("+3", nullptr, 0, hi, &v), 1);
    EXPECT_EQ(v, 3u);
}

TEST(ToolsParseUInt64, RejectsNegativeAndOverflow)
{
    // strtoull() would negate "-1" to the largest value.
    uint64_t v = 5;
    const uint64_t hi = std::numeric_limits<uint64_t>::max();
    EXPECT_EQ(TIFFToolsParseUInt64("-1", nullptr, 0, hi, &v), 0);
    EXPECT_EQ(TIFFToolsParseUInt64(" -1", nullptr, 0, hi, &v), 0);
    EXPECT_EQ(TIFFToolsParseUInt64("18446744073709551616", nullptr, 0, hi, &v),
              0);
    EXPECT_EQ(TIFFToolsParseUInt64("7", nullptr, 8, hi, &v), 0);
    EXPECT_EQ(v, 5u);
}

/* ---- Narrower integer types ------------------------------------------- */

TEST(ToolsParseNarrow, Int)
{
    int v = 0;
    EXPECT_EQ(TIFFToolsParseInt("-3", nullptr, -5, 5, &v), 1);
    EXPECT_EQ(v, -3);
    // atoi() would overflow, which is undefined.
    EXPECT_EQ(TIFFToolsParseInt("2147483648", nullptr,
                                std::numeric_limits<int>::min(),
                                std::numeric_limits<int>::max(), &v),
              0);
    EXPECT_EQ(TIFFToolsParseInt("1", nullptr, 0, 1, nullptr), 0);
}

TEST(ToolsParseNarrow, UInt16)
{
    uint16_t v = 0;
    EXPECT_EQ(TIFFToolsParseUInt16("65535", nullptr, 0, 65535, &v), 1);
    EXPECT_EQ(v, 65535);
    // (uint16_t)atoi() would wrap these.
    EXPECT_EQ(TIFFToolsParseUInt16("65536", nullptr, 0, 65535, &v), 0);
    EXPECT_EQ(TIFFToolsParseUInt16("-1", nullptr, 0, 65535, &v), 0);
    EXPECT_EQ(v, 65535);
    EXPECT_EQ(TIFFToolsParseUInt16("1", nullptr, 0, 1, nullptr), 0);
}

TEST(ToolsParseNarrow, UInt32)
{
    uint32_t v = 0;
    const uint32_t hi = std::numeric_limits<uint32_t>::max();
    EXPECT_EQ(TIFFToolsParseUInt32("4294967295", nullptr, 0, hi, &v), 1);
    EXPECT_EQ(v, hi);
    EXPECT_EQ(TIFFToolsParseUInt32("4294967296", nullptr, 0, hi, &v), 0);
    EXPECT_EQ(TIFFToolsParseUInt32("-1", nullptr, 0, hi, &v), 0);
    EXPECT_EQ(v, hi);
    EXPECT_EQ(TIFFToolsParseUInt32("1", nullptr, 0, 1, nullptr), 0);
}

/* ---- TIFFToolsParseDouble and TIFFToolsParseFloat --------------------- */

TEST(ToolsParseDouble, AcceptsDecimalAndExponent)
{
    double v = 0;
    EXPECT_EQ(TIFFToolsParseDouble("2.5", nullptr, 0, 10, &v), 1);
    EXPECT_DOUBLE_EQ(v, 2.5);
    EXPECT_EQ(TIFFToolsParseDouble("-.5", nullptr, -1, 1, &v), 1);
    EXPECT_DOUBLE_EQ(v, -0.5);
    EXPECT_EQ(TIFFToolsParseDouble(" 1e2 ", nullptr, 0, 1000, &v), 1);
    EXPECT_DOUBLE_EQ(v, 100.0);
}

TEST(ToolsParseDouble, RejectsNonFiniteAndOverflow)
{
    double v = 5;
    const double hi = std::numeric_limits<double>::max();
    EXPECT_EQ(TIFFToolsParseDouble("inf", nullptr, -hi, hi, &v), 0);
    EXPECT_EQ(TIFFToolsParseDouble("nan", nullptr, -hi, hi, &v), 0);
    EXPECT_EQ(TIFFToolsParseDouble("1e999", nullptr, -hi, hi, &v), 0);
    EXPECT_EQ(TIFFToolsParseDouble("-1e999", nullptr, -hi, hi, &v), 0);
    EXPECT_DOUBLE_EQ(v, 5.0);
}

TEST(ToolsParseDouble, RejectsMissingNumberAndTrailingCharacters)
{
    double v = 5;
    EXPECT_EQ(TIFFToolsParseDouble("", nullptr, 0, 10, &v), 0);
    EXPECT_EQ(TIFFToolsParseDouble(".", nullptr, 0, 10, &v), 0);
    EXPECT_EQ(TIFFToolsParseDouble("2.5in", nullptr, 0, 10, &v), 0);
    EXPECT_EQ(TIFFToolsParseDouble("11", nullptr, 0, 10, &v), 0);
    EXPECT_DOUBLE_EQ(v, 5.0);
}

TEST(ToolsParseDouble, EndPointerStopsAfterNumber)
{
    const char *str = "8.5x11";
    const char *end = nullptr;
    double v = 0;
    EXPECT_EQ(TIFFToolsParseDouble(str, &end, 0, 100, &v), 1);
    EXPECT_DOUBLE_EQ(v, 8.5);
    EXPECT_EQ(end, str + 3);
}

TEST(ToolsParseDouble, Float)
{
    float v = 0;
    EXPECT_EQ(TIFFToolsParseFloat("0.25", nullptr, 0, 1, &v), 1);
    EXPECT_FLOAT_EQ(v, 0.25f);
    EXPECT_EQ(TIFFToolsParseFloat("2", nullptr, 0, 1, &v), 0);
    EXPECT_FLOAT_EQ(v, 0.25f);
    EXPECT_EQ(TIFFToolsParseFloat("1", nullptr, 0, 1, nullptr), 0);
}

/* ---- Suboptions ------------------------------------------------------ */

TEST(ToolsParseSubopt, EndsAtColonOrEnd)
{
    int q = 0;
    EXPECT_EQ(TIFFToolsParseSuboptInt("90:r", 0, 100, &q), 1);
    EXPECT_EQ(q, 90);
    EXPECT_EQ(TIFFToolsParseSuboptInt("75", 0, 100, &q), 1);
    EXPECT_EQ(q, 75);
    uint16_t p = 0;
    EXPECT_EQ(TIFFToolsParseSuboptUInt16("2", 0, 3, &p), 1);
    EXPECT_EQ(p, 2);
    double d = 0;
    EXPECT_EQ(TIFFToolsParseSuboptDouble("0.5:x", 0, 1, &d), 1);
    EXPECT_DOUBLE_EQ(d, 0.5);
}

TEST(ToolsParseSubopt, RejectsOtherFollowingCharacters)
{
    int q = 7;
    EXPECT_EQ(TIFFToolsParseSuboptInt("9o", 0, 100, &q), 0);
    EXPECT_EQ(TIFFToolsParseSuboptInt("90 :r", 0, 100, &q), 0);
    EXPECT_EQ(TIFFToolsParseSuboptInt("", 0, 100, &q), 0);
    EXPECT_EQ(TIFFToolsParseSuboptInt("101", 0, 100, &q), 0);
    EXPECT_EQ(q, 7);
    uint16_t p = 7;
    EXPECT_EQ(TIFFToolsParseSuboptUInt16("x2", 0, 3, &p), 0);
    EXPECT_EQ(TIFFToolsParseSuboptUInt16("4", 0, 3, &p), 0);
    EXPECT_EQ(p, 7);
    double d = 7;
    EXPECT_EQ(TIFFToolsParseSuboptDouble("0.5x", 0, 1, &d), 0);
    EXPECT_DOUBLE_EQ(d, 7.0);
    EXPECT_EQ(TIFFToolsParseSuboptInt("1", 0, 1, nullptr), 0);
    EXPECT_EQ(TIFFToolsParseSuboptUInt16("1", 0, 1, nullptr), 0);
    EXPECT_EQ(TIFFToolsParseSuboptDouble("1", 0, 1, nullptr), 0);
}

/* ---- TIFFToolsParseRowsPerStrip --------------------------------------- */

TEST(ToolsParseRowsPerStrip, AcceptsCountsAndMinusOne)
{
    uint32_t v = 0;
    EXPECT_EQ(TIFFToolsParseRowsPerStrip("0", &v), 1);
    EXPECT_EQ(v, 0u);
    EXPECT_EQ(TIFFToolsParseRowsPerStrip("16", &v), 1);
    EXPECT_EQ(v, 16u);
    EXPECT_EQ(TIFFToolsParseRowsPerStrip("4294967295", &v), 1);
    EXPECT_EQ(v, 4294967295u);
    // -1 is documented as "the whole image in one strip".
    EXPECT_EQ(TIFFToolsParseRowsPerStrip("-1", &v), 1);
    EXPECT_EQ(v, static_cast<uint32_t>(-1));
}

TEST(ToolsParseRowsPerStrip, RejectsOtherValues)
{
    uint32_t v = 7;
    EXPECT_EQ(TIFFToolsParseRowsPerStrip("-2", &v), 0);
    EXPECT_EQ(TIFFToolsParseRowsPerStrip("4294967296", &v), 0);
    EXPECT_EQ(TIFFToolsParseRowsPerStrip("abc", &v), 0);
    EXPECT_EQ(TIFFToolsParseRowsPerStrip("8:", &v), 0);
    EXPECT_EQ(v, 7u);
    EXPECT_EQ(TIFFToolsParseRowsPerStrip("8", nullptr), 0);
}

// Unit tests for the byte-order swapping and bit reversal helpers in
// tif_swab.c.  These are characterization tests of existing behaviour.

#include "tiffio.h"
#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <vector>

namespace
{

// Reference bit reversal of a single byte, computed bit by bit.
uint8_t ManualReverse(uint8_t v)
{
    uint8_t r = 0;
    for (int i = 0; i < 8; i++)
    {
        r = static_cast<uint8_t>((r << 1) | ((v >> i) & 1));
    }
    return r;
}

} // namespace

/* ---- Scalar swaps ---------------------------------------------------- */

TEST(Swab, ShortKnownValues)
{
    uint16_t v = 0x1234;
    TIFFSwabShort(&v);
    EXPECT_EQ(v, 0x3412);

    v = 0x00FF;
    TIFFSwabShort(&v);
    EXPECT_EQ(v, 0xFF00);

    v = 0x0000;
    TIFFSwabShort(&v);
    EXPECT_EQ(v, 0x0000);
}

TEST(Swab, ShortIsInvolution)
{
    // Asymmetric samples: both bytes differ, so a single swap is observable.
    const uint16_t samples[] = {0x1234, 0x00FF, 0x8001, 0xABCD};
    for (uint16_t x : samples)
    {
        uint16_t once = x;
        TIFFSwabShort(&once);
        EXPECT_NE(once, x);

        uint16_t twice = once;
        TIFFSwabShort(&twice);
        EXPECT_EQ(twice, x);
    }

    // Stepping by 0x0107 covers many values with differing bytes.
    for (uint32_t x = 0; x <= 0xFFFF; x += 0x0107)
    {
        uint16_t v = static_cast<uint16_t>(x);
        TIFFSwabShort(&v);
        TIFFSwabShort(&v);
        EXPECT_EQ(v, static_cast<uint16_t>(x));
    }
}

TEST(Swab, LongKnownValues)
{
    uint32_t v = 0x12345678u;
    TIFFSwabLong(&v);
    EXPECT_EQ(v, 0x78563412u);

    v = 0xFF000000u;
    TIFFSwabLong(&v);
    EXPECT_EQ(v, 0x000000FFu);

    v = 0x00000001u;
    TIFFSwabLong(&v);
    EXPECT_EQ(v, 0x01000000u);
}

TEST(Swab, LongIsInvolution)
{
    const uint32_t samples[] = {0u, 1u, 0xDEADBEEFu, 0x80000000u, 0xFFFFFFFFu};
    for (uint32_t x : samples)
    {
        uint32_t v = x;
        TIFFSwabLong(&v);
        TIFFSwabLong(&v);
        EXPECT_EQ(v, x);
    }
}

TEST(Swab, Long8KnownValues)
{
    uint64_t v = 0x0102030405060708ull;
    TIFFSwabLong8(&v);
    EXPECT_EQ(v, 0x0807060504030201ull);

    v = 0xFF00000000000000ull;
    TIFFSwabLong8(&v);
    EXPECT_EQ(v, 0x00000000000000FFull);
}

TEST(Swab, Long8IsInvolution)
{
    const uint64_t samples[] = {0ull, 1ull, 0x0123456789ABCDEFull,
                                0x8000000000000000ull, ~0ull};
    for (uint64_t x : samples)
    {
        uint64_t v = x;
        TIFFSwabLong8(&v);
        TIFFSwabLong8(&v);
        EXPECT_EQ(v, x);
    }
}

TEST(Swab, FloatBitPatterns)
{
    // 1.0f is 0x3F800000; byte-swapped it is 0x0000803F.
    float f = 1.0f;
    TIFFSwabFloat(&f);
    uint32_t bits;
    std::memcpy(&bits, &f, sizeof(bits));
    EXPECT_EQ(bits, 0x0000803Fu);

    // Swapping twice restores the original value.
    TIFFSwabFloat(&f);
    uint32_t fbits;
    std::memcpy(&fbits, &f, sizeof(fbits));
    EXPECT_EQ(fbits, 0x3F800000u);
}

TEST(Swab, FloatIsInvolution)
{
    const uint32_t patterns[] = {0x00000000u, 0x3F800000u, 0xC0490FDBu,
                                 0x7F800000u};
    for (uint32_t p : patterns)
    {
        float f;
        std::memcpy(&f, &p, sizeof(f));
        TIFFSwabFloat(&f);
        TIFFSwabFloat(&f);
        uint32_t out;
        std::memcpy(&out, &f, sizeof(out));
        EXPECT_EQ(out, p);
    }
}

TEST(Swab, DoubleBitPatterns)
{
    // 1.0 is 0x3FF0000000000000; byte-swapped it is 0x000000000000F03F.
    double d = 1.0;
    TIFFSwabDouble(&d);
    uint64_t bits;
    std::memcpy(&bits, &d, sizeof(bits));
    EXPECT_EQ(bits, 0x000000000000F03Full);

    TIFFSwabDouble(&d);
    uint64_t dbits;
    std::memcpy(&dbits, &d, sizeof(dbits));
    EXPECT_EQ(dbits, 0x3FF0000000000000ull);
}

TEST(Swab, DoubleIsInvolution)
{
    const uint64_t patterns[] = {0ull, 0x3FF0000000000000ull,
                                 0x400921FB54442D18ull, 0x7FF0000000000000ull};
    for (uint64_t p : patterns)
    {
        double d;
        std::memcpy(&d, &p, sizeof(d));
        TIFFSwabDouble(&d);
        TIFFSwabDouble(&d);
        uint64_t out;
        std::memcpy(&out, &d, sizeof(out));
        EXPECT_EQ(out, p);
    }
}

/* ---- Array swaps ----------------------------------------------------- */

TEST(SwabArray, ShortLengthZeroIsNoOp)
{
    uint16_t v[2] = {0x1234, 0xABCD};
    TIFFSwabArrayOfShort(v, 0);
    EXPECT_EQ(v[0], 0x1234);
    EXPECT_EQ(v[1], 0xABCD);
}

TEST(SwabArray, ShortLengthOne)
{
    uint16_t v[2] = {0x1234, 0xABCD};
    TIFFSwabArrayOfShort(v, 1);
    EXPECT_EQ(v[0], 0x3412);
    EXPECT_EQ(v[1], 0xABCD);
}

TEST(SwabArray, ShortMultipleElements)
{
    uint16_t v[3] = {0x0102, 0x0304, 0xFF00};
    TIFFSwabArrayOfShort(v, 3);
    EXPECT_EQ(v[0], 0x0201);
    EXPECT_EQ(v[1], 0x0403);
    EXPECT_EQ(v[2], 0x00FF);
}

TEST(SwabArray, LongLengthZeroIsNoOp)
{
    uint32_t v[2] = {0x12345678u, 0xAABBCCDDu};
    TIFFSwabArrayOfLong(v, 0);
    EXPECT_EQ(v[0], 0x12345678u);
    EXPECT_EQ(v[1], 0xAABBCCDDu);
}

TEST(SwabArray, LongLengthOne)
{
    uint32_t v[2] = {0x12345678u, 0xAABBCCDDu};
    TIFFSwabArrayOfLong(v, 1);
    EXPECT_EQ(v[0], 0x78563412u);
    EXPECT_EQ(v[1], 0xAABBCCDDu);
}

TEST(SwabArray, LongMultipleElements)
{
    uint32_t v[2] = {0x00000001u, 0xFF000000u};
    TIFFSwabArrayOfLong(v, 2);
    EXPECT_EQ(v[0], 0x01000000u);
    EXPECT_EQ(v[1], 0x000000FFu);
}

TEST(SwabArray, Long8LengthZeroIsNoOp)
{
    uint64_t v[1] = {0x0102030405060708ull};
    TIFFSwabArrayOfLong8(v, 0);
    EXPECT_EQ(v[0], 0x0102030405060708ull);
}

TEST(SwabArray, Long8LengthOne)
{
    uint64_t v[1] = {0x0102030405060708ull};
    TIFFSwabArrayOfLong8(v, 1);
    EXPECT_EQ(v[0], 0x0807060504030201ull);
}

TEST(SwabArray, Long8MultipleElements)
{
    uint64_t v[2] = {0x0102030405060708ull, 0xFF00000000000000ull};
    TIFFSwabArrayOfLong8(v, 2);
    EXPECT_EQ(v[0], 0x0807060504030201ull);
    EXPECT_EQ(v[1], 0x00000000000000FFull);
}

TEST(SwabArray, DoubleLengthZeroIsNoOp)
{
    double v[1] = {1.0};
    TIFFSwabArrayOfDouble(v, 0);
    EXPECT_EQ(v[0], 1.0);
}

TEST(SwabArray, DoubleLengthOne)
{
    double v[1] = {1.0};
    TIFFSwabArrayOfDouble(v, 1);
    uint64_t bits;
    std::memcpy(&bits, &v[0], sizeof(bits));
    EXPECT_EQ(bits, 0x000000000000F03Full);
}

TEST(SwabArray, DoubleArrayMatchesScalar)
{
    const double src[3] = {1.0, -2.5, 1.0e300};
    double arr[3];
    std::memcpy(arr, src, sizeof(arr));
    TIFFSwabArrayOfDouble(arr, 3);
    for (int i = 0; i < 3; i++)
    {
        double s = src[i];
        TIFFSwabDouble(&s);
        uint64_t a, b;
        std::memcpy(&a, &arr[i], sizeof(a));
        std::memcpy(&b, &s, sizeof(b));
        EXPECT_EQ(a, b);
    }
}

/* ---- Bit reversal ---------------------------------------------------- */

TEST(ReverseBits, KnownSingleBytes)
{
    uint8_t b = 0x01;
    TIFFReverseBits(&b, 1);
    EXPECT_EQ(b, 0x80);

    b = 0xFF;
    TIFFReverseBits(&b, 1);
    EXPECT_EQ(b, 0xFF);

    b = 0x00;
    TIFFReverseBits(&b, 1);
    EXPECT_EQ(b, 0x00);

    b = 0xF0;
    TIFFReverseBits(&b, 1);
    EXPECT_EQ(b, 0x0F);
}

TEST(ReverseBits, MultiByteBuffer)
{
    std::vector<uint8_t> buf = {0x01, 0x80, 0xFF, 0x00, 0x0F, 0x12};
    TIFFReverseBits(buf.data(), static_cast<tmsize_t>(buf.size()));
    const std::vector<uint8_t> expected = {0x80, 0x01, 0xFF, 0x00, 0xF0, 0x48};
    EXPECT_EQ(buf, expected);
}

TEST(ReverseBits, LongBufferCrossesUnrolledBlock)
{
    // More than 8 bytes exercises the unrolled loop and the tail loop.
    std::vector<uint8_t> buf(11);
    for (size_t i = 0; i < buf.size(); i++)
    {
        buf[i] = static_cast<uint8_t>(i * 37 + 1);
    }
    std::vector<uint8_t> expected(buf.size());
    for (size_t i = 0; i < buf.size(); i++)
    {
        expected[i] = ManualReverse(buf[i]);
    }
    TIFFReverseBits(buf.data(), static_cast<tmsize_t>(buf.size()));
    EXPECT_EQ(buf, expected);
}

TEST(ReverseBits, IsInvolution)
{
    std::vector<uint8_t> buf(20);
    for (size_t i = 0; i < buf.size(); i++)
    {
        buf[i] = static_cast<uint8_t>(i * 13 + 5);
    }
    const std::vector<uint8_t> original = buf;
    TIFFReverseBits(buf.data(), static_cast<tmsize_t>(buf.size()));
    TIFFReverseBits(buf.data(), static_cast<tmsize_t>(buf.size()));
    EXPECT_EQ(buf, original);
}

TEST(ReverseBits, BitRevTableMatchesManualReversal)
{
    const unsigned char *table = TIFFGetBitRevTable(1);
    ASSERT_NE(table, nullptr);
    for (int i = 0; i < 256; i++)
    {
        EXPECT_EQ(table[i], ManualReverse(static_cast<uint8_t>(i)))
            << "entry " << i;
    }
}

TEST(ReverseBits, NoBitRevTableIsIdentity)
{
    const unsigned char *table = TIFFGetBitRevTable(0);
    ASSERT_NE(table, nullptr);
    for (int i = 0; i < 256; i++)
    {
        EXPECT_EQ(table[i], static_cast<unsigned char>(i)) << "entry " << i;
    }
}

#include "tiffio.h"
#include "tiffiop.h"
#include <gtest/gtest.h>

TEST(Sanity, PublicApiLinks) { ASSERT_NE(TIFFGetVersion(), nullptr); }

TEST(Sanity, InternalSymbolLinks)
{
    // Non-static internal function, hidden from the shared library.
    EXPECT_EQ(_TIFFMultiply32(nullptr, 6, 7, "test"), 42u);
    EXPECT_EQ(_TIFFMultiply32(nullptr, 0xFFFFFFFFu, 2, "test"), 0u);
}

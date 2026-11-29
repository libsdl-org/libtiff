// Unit tests for the private hash set in tif_hash_set.c.  These are
// characterization tests of existing behaviour, pinned against the contracts
// documented in tif_hash_set.h.
//
// TIFFHashSetClear, TIFFHashSetForeach and TIFFHashSetRemoveDeferRehash are
// declared under "#ifdef notused" and are not compiled into the library, so
// they cannot be tested here.

#include "tif_hash_set.h"
#include <gtest/gtest.h>

#include <cstdlib>

namespace
{

// Counters for the disposer so ownership transfers can be observed.
int g_freeCount = 0;
void *g_lastFreed = nullptr;

void ResetFreeTracking()
{
    g_freeCount = 0;
    g_lastFreed = nullptr;
}

unsigned long HashInt(const void *elt)
{
    return static_cast<unsigned long>(*static_cast<const int *>(elt));
}

bool EqualInt(const void *a, const void *b)
{
    return *static_cast<const int *>(a) == *static_cast<const int *>(b);
}

void FreeInt(struct tiff *tif, void *elt)
{
    (void)tif;
    g_freeCount++;
    g_lastFreed = elt;
    free(elt);
}

int *NewInt(int v)
{
    int *p = static_cast<int *>(malloc(sizeof(int)));
    *p = v;
    return p;
}

// Disposer that only counts, for stack-allocated or static payloads.
void CountOnly(struct tiff *tif, void *elt)
{
    (void)tif;
    g_freeCount++;
    g_lastFreed = elt;
}

} // namespace

/* ---- Pointer-identity set (NULL hooks) ------------------------------- */

TEST(HashSet, NewWithNullHooksIsEmpty)
{
    TIFFHashSet *set = TIFFHashSetNew(nullptr, nullptr, nullptr, nullptr);
    ASSERT_NE(set, nullptr);
    EXPECT_EQ(TIFFHashSetSize(set), 0);
    TIFFHashSetDestroy(set);
}

TEST(HashSet, DestroyNullIsAccepted) { TIFFHashSetDestroy(nullptr); }

TEST(HashSet, PointerIdentitySemantics)
{
    TIFFHashSet *set = TIFFHashSetNew(nullptr, nullptr, nullptr, nullptr);
    ASSERT_NE(set, nullptr);

    // Two distinct objects with equal contents are distinct elements.
    int a = 7;
    int b = 7;
    EXPECT_TRUE(TIFFHashSetInsert(set, &a));
    EXPECT_TRUE(TIFFHashSetInsert(set, &b));
    EXPECT_EQ(TIFFHashSetSize(set), 2);

    EXPECT_EQ(TIFFHashSetLookup(set, &a), &a);
    EXPECT_EQ(TIFFHashSetLookup(set, &b), &b);

    int c = 7;
    EXPECT_EQ(TIFFHashSetLookup(set, &c), nullptr);

    // Reinserting the same pointer replaces it: still true, size unchanged.
    EXPECT_TRUE(TIFFHashSetInsert(set, &a));
    EXPECT_EQ(TIFFHashSetSize(set), 2);

    EXPECT_TRUE(TIFFHashSetRemove(set, &a));
    EXPECT_EQ(TIFFHashSetSize(set), 1);
    EXPECT_EQ(TIFFHashSetLookup(set, &a), nullptr);
    EXPECT_EQ(TIFFHashSetLookup(set, &b), &b);

    TIFFHashSetDestroy(set);
}

/* ---- Insert / Lookup / Remove / Size contracts ----------------------- */

TEST(HashSet, LookupOnEmptySetReturnsNull)
{
    TIFFHashSet *set = TIFFHashSetNew(nullptr, HashInt, EqualInt, nullptr);
    ASSERT_NE(set, nullptr);
    int key = 1;
    EXPECT_EQ(TIFFHashSetLookup(set, &key), nullptr);
    TIFFHashSetDestroy(set);
}

TEST(HashSet, RemoveAbsentReturnsFalse)
{
    TIFFHashSet *set = TIFFHashSetNew(nullptr, HashInt, EqualInt, nullptr);
    ASSERT_NE(set, nullptr);
    int key = 1;
    EXPECT_FALSE(TIFFHashSetRemove(set, &key));
    EXPECT_EQ(TIFFHashSetSize(set), 0);

    int stored = 2;
    ASSERT_TRUE(TIFFHashSetInsert(set, &stored));
    EXPECT_FALSE(TIFFHashSetRemove(set, &key));
    EXPECT_EQ(TIFFHashSetSize(set), 1);
    TIFFHashSetDestroy(set);
}

TEST(HashSet, LookupFindsByKeyAndReturnsStoredPointer)
{
    TIFFHashSet *set = TIFFHashSetNew(nullptr, HashInt, EqualInt, nullptr);
    ASSERT_NE(set, nullptr);

    int stored = 42;
    ASSERT_TRUE(TIFFHashSetInsert(set, &stored));

    int key = 42;
    EXPECT_EQ(TIFFHashSetLookup(set, &key), &stored);
    int other = 43;
    EXPECT_EQ(TIFFHashSetLookup(set, &other), nullptr);

    TIFFHashSetDestroy(set);
}

TEST(HashSet, InsertEqualElementReplacesWithoutDisposer)
{
    TIFFHashSet *set = TIFFHashSetNew(nullptr, HashInt, EqualInt, nullptr);
    ASSERT_NE(set, nullptr);

    int first = 5;
    int second = 5;
    EXPECT_TRUE(TIFFHashSetInsert(set, &first));
    EXPECT_EQ(TIFFHashSetSize(set), 1);
    EXPECT_TRUE(TIFFHashSetInsert(set, &second));
    EXPECT_EQ(TIFFHashSetSize(set), 1);

    // The stored pointer is now the replacement.
    int key = 5;
    EXPECT_EQ(TIFFHashSetLookup(set, &key), &second);

    TIFFHashSetDestroy(set);
}

TEST(HashSet, InsertEqualElementDisposesPreviousWithDisposer)
{
    ResetFreeTracking();
    TIFFHashSet *set = TIFFHashSetNew(nullptr, HashInt, EqualInt, FreeInt);
    ASSERT_NE(set, nullptr);

    int *first = NewInt(5);
    int *second = NewInt(5);
    EXPECT_TRUE(TIFFHashSetInsert(set, first));
    EXPECT_EQ(g_freeCount, 0);

    EXPECT_TRUE(TIFFHashSetInsert(set, second));
    EXPECT_EQ(g_freeCount, 1);
    EXPECT_EQ(g_lastFreed, first);
    EXPECT_EQ(TIFFHashSetSize(set), 1);
    EXPECT_EQ(TIFFHashSetLookup(set, second), second);

    TIFFHashSetDestroy(set);
    EXPECT_EQ(g_freeCount, 2);
    EXPECT_EQ(g_lastFreed, second);
}

TEST(HashSet, RemoveDisposesMatchingElement)
{
    ResetFreeTracking();
    TIFFHashSet *set = TIFFHashSetNew(nullptr, HashInt, EqualInt, FreeInt);
    ASSERT_NE(set, nullptr);

    int *elt = NewInt(9);
    ASSERT_TRUE(TIFFHashSetInsert(set, elt));

    // Use a separate stack key so the removal key does not alias freed memory.
    int key = 9;
    EXPECT_TRUE(TIFFHashSetRemove(set, &key));
    EXPECT_EQ(g_freeCount, 1);
    EXPECT_EQ(g_lastFreed, elt);
    EXPECT_EQ(TIFFHashSetSize(set), 0);
    EXPECT_EQ(TIFFHashSetLookup(set, &key), nullptr);

    // Removing again finds nothing and disposes nothing.
    EXPECT_FALSE(TIFFHashSetRemove(set, &key));
    EXPECT_EQ(g_freeCount, 1);

    TIFFHashSetDestroy(set);
}

TEST(HashSet, DestroyWithoutDisposerLeavesElementsCallerOwned)
{
    ResetFreeTracking();
    TIFFHashSet *set = TIFFHashSetNew(nullptr, HashInt, EqualInt, nullptr);
    ASSERT_NE(set, nullptr);
    int a = 1;
    int b = 2;
    ASSERT_TRUE(TIFFHashSetInsert(set, &a));
    ASSERT_TRUE(TIFFHashSetInsert(set, &b));
    TIFFHashSetDestroy(set);
    EXPECT_EQ(g_freeCount, 0);
}

TEST(HashSet, DestroyDisposesEveryLiveElementOnce)
{
    ResetFreeTracking();
    TIFFHashSet *set = TIFFHashSetNew(nullptr, HashInt, EqualInt, CountOnly);
    ASSERT_NE(set, nullptr);
    int vals[10];
    for (int i = 0; i < 10; i++)
    {
        vals[i] = i;
        ASSERT_TRUE(TIFFHashSetInsert(set, &vals[i]));
    }
    EXPECT_EQ(TIFFHashSetSize(set), 10);
    TIFFHashSetDestroy(set);
    EXPECT_EQ(g_freeCount, 10);
}

TEST(HashSet, SizeTracksInsertsAndRemoves)
{
    TIFFHashSet *set = TIFFHashSetNew(nullptr, HashInt, EqualInt, nullptr);
    ASSERT_NE(set, nullptr);
    int vals[5] = {10, 20, 30, 40, 50};
    for (int i = 0; i < 5; i++)
    {
        EXPECT_EQ(TIFFHashSetSize(set), i);
        ASSERT_TRUE(TIFFHashSetInsert(set, &vals[i]));
    }
    EXPECT_EQ(TIFFHashSetSize(set), 5);
    for (int i = 0; i < 5; i++)
    {
        ASSERT_TRUE(TIFFHashSetRemove(set, &vals[i]));
        EXPECT_EQ(TIFFHashSetSize(set), 4 - i);
    }
    TIFFHashSetDestroy(set);
}

/* ---- Growth and shrink ------------------------------------------------ */

TEST(HashSet, GrowthInsertRemoveHalfAndDestroy)
{
    ResetFreeTracking();
    const int N = 1000;
    TIFFHashSet *set = TIFFHashSetNew(nullptr, HashInt, EqualInt, FreeInt);
    ASSERT_NE(set, nullptr);

    // Far beyond the initial bucket count, forcing several rehashes.
    for (int i = 0; i < N; i++)
    {
        ASSERT_TRUE(TIFFHashSetInsert(set, NewInt(i)));
    }
    EXPECT_EQ(TIFFHashSetSize(set), N);
    EXPECT_EQ(g_freeCount, 0);

    for (int i = 0; i < N; i++)
    {
        int key = i;
        int *found = static_cast<int *>(TIFFHashSetLookup(set, &key));
        ASSERT_NE(found, nullptr) << "missing " << i;
        EXPECT_EQ(*found, i);
    }
    int missing = N;
    EXPECT_EQ(TIFFHashSetLookup(set, &missing), nullptr);

    // Remove the even values (may trigger shrink rehashes).
    for (int i = 0; i < N; i += 2)
    {
        int key = i;
        ASSERT_TRUE(TIFFHashSetRemove(set, &key)) << "remove " << i;
    }
    EXPECT_EQ(TIFFHashSetSize(set), N / 2);
    EXPECT_EQ(g_freeCount, N / 2);

    for (int i = 0; i < N; i++)
    {
        int key = i;
        int *found = static_cast<int *>(TIFFHashSetLookup(set, &key));
        if (i % 2 == 0)
        {
            EXPECT_EQ(found, nullptr) << "unexpected " << i;
        }
        else
        {
            ASSERT_NE(found, nullptr) << "missing " << i;
            EXPECT_EQ(*found, i);
        }
    }

    TIFFHashSetDestroy(set);
    EXPECT_EQ(g_freeCount, N);
}

TEST(HashSet, ReinsertAfterRemovalReusesRecycledNodes)
{
    TIFFHashSet *set = TIFFHashSetNew(nullptr, HashInt, EqualInt, nullptr);
    ASSERT_NE(set, nullptr);
    int vals[20];
    for (int round = 0; round < 3; round++)
    {
        for (int i = 0; i < 20; i++)
        {
            vals[i] = i;
            ASSERT_TRUE(TIFFHashSetInsert(set, &vals[i]));
        }
        EXPECT_EQ(TIFFHashSetSize(set), 20);
        for (int i = 0; i < 20; i++)
        {
            ASSERT_TRUE(TIFFHashSetRemove(set, &vals[i]));
        }
        EXPECT_EQ(TIFFHashSetSize(set), 0);
    }
    TIFFHashSetDestroy(set);
}

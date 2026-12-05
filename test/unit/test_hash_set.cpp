// Unit tests for the private hash set in tif_hash_set.c.  These are
// characterization tests of existing behaviour, pinned against the contracts
// documented in tif_hash_set.h.
//
// TIFFHashSetClear, TIFFHashSetForeach and TIFFHashSetRemoveDeferRehash are
// declared under "#ifdef notused" and are not compiled into the library, so
// they cannot be tested here.

#include "tif_hash_set.h"
#include "tiffiop.h"
#include <cstdarg>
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

/* ===================================================================== */
/* ported from test/test_hash_set.c                                      */
/*                                                                       */
/* Hash-set and directory-tracking behaviour against the per-handle      */
/* memory limits.  No files are opened or parsed: each handle is a       */
/* zero-initialised structure that only carries the allocation account   */
/* and an error counter.                                                 */
/* ===================================================================== */

namespace
{

constexpr tmsize_t kHsBudget = 1048576;

struct HsFreeRecord
{
    TIFF *owner;
    unsigned int frees[4];
};

struct HsItem
{
    int key;
    unsigned int serial;
    HsFreeRecord *record;
};

unsigned long hsHashItem(const void *value)
{
    return (unsigned long)((const HsItem *)value)->key;
}

bool hsEqualItem(const void *left, const void *right)
{
    return ((const HsItem *)left)->key == ((const HsItem *)right)->key;
}

HsItem *hsNewItem(HsFreeRecord *record, int key, unsigned int serial)
{
    EXPECT_LT(serial, 4u);
    HsItem *item =
        (HsItem *)_TIFFmallocExt(record->owner, (tmsize_t)sizeof(HsItem));
    EXPECT_NE(item, nullptr);
    item->key = key;
    item->serial = serial;
    item->record = record;
    return item;
}

void hsFreeItem(TIFF *tif, void *value)
{
    HsItem *item = (HsItem *)value;
    EXPECT_EQ(item->record->owner, tif)
        << "free callback receives the owning handle";
    ASSERT_LT(item->serial, 4u);
    EXPECT_EQ(item->record->frees[item->serial], 0u)
        << "each item is freed once";
    item->record->frees[item->serial]++;
    _TIFFfreeExt(tif, value);
}

int hsCountError(TIFF *tif, void *userData, const char *module, const char *fmt,
                 va_list ap)
{
    (void)tif;
    (void)module;
    (void)fmt;
    (void)ap;
    ++*(unsigned int *)userData;
    return 1;
}

} // namespace

TEST(HashSet, MemoryAccountingLifecycleOnAHandle)
{
    TIFF tif = {};
    HsFreeRecord record = {&tif, {0}};
    HsItem key = {7, 0, nullptr};
    HsItem otherKey = {9, 0, nullptr};

    tif.tif_max_cumulated_mem_alloc = kHsBudget;
    ASSERT_EQ(tif.tif_cur_cumulated_mem_alloc, 0);
    TIFFHashSet *set =
        TIFFHashSetNew(&tif, hsHashItem, hsEqualItem, hsFreeItem);
    ASSERT_NE(set, nullptr);
    EXPECT_EQ(TIFFHashSetSize(set), 0);
    const tmsize_t emptyCharge = tif.tif_cur_cumulated_mem_alloc;
    EXPECT_GT(emptyCharge, 0) << "container allocations are accounted";

    HsItem *first = hsNewItem(&record, 7, 0);
    const tmsize_t firstCharge = tif.tif_cur_cumulated_mem_alloc;
    EXPECT_GT(firstCharge, emptyCharge)
        << "item allocation increases the account";
    ASSERT_TRUE(TIFFHashSetInsert(set, first));
    EXPECT_GT(tif.tif_cur_cumulated_mem_alloc, firstCharge)
        << "inserting a fresh node increases the account";
    EXPECT_EQ(TIFFHashSetLookup(set, &key), first);

    const tmsize_t beforeReplacement = tif.tif_cur_cumulated_mem_alloc;
    HsItem *replacement = hsNewItem(&record, 7, 1);
    ASSERT_TRUE(TIFFHashSetInsert(set, replacement))
        << "replace an equal-key item";
    EXPECT_EQ(TIFFHashSetSize(set), 1);
    EXPECT_EQ(TIFFHashSetLookup(set, &key), replacement);
    EXPECT_TRUE(record.frees[0] == 1 && record.frees[1] == 0)
        << "replacement frees the old item exactly once";
    EXPECT_EQ(tif.tif_cur_cumulated_mem_alloc, beforeReplacement)
        << "same-sized replacement preserves accounted bytes";

    ASSERT_TRUE(TIFFHashSetInsert(set, hsNewItem(&record, 9, 2)));
    EXPECT_EQ(TIFFHashSetSize(set), 2);
    EXPECT_TRUE(TIFFHashSetRemove(set, &key));
    EXPECT_TRUE(TIFFHashSetRemove(set, &otherKey));
    EXPECT_EQ(TIFFHashSetSize(set), 0);
    EXPECT_EQ(TIFFHashSetLookup(set, &key), nullptr);
    EXPECT_FALSE(TIFFHashSetRemove(set, &key))
        << "removing an absent key reports false";
    EXPECT_TRUE(record.frees[0] == 1 && record.frees[1] == 1 &&
                record.frees[2] == 1)
        << "remove-all invokes each applicable callback once";

    ASSERT_TRUE(TIFFHashSetInsert(set, hsNewItem(&record, 7, 3)))
        << "reuse an emptied set";
    EXPECT_EQ(TIFFHashSetSize(set), 1);
    TIFFHashSetDestroy(set);
    EXPECT_EQ(record.frees[3], 1u) << "destroy frees the remaining item";
    EXPECT_EQ(tif.tif_cur_cumulated_mem_alloc, 0)
        << "destroy releases container, items, and recycled nodes";
}

TEST(HashSet, FreeCallbackReceivesTheOwningHandle)
{
    /* A set created without a handle works the same way; its allocations
     * are not counted against any handle. */
    HsFreeRecord record = {nullptr, {0}};
    HsItem key = {5, 0, nullptr};
    TIFFHashSet *set =
        TIFFHashSetNew(nullptr, hsHashItem, hsEqualItem, hsFreeItem);
    ASSERT_NE(set, nullptr);
    ASSERT_TRUE(TIFFHashSetInsert(set, hsNewItem(&record, 5, 0)));
    HsItem *replacement = hsNewItem(&record, 5, 1);
    ASSERT_TRUE(TIFFHashSetInsert(set, replacement));
    EXPECT_EQ(TIFFHashSetSize(set), 1);
    EXPECT_EQ(TIFFHashSetLookup(set, &key), replacement);
    EXPECT_TRUE(record.frees[0] == 1 && record.frees[1] == 0)
        << "callback frees only the replaced item";
    EXPECT_TRUE(TIFFHashSetRemove(set, &key));
    EXPECT_EQ(record.frees[1], 1u) << "removal frees replacement";
    ASSERT_TRUE(TIFFHashSetInsert(set, hsNewItem(&record, 6, 2)));
    TIFFHashSetDestroy(set);
    EXPECT_EQ(record.frees[2], 1u) << "destroy frees the remaining item";
}

TEST(HashSet, TwoHandlesKeepSeparateAccounts)
{
    TIFF first = {}, second = {};
    HsFreeRecord firstRecord = {&first, {0}};
    HsFreeRecord secondRecord = {&second, {0}};
    HsItem key = {11, 0, nullptr};

    first.tif_max_cumulated_mem_alloc = kHsBudget;
    second.tif_max_cumulated_mem_alloc = kHsBudget;
    TIFFHashSet *firstSet =
        TIFFHashSetNew(&first, hsHashItem, hsEqualItem, hsFreeItem);
    ASSERT_NE(firstSet, nullptr);
    tmsize_t firstCharge = first.tif_cur_cumulated_mem_alloc;
    EXPECT_TRUE(firstCharge > 0 && second.tif_cur_cumulated_mem_alloc == 0)
        << "constructing first set charges only first handle";
    TIFFHashSet *secondSet =
        TIFFHashSetNew(&second, hsHashItem, hsEqualItem, hsFreeItem);
    ASSERT_NE(secondSet, nullptr);
    tmsize_t secondCharge = second.tif_cur_cumulated_mem_alloc;
    EXPECT_TRUE(secondCharge > 0 &&
                first.tif_cur_cumulated_mem_alloc == firstCharge)
        << "constructing second set leaves first account unchanged";

    ASSERT_TRUE(TIFFHashSetInsert(firstSet, hsNewItem(&firstRecord, 11, 0)));
    EXPECT_EQ(second.tif_cur_cumulated_mem_alloc, secondCharge)
        << "first insertion leaves second account unchanged";
    firstCharge = first.tif_cur_cumulated_mem_alloc;
    HsItem *secondItem = hsNewItem(&secondRecord, 11, 0);
    ASSERT_TRUE(TIFFHashSetInsert(secondSet, secondItem));
    EXPECT_EQ(first.tif_cur_cumulated_mem_alloc, firstCharge)
        << "second insertion leaves first account unchanged";
    secondCharge = second.tif_cur_cumulated_mem_alloc;

    EXPECT_TRUE(TIFFHashSetRemove(firstSet, &key));
    EXPECT_TRUE(firstRecord.frees[0] == 1 && secondRecord.frees[0] == 0)
        << "removal invokes only the first owner's callback";
    EXPECT_EQ(second.tif_cur_cumulated_mem_alloc, secondCharge);
    TIFFHashSetDestroy(firstSet);
    EXPECT_EQ(first.tif_cur_cumulated_mem_alloc, 0)
        << "destroying first set returns its account to zero";
    EXPECT_EQ(second.tif_cur_cumulated_mem_alloc, secondCharge);
    EXPECT_EQ(TIFFHashSetLookup(secondSet, &key), secondItem)
        << "second set retains its equal-key item";
    TIFFHashSetDestroy(secondSet);
    EXPECT_EQ(secondRecord.frees[0], 1u);
    EXPECT_EQ(second.tif_cur_cumulated_mem_alloc, 0);
}

TEST(HashSet, RemovalSucceedsWhenTheShrinkIsRejected)
{
    /* Removing from a table that has grown first tries to shrink it.
     * When the limit rejects the smaller table, the element must still
     * be removed. */
    static int values[40];
    TIFF tif = {};
    unsigned int errors = 0;

    tif.tif_errorhandler = hsCountError;
    tif.tif_errorhandler_user_data = &errors;
    tif.tif_max_cumulated_mem_alloc = kHsBudget;
    TIFFHashSet *set = TIFFHashSetNew(&tif, nullptr, nullptr, nullptr);
    ASSERT_NE(set, nullptr);
    const tmsize_t emptyCharge = tif.tif_cur_cumulated_mem_alloc;
    ASSERT_TRUE(TIFFHashSetInsert(set, &values[0]));
    const tmsize_t nodeCharge = tif.tif_cur_cumulated_mem_alloc - emptyCharge;
    ASSERT_GT(nodeCharge, 0) << "a node is accounted";
    for (int i = 1; i < 40; i++)
    {
        ASSERT_TRUE(TIFFHashSetInsert(set, &values[i]))
            << "insert past first growth";
    }
    EXPECT_GT(tif.tif_cur_cumulated_mem_alloc, emptyCharge + 40 * nodeCharge)
        << "the table has grown";
    EXPECT_EQ(errors, 0u) << "no error while there is room";

    /* No room for the smaller table. */
    tif.tif_max_cumulated_mem_alloc = tif.tif_cur_cumulated_mem_alloc;
    EXPECT_TRUE(TIFFHashSetRemove(set, &values[0]))
        << "removal succeeds when the shrink is rejected";
    EXPECT_EQ(errors, 1u) << "the limit rejected the smaller table";
    EXPECT_EQ(TIFFHashSetSize(set), 39);
    EXPECT_EQ(TIFFHashSetLookup(set, &values[0]), nullptr);
    for (int i = 1; i < 40; i++)
    {
        ASSERT_EQ(TIFFHashSetLookup(set, &values[i]), &values[i])
            << "other elements stay reachable after a rejected shrink";
    }

    /* With room again, the next removal shrinks the table. */
    tif.tif_max_cumulated_mem_alloc = kHsBudget;
    EXPECT_TRUE(TIFFHashSetRemove(set, &values[1]));
    EXPECT_EQ(errors, 1u) << "the shrink is no longer rejected";
    EXPECT_EQ(tif.tif_cur_cumulated_mem_alloc, emptyCharge + 40 * nodeCharge)
        << "the table is back to its first size";
    for (int i = 2; i < 40; i++)
    {
        ASSERT_EQ(TIFFHashSetLookup(set, &values[i]), &values[i])
            << "other elements stay reachable after a shrink";
    }
    TIFFHashSetDestroy(set);
    EXPECT_EQ(tif.tif_cur_cumulated_mem_alloc, 0)
        << "destroy releases the table and all nodes";
}

TEST(HashSet, DirectoryMapConstructionFailureIsReported)
{
    /* If either directory map cannot be created, the directory check
     * must report failure rather than accept a directory it cannot
     * track. */
    TIFF tif = {};
    unsigned int errors = 0;
    uint64_t diroff = 0;

    tif.tif_errorhandler = hsCountError;
    tif.tif_errorhandler_user_data = &errors;
    tif.tif_max_cumulated_mem_alloc = kHsBudget;
    TIFFHashSet *set = TIFFHashSetNew(&tif, nullptr, nullptr, nullptr);
    ASSERT_NE(set, nullptr);
    const tmsize_t setCharge = tif.tif_cur_cumulated_mem_alloc;
    TIFFHashSetDestroy(set);
    ASSERT_TRUE(setCharge > 1 && tif.tif_cur_cumulated_mem_alloc == 0)
        << "an empty set has a measurable charge";

    /* No room for the first map. */
    tif.tif_max_cumulated_mem_alloc = setCharge - 1;
    EXPECT_EQ(_TIFFCheckDirNumberAndOffset(&tif, 0, 8), 0)
        << "failure to create the offset map is reported";
    EXPECT_GT(errors, 0u);
    EXPECT_TRUE(tif.tif_map_dir_offset_to_number == nullptr &&
                tif.tif_map_dir_number_to_offset == nullptr)
        << "no map is left behind";
    EXPECT_EQ(tif.tif_cur_cumulated_mem_alloc, 0)
        << "a failed construction leaves nothing accounted";

    /* Room for the first map only. */
    errors = 0;
    tif.tif_max_cumulated_mem_alloc = 2 * setCharge - 1;
    EXPECT_EQ(_TIFFCheckDirNumberAndOffset(&tif, 0, 8), 0)
        << "failure to create the number map is reported";
    EXPECT_GT(errors, 0u);
    ASSERT_TRUE(tif.tif_map_dir_offset_to_number != nullptr &&
                tif.tif_map_dir_number_to_offset == nullptr)
        << "only the offset map exists";
    EXPECT_EQ(TIFFHashSetSize(tif.tif_map_dir_offset_to_number), 0)
        << "the directory was not recorded";
    EXPECT_EQ(tif.tif_cur_cumulated_mem_alloc, setCharge)
        << "only the offset map is accounted";

    /* With room, the same directory is accepted and tracked. */
    errors = 0;
    tif.tif_max_cumulated_mem_alloc = kHsBudget;
    EXPECT_EQ(_TIFFCheckDirNumberAndOffset(&tif, 0, 8), 1)
        << "the directory is accepted once both maps exist";
    EXPECT_EQ(errors, 0u);
    EXPECT_TRUE(_TIFFGetOffsetFromDirNumber(&tif, 0, &diroff) && diroff == 8)
        << "the directory is tracked";
    _TIFFCleanupIFDOffsetAndNumberMaps(&tif);
    EXPECT_EQ(tif.tif_cur_cumulated_mem_alloc, 0)
        << "cleanup releases both maps and the entry";
}

TEST(HashSet, BorrowerInsertFailureRollsBackTheOwnerMap)
{
    /* A new directory is inserted into the offset map, which owns the
     * entry, and then into the number map, which borrows it.  If the
     * second insertion fails, the first must be undone. */
    TIFF tif = {};
    unsigned int errors = 0;
    TIFFOffsetAndDirNumber key;
    const tmsize_t entryCharge = (tmsize_t)sizeof(TIFFOffsetAndDirNumber);
    uint64_t diroff = 0;

    tif.tif_errorhandler = hsCountError;
    tif.tif_errorhandler_user_data = &errors;
    tif.tif_max_cumulated_mem_alloc = kHsBudget;
    ASSERT_EQ(_TIFFCheckDirNumberAndOffset(&tif, 0, 8), 1);
    tmsize_t before = tif.tif_cur_cumulated_mem_alloc;
    ASSERT_EQ(_TIFFCheckDirNumberAndOffset(&tif, 1, 16), 1);
    const tmsize_t perDirectory = tif.tif_cur_cumulated_mem_alloc - before;
    ASSERT_TRUE(perDirectory > entryCharge &&
                (perDirectory - entryCharge) % 2 == 0)
        << "a directory costs one entry and one node in each map";
    const tmsize_t nodeCharge = (perDirectory - entryCharge) / 2;
    before = tif.tif_cur_cumulated_mem_alloc;
    EXPECT_EQ(errors, 0u);

    /* Room for the entry and the offset map's node, but not for the
     * number map's node. */
    tif.tif_max_cumulated_mem_alloc = before + entryCharge + nodeCharge;
    EXPECT_EQ(_TIFFCheckDirNumberAndOffset(&tif, 2, 24), 0)
        << "failure to insert into the number map is reported";
    EXPECT_GT(errors, 0u);
    key.offset = 24;
    key.dirNumber = 2;
    EXPECT_EQ(TIFFHashSetLookup(tif.tif_map_dir_offset_to_number, &key),
              nullptr)
        << "the offset map does not keep the entry";
    EXPECT_TRUE(TIFFHashSetSize(tif.tif_map_dir_offset_to_number) == 2 &&
                TIFFHashSetSize(tif.tif_map_dir_number_to_offset) == 2)
        << "both maps hold the same two directories";
    EXPECT_FALSE(_TIFFGetOffsetFromDirNumber(&tif, 2, &diroff))
        << "the directory is not tracked";
    EXPECT_LE(tif.tif_cur_cumulated_mem_alloc, before + nodeCharge)
        << "the entry is released";

    /* With room, the same directory is accepted and tracked in both
     * maps. */
    errors = 0;
    tif.tif_max_cumulated_mem_alloc = kHsBudget;
    EXPECT_EQ(_TIFFCheckDirNumberAndOffset(&tif, 2, 24), 1);
    EXPECT_EQ(errors, 0u);
    EXPECT_TRUE(TIFFHashSetSize(tif.tif_map_dir_offset_to_number) == 3 &&
                TIFFHashSetSize(tif.tif_map_dir_number_to_offset) == 3)
        << "both maps hold the three directories";
    EXPECT_TRUE(_TIFFGetOffsetFromDirNumber(&tif, 2, &diroff) && diroff == 24)
        << "the directory is tracked";
    _TIFFCleanupIFDOffsetAndNumberMaps(&tif);
    EXPECT_EQ(tif.tif_cur_cumulated_mem_alloc, 0)
        << "cleanup releases both maps and all entries";
}

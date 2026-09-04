/*
 * Permission to use, copy, modify, distribute, and sell this software and
 * its documentation for any purpose is hereby granted without fee, provided
 * that (i) the above copyright notices and this permission notice appear in
 * all copies of the software and related documentation, and (ii) the names of
 * Sam Leffler and Silicon Graphics may not be used in any advertising or
 * publicity relating to the software without the specific, prior written
 * permission of Sam Leffler and Silicon Graphics.
 *
 * THE SOFTWARE IS PROVIDED "AS-IS" AND WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS, IMPLIED OR OTHERWISE, INCLUDING WITHOUT LIMITATION, ANY
 * WARRANTY OF MERCHANTABILITY OR FITNESS FOR A PARTICULAR PURPOSE.
 *
 * IN NO EVENT SHALL SAM LEFFLER OR SILICON GRAPHICS BE LIABLE FOR
 * ANY SPECIAL, INCIDENTAL, INDIRECT OR CONSEQUENTIAL DAMAGES OF ANY KIND,
 * OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
 * WHETHER OR NOT ADVISED OF THE POSSIBILITY OF DAMAGE, AND ON ANY THEORY OF
 * LIABILITY, ARISING OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE
 * OF THIS SOFTWARE.
 */

/* Direct hash-set API tests. No files are opened or parsed. */
#include "tiffiop.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition, message)                                              \
    do                                                                         \
    {                                                                          \
        if (!(condition))                                                      \
        {                                                                      \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, message);       \
            exit(EXIT_FAILURE);                                                \
        }                                                                      \
    } while (0)

#define TEST_BUDGET ((tmsize_t)1048576)

typedef struct
{
    TIFF *owner;
    unsigned int frees[4];
} FreeRecord;

typedef struct
{
    int key;
    unsigned int serial;
    FreeRecord *record;
} Item;

static unsigned long hashItem(const void *value)
{
    return (unsigned long)((const Item *)value)->key;
}

static bool equalItem(const void *left, const void *right)
{
    return ((const Item *)left)->key == ((const Item *)right)->key;
}

static Item *newItem(FreeRecord *record, int key, unsigned int serial)
{
    Item *item;
    CHECK(serial < 4, "test item serial is in range");
    item = record->owner
               ? (Item *)_TIFFmallocExt(record->owner, (tmsize_t)sizeof(Item))
               : (Item *)malloc(sizeof(Item));
    CHECK(item != NULL, "allocate a small test item");
    item->key = key;
    item->serial = serial;
    item->record = record;
    return item;
}

static void recordFree(Item *item, TIFF *tif)
{
    CHECK(item->record->owner == tif,
          "free callback receives the owning handle");
    CHECK(item->serial < 4, "free callback receives a known item");
    CHECK(item->record->frees[item->serial] == 0, "each item is freed once");
    item->record->frees[item->serial]++;
}

static void freeItemExt(TIFF *tif, void *value)
{
    recordFree((Item *)value, tif);
    _TIFFfreeExt(tif, value);
}

static void freeItemLegacy(void *value)
{
    recordFree((Item *)value, NULL);
    free(value);
}

static void testExtendedLifecycle(void)
{
    TIFF tif = {0};
    FreeRecord record = {&tif, {0}};
    TIFFHashSet *set;
    Item key = {7, 0, NULL};
    Item otherKey = {9, 0, NULL};
    Item *first;
    Item *replacement;
    tmsize_t emptyCharge, firstCharge, beforeReplacement;

    tif.tif_max_cumulated_mem_alloc = TEST_BUDGET;
    CHECK(tif.tif_cur_cumulated_mem_alloc == 0, "initial account is zero");
    set = TIFFHashSetNewExt(&tif, hashItem, equalItem, freeItemExt);
    CHECK(set != NULL, "construct extended set");
    CHECK(TIFFHashSetSize(set) == 0, "new extended set is empty");
    emptyCharge = tif.tif_cur_cumulated_mem_alloc;
    CHECK(emptyCharge > 0, "container allocations are accounted");

    first = newItem(&record, 7, 0);
    firstCharge = tif.tif_cur_cumulated_mem_alloc;
    CHECK(firstCharge > emptyCharge, "item allocation increases the account");
    CHECK(TIFFHashSetInsert(set, first), "insert first extended item");
    CHECK(tif.tif_cur_cumulated_mem_alloc > firstCharge,
          "inserting a fresh node increases the account");
    CHECK(TIFFHashSetLookup(set, &key) == first, "lookup first extended item");

    beforeReplacement = tif.tif_cur_cumulated_mem_alloc;
    replacement = newItem(&record, 7, 1);
    CHECK(TIFFHashSetInsert(set, replacement), "replace an equal-key item");
    CHECK(TIFFHashSetSize(set) == 1, "replacement preserves set size");
    CHECK(TIFFHashSetLookup(set, &key) == replacement,
          "lookup returns replacement");
    CHECK(record.frees[0] == 1 && record.frees[1] == 0,
          "replacement frees the old item exactly once");
    CHECK(tif.tif_cur_cumulated_mem_alloc == beforeReplacement,
          "same-sized replacement preserves accounted bytes");

    CHECK(TIFFHashSetInsert(set, newItem(&record, 9, 2)), "insert another key");
    CHECK(TIFFHashSetSize(set) == 2, "two distinct keys are present");
    CHECK(TIFFHashSetRemove(set, &key), "remove replacement");
    CHECK(TIFFHashSetRemove(set, &otherKey), "remove remaining item");
    CHECK(TIFFHashSetSize(set) == 0, "remove-all empties the set");
    CHECK(TIFFHashSetLookup(set, &key) == NULL, "removed key is absent");
    CHECK(!TIFFHashSetRemove(set, &key),
          "removing an absent key reports false");
    CHECK(record.frees[0] == 1 && record.frees[1] == 1 && record.frees[2] == 1,
          "remove-all invokes each applicable callback once");

    CHECK(TIFFHashSetInsert(set, newItem(&record, 7, 3)),
          "reuse an emptied set");
    CHECK(TIFFHashSetSize(set) == 1, "reused set contains one item");
    TIFFHashSetDestroy(set);
    CHECK(record.frees[3] == 1, "destroy frees the remaining item");
    CHECK(tif.tif_cur_cumulated_mem_alloc == 0,
          "destroy releases container, items, and recycled nodes");
}

static void testLegacyCompatibility(void)
{
    FreeRecord record = {NULL, {0}};
    Item key = {5, 0, NULL};
    TIFFHashSet *set = TIFFHashSetNew(hashItem, equalItem, freeItemLegacy);
    Item *replacement;
    int borrowed[2] = {1, 2};

    CHECK(set != NULL, "construct legacy set");
    CHECK(TIFFHashSetInsert(set, newItem(&record, 5, 0)), "legacy insert");
    replacement = newItem(&record, 5, 1);
    CHECK(TIFFHashSetInsert(set, replacement), "legacy replacement");
    CHECK(TIFFHashSetSize(set) == 1, "legacy replacement preserves size");
    CHECK(TIFFHashSetLookup(set, &key) == replacement, "legacy lookup");
    CHECK(record.frees[0] == 1 && record.frees[1] == 0,
          "legacy callback frees only the replaced item");
    CHECK(TIFFHashSetRemove(set, &key), "legacy remove");
    CHECK(record.frees[1] == 1, "legacy removal frees replacement");
    CHECK(TIFFHashSetInsert(set, newItem(&record, 6, 2)), "legacy reuse");
    TIFFHashSetDestroy(set);
    CHECK(record.frees[2] == 1, "legacy destroy frees the remaining item");

    set = TIFFHashSetNew(NULL, NULL, NULL);
    CHECK(set != NULL, "construct legacy set with pointer defaults");
    CHECK(TIFFHashSetInsert(set, &borrowed[0]), "insert borrowed pointer");
    CHECK(TIFFHashSetLookup(set, &borrowed[0]) == &borrowed[0],
          "default lookup uses pointer identity");
    CHECK(TIFFHashSetLookup(set, &borrowed[1]) == NULL,
          "a different pointer is absent");
    TIFFHashSetDestroy(set);
    CHECK(borrowed[0] == 1, "NULL free callback leaves borrowed storage alone");
}

static void testTwoHandleIsolation(void)
{
    TIFF first = {0}, second = {0};
    FreeRecord firstRecord = {&first, {0}}, secondRecord = {&second, {0}};
    TIFFHashSet *firstSet, *secondSet;
    Item key = {11, 0, NULL};
    Item *secondItem;
    tmsize_t firstCharge, secondCharge;

    first.tif_max_cumulated_mem_alloc = TEST_BUDGET;
    second.tif_max_cumulated_mem_alloc = TEST_BUDGET;
    firstSet = TIFFHashSetNewExt(&first, hashItem, equalItem, freeItemExt);
    CHECK(firstSet != NULL, "construct first isolated set");
    firstCharge = first.tif_cur_cumulated_mem_alloc;
    CHECK(firstCharge > 0 && second.tif_cur_cumulated_mem_alloc == 0,
          "constructing first set charges only first handle");
    secondSet = TIFFHashSetNewExt(&second, hashItem, equalItem, freeItemExt);
    CHECK(secondSet != NULL, "construct second isolated set");
    secondCharge = second.tif_cur_cumulated_mem_alloc;
    CHECK(secondCharge > 0 && first.tif_cur_cumulated_mem_alloc == firstCharge,
          "constructing second set leaves first account unchanged");

    CHECK(TIFFHashSetInsert(firstSet, newItem(&firstRecord, 11, 0)),
          "insert into first isolated set");
    CHECK(second.tif_cur_cumulated_mem_alloc == secondCharge,
          "first insertion leaves second account unchanged");
    firstCharge = first.tif_cur_cumulated_mem_alloc;
    secondItem = newItem(&secondRecord, 11, 0);
    CHECK(TIFFHashSetInsert(secondSet, secondItem), "insert into second set");
    CHECK(first.tif_cur_cumulated_mem_alloc == firstCharge,
          "second insertion leaves first account unchanged");
    secondCharge = second.tif_cur_cumulated_mem_alloc;

    CHECK(TIFFHashSetRemove(firstSet, &key), "remove from first isolated set");
    CHECK(firstRecord.frees[0] == 1 && secondRecord.frees[0] == 0,
          "removal invokes only the first owner's callback");
    CHECK(second.tif_cur_cumulated_mem_alloc == secondCharge,
          "first removal leaves second account unchanged");
    TIFFHashSetDestroy(firstSet);
    CHECK(first.tif_cur_cumulated_mem_alloc == 0,
          "destroying first set returns its account to zero");
    CHECK(second.tif_cur_cumulated_mem_alloc == secondCharge,
          "destroying first set leaves second account unchanged");
    CHECK(TIFFHashSetLookup(secondSet, &key) == secondItem,
          "second set retains its equal-key item");
    TIFFHashSetDestroy(secondSet);
    CHECK(secondRecord.frees[0] == 1,
          "second owner receives its free callback");
    CHECK(second.tif_cur_cumulated_mem_alloc == 0,
          "destroying second set returns its account to zero");
}

int main(void)
{
    testExtendedLifecycle();
    testLegacyCompatibility();
    testTwoHandleIsolation();
    return EXIT_SUCCESS;
}

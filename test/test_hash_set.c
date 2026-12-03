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

/* Hash-set and directory-tracking tests against the per-handle memory
 * limits. No files are opened or parsed: each handle is a zero-initialised
 * structure that only carries the allocation account and an error counter. */
#include "tiffiop.h"

#include <stdarg.h>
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
    item = (Item *)_TIFFmallocExt(record->owner, (tmsize_t)sizeof(Item));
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

static void freeItem(TIFF *tif, void *value)
{
    recordFree((Item *)value, tif);
    _TIFFfreeExt(tif, value);
}

/* Counts the errors a handle reports and keeps the expected ones out of the
 * test log. */
static int countError(TIFF *tif, void *user_data, const char *module,
                      const char *fmt, va_list ap)
{
    (void)tif;
    (void)module;
    (void)fmt;
    (void)ap;
    ++*(unsigned int *)user_data;
    return 1;
}

static void testLifecycle(void)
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
    set = TIFFHashSetNew(&tif, hashItem, equalItem, freeItem);
    CHECK(set != NULL, "construct set");
    CHECK(TIFFHashSetSize(set) == 0, "new set is empty");
    emptyCharge = tif.tif_cur_cumulated_mem_alloc;
    CHECK(emptyCharge > 0, "container allocations are accounted");

    first = newItem(&record, 7, 0);
    firstCharge = tif.tif_cur_cumulated_mem_alloc;
    CHECK(firstCharge > emptyCharge, "item allocation increases the account");
    CHECK(TIFFHashSetInsert(set, first), "insert first item");
    CHECK(tif.tif_cur_cumulated_mem_alloc > firstCharge,
          "inserting a fresh node increases the account");
    CHECK(TIFFHashSetLookup(set, &key) == first, "lookup first item");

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

/* A set created without a handle works the same way; its allocations are
 * not counted against any handle. */
static void testNullHandle(void)
{
    FreeRecord record = {NULL, {0}};
    Item key = {5, 0, NULL};
    TIFFHashSet *set = TIFFHashSetNew(NULL, hashItem, equalItem, freeItem);
    Item *replacement;
    int borrowed[2] = {1, 2};

    CHECK(set != NULL, "construct set without a handle");
    CHECK(TIFFHashSetInsert(set, newItem(&record, 5, 0)),
          "insert without a handle");
    replacement = newItem(&record, 5, 1);
    CHECK(TIFFHashSetInsert(set, replacement), "replace without a handle");
    CHECK(TIFFHashSetSize(set) == 1, "replacement preserves size");
    CHECK(TIFFHashSetLookup(set, &key) == replacement,
          "lookup returns replacement");
    CHECK(record.frees[0] == 1 && record.frees[1] == 0,
          "callback frees only the replaced item");
    CHECK(TIFFHashSetRemove(set, &key), "remove without a handle");
    CHECK(record.frees[1] == 1, "removal frees replacement");
    CHECK(TIFFHashSetInsert(set, newItem(&record, 6, 2)),
          "reuse without a handle");
    TIFFHashSetDestroy(set);
    CHECK(record.frees[2] == 1, "destroy frees the remaining item");

    set = TIFFHashSetNew(NULL, NULL, NULL, NULL);
    CHECK(set != NULL, "construct set with pointer defaults");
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
    firstSet = TIFFHashSetNew(&first, hashItem, equalItem, freeItem);
    CHECK(firstSet != NULL, "construct first isolated set");
    firstCharge = first.tif_cur_cumulated_mem_alloc;
    CHECK(firstCharge > 0 && second.tif_cur_cumulated_mem_alloc == 0,
          "constructing first set charges only first handle");
    secondSet = TIFFHashSetNew(&second, hashItem, equalItem, freeItem);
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

/* Removing from a table that has grown first tries to shrink it. When the
 * limit rejects the smaller table, the element must still be removed. */
static void testRemovalAfterRejectedShrink(void)
{
    static int values[40];
    TIFF tif = {0};
    unsigned int errors = 0;
    TIFFHashSet *set;
    tmsize_t emptyCharge, nodeCharge;
    int i;

    tif.tif_errorhandler = countError;
    tif.tif_errorhandler_user_data = &errors;
    tif.tif_max_cumulated_mem_alloc = TEST_BUDGET;
    set = TIFFHashSetNew(&tif, NULL, NULL, NULL);
    CHECK(set != NULL, "construct set for the shrink test");
    emptyCharge = tif.tif_cur_cumulated_mem_alloc;
    CHECK(TIFFHashSetInsert(set, &values[0]), "insert first pointer");
    nodeCharge = tif.tif_cur_cumulated_mem_alloc - emptyCharge;
    CHECK(nodeCharge > 0, "a node is accounted");
    for (i = 1; i < 40; i++)
    {
        CHECK(TIFFHashSetInsert(set, &values[i]), "insert past first growth");
    }
    CHECK(tif.tif_cur_cumulated_mem_alloc > emptyCharge + 40 * nodeCharge,
          "the table has grown");
    CHECK(errors == 0, "no error while there is room");

    /* No room for the smaller table. */
    tif.tif_max_cumulated_mem_alloc = tif.tif_cur_cumulated_mem_alloc;
    CHECK(TIFFHashSetRemove(set, &values[0]),
          "removal succeeds when the shrink is rejected");
    CHECK(errors == 1, "the limit rejected the smaller table");
    CHECK(TIFFHashSetSize(set) == 39, "the element is removed");
    CHECK(TIFFHashSetLookup(set, &values[0]) == NULL,
          "the removed element is absent");
    for (i = 1; i < 40; i++)
    {
        CHECK(TIFFHashSetLookup(set, &values[i]) == &values[i],
              "other elements stay reachable after a rejected shrink");
    }

    /* With room again, the next removal shrinks the table. */
    tif.tif_max_cumulated_mem_alloc = TEST_BUDGET;
    CHECK(TIFFHashSetRemove(set, &values[1]), "removal with room to shrink");
    CHECK(errors == 1, "the shrink is no longer rejected");
    CHECK(tif.tif_cur_cumulated_mem_alloc == emptyCharge + 40 * nodeCharge,
          "the table is back to its first size");
    for (i = 2; i < 40; i++)
    {
        CHECK(TIFFHashSetLookup(set, &values[i]) == &values[i],
              "other elements stay reachable after a shrink");
    }
    TIFFHashSetDestroy(set);
    CHECK(tif.tif_cur_cumulated_mem_alloc == 0,
          "destroy releases the table and all nodes");
}

/* If either directory map cannot be created, the directory check must
 * report failure rather than accept a directory it cannot track. */
static void testMapConstructionFailure(void)
{
    TIFF tif = {0};
    unsigned int errors = 0;
    TIFFHashSet *set;
    tmsize_t setCharge;
    uint64_t diroff = 0;

    tif.tif_errorhandler = countError;
    tif.tif_errorhandler_user_data = &errors;
    tif.tif_max_cumulated_mem_alloc = TEST_BUDGET;
    set = TIFFHashSetNew(&tif, NULL, NULL, NULL);
    CHECK(set != NULL, "construct set to measure its charge");
    setCharge = tif.tif_cur_cumulated_mem_alloc;
    TIFFHashSetDestroy(set);
    CHECK(setCharge > 1 && tif.tif_cur_cumulated_mem_alloc == 0,
          "an empty set has a measurable charge");

    /* No room for the first map. */
    tif.tif_max_cumulated_mem_alloc = setCharge - 1;
    CHECK(_TIFFCheckDirNumberAndOffset(&tif, 0, 8) == 0,
          "failure to create the offset map is reported");
    CHECK(errors > 0, "the failure is reported as an error");
    CHECK(tif.tif_map_dir_offset_to_number == NULL &&
              tif.tif_map_dir_number_to_offset == NULL,
          "no map is left behind");
    CHECK(tif.tif_cur_cumulated_mem_alloc == 0,
          "a failed construction leaves nothing accounted");

    /* Room for the first map only. */
    errors = 0;
    tif.tif_max_cumulated_mem_alloc = 2 * setCharge - 1;
    CHECK(_TIFFCheckDirNumberAndOffset(&tif, 0, 8) == 0,
          "failure to create the number map is reported");
    CHECK(errors > 0, "the second failure is reported as an error");
    CHECK(tif.tif_map_dir_offset_to_number != NULL &&
              tif.tif_map_dir_number_to_offset == NULL,
          "only the offset map exists");
    CHECK(TIFFHashSetSize(tif.tif_map_dir_offset_to_number) == 0,
          "the directory was not recorded");
    CHECK(tif.tif_cur_cumulated_mem_alloc == setCharge,
          "only the offset map is accounted");

    /* With room, the same directory is accepted and tracked. */
    errors = 0;
    tif.tif_max_cumulated_mem_alloc = TEST_BUDGET;
    CHECK(_TIFFCheckDirNumberAndOffset(&tif, 0, 8) == 1,
          "the directory is accepted once both maps exist");
    CHECK(errors == 0, "no error once there is room");
    CHECK(_TIFFGetOffsetFromDirNumber(&tif, 0, &diroff) && diroff == 8,
          "the directory is tracked");
    _TIFFCleanupIFDOffsetAndNumberMaps(&tif);
    CHECK(tif.tif_cur_cumulated_mem_alloc == 0,
          "cleanup releases both maps and the entry");
}

/* A new directory is inserted into the offset map, which owns the entry,
 * and then into the number map, which borrows it. If the second insertion
 * fails, the first must be undone. */
static void testBorrowerInsertRollback(void)
{
    TIFF tif = {0};
    unsigned int errors = 0;
    TIFFOffsetAndDirNumber key;
    const tmsize_t entryCharge = (tmsize_t)sizeof(TIFFOffsetAndDirNumber);
    tmsize_t before, perDirectory, nodeCharge;
    uint64_t diroff = 0;

    tif.tif_errorhandler = countError;
    tif.tif_errorhandler_user_data = &errors;
    tif.tif_max_cumulated_mem_alloc = TEST_BUDGET;
    CHECK(_TIFFCheckDirNumberAndOffset(&tif, 0, 8) == 1, "track directory 0");
    before = tif.tif_cur_cumulated_mem_alloc;
    CHECK(_TIFFCheckDirNumberAndOffset(&tif, 1, 16) == 1, "track directory 1");
    perDirectory = tif.tif_cur_cumulated_mem_alloc - before;
    CHECK(perDirectory > entryCharge && (perDirectory - entryCharge) % 2 == 0,
          "a directory costs one entry and one node in each map");
    nodeCharge = (perDirectory - entryCharge) / 2;
    before = tif.tif_cur_cumulated_mem_alloc;
    CHECK(errors == 0, "no error while there is room");

    /* Room for the entry and the offset map's node, but not for the number
     * map's node. */
    tif.tif_max_cumulated_mem_alloc = before + entryCharge + nodeCharge;
    CHECK(_TIFFCheckDirNumberAndOffset(&tif, 2, 24) == 0,
          "failure to insert into the number map is reported");
    CHECK(errors > 0, "the failed insertion is reported as an error");
    key.offset = 24;
    key.dirNumber = 2;
    CHECK(TIFFHashSetLookup(tif.tif_map_dir_offset_to_number, &key) == NULL,
          "the offset map does not keep the entry");
    CHECK(TIFFHashSetSize(tif.tif_map_dir_offset_to_number) == 2 &&
              TIFFHashSetSize(tif.tif_map_dir_number_to_offset) == 2,
          "both maps hold the same two directories");
    CHECK(!_TIFFGetOffsetFromDirNumber(&tif, 2, &diroff),
          "the directory is not tracked");
    CHECK(tif.tif_cur_cumulated_mem_alloc <= before + nodeCharge,
          "the entry is released");

    /* With room, the same directory is accepted and tracked in both maps. */
    errors = 0;
    tif.tif_max_cumulated_mem_alloc = TEST_BUDGET;
    CHECK(_TIFFCheckDirNumberAndOffset(&tif, 2, 24) == 1,
          "the directory is accepted once there is room");
    CHECK(errors == 0, "no error once there is room");
    CHECK(TIFFHashSetSize(tif.tif_map_dir_offset_to_number) == 3 &&
              TIFFHashSetSize(tif.tif_map_dir_number_to_offset) == 3,
          "both maps hold the three directories");
    CHECK(_TIFFGetOffsetFromDirNumber(&tif, 2, &diroff) && diroff == 24,
          "the directory is tracked");
    _TIFFCleanupIFDOffsetAndNumberMaps(&tif);
    CHECK(tif.tif_cur_cumulated_mem_alloc == 0,
          "cleanup releases both maps and all entries");
}

int main(void)
{
    testLifecycle();
    testNullHandle();
    testTwoHandleIsolation();
    testRemovalAfterRejectedShrink();
    testMapConstructionFailure();
    testBorrowerInsertRollback();
    return EXIT_SUCCESS;
}

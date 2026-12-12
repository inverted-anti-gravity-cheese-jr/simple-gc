#include <stdio.h>
#include "types.h"
#include "heap.h"
#include "gc.h"

/* Payload size of each test object (80 B each together with the header,
   so the 4096 B heap holds 51 of them and then almost ends). */
#define CHUNK 56

int main(void) {
    /* Explicitly choose the heap size; HEAP_DEFAULT_SIZE is the #define
       constant from types.h. Any other value (e.g. 8192) works too. */
    HeapInit(HEAP_DEFAULT_SIZE);

    static Object *keep[MAX_ROOTS]; /* root slots for objects we keep alive */
    size_t kept = 0;

    /* Phase 1: allocate until the buffer is ALMOST full. Every 3rd
       object stays referenced (rooted); the other two thirds are
       garbage from the collector's point of view. */
    size_t allocated = 0;
    while (HeapFreeSpace() > sizeof(Object) + CHUNK) {
        Object *o = Alloc(CHUNK);
        if (!o) break;
        allocated++;
        if (allocated % 3 == 0) {
            keep[kept] = o;
            RegisterRoot(&keep[kept]);
            kept++;
        }
    }
    printf("Phase 1: allocated %zu objects of %d B until the buffer almost ended\n",
           allocated, CHUNK);
    HeapDebugPrint("after filling the heap");

    /* Phase 2: "free" some objects by dropping their references. */
    size_t freed = 0;
    for (size_t i = 0; i < kept; i += 2) {
        UnregisterRoot(&keep[i]);
        keep[i] = NULL;
        freed++;
    }
    printf("Phase 2: dropped references to %zu objects -> they are now garbage\n", freed);
    printf("         free space before GC: %zu B (one more object needs %zu B)\n",
           HeapFreeSpace(), sizeof(Object) + CHUNK);
    HeapDebugPrint("after dropping refs (GC not run yet)");

    /* Phase 3: run mark & sweep + compaction explicitly. */
    size_t used_before = HeapUsed();
    Object *probe = keep[1]; /* a surviving root, to observe compaction */
    printf("Phase 3: running GarbageCollect()...\n");
    GarbageCollect();
    printf("         reclaimed %zu B; live object moved by compaction: %p -> %p\n",
           used_before - HeapUsed(), (void *)probe, (void *)keep[1]);
    HeapDebugPrint("after GC + compaction");

    /* Phase 4: try to allocate the same amount that was freed. Before
       the GC this would have failed (not enough contiguous space);
       now it succeeds. */
    size_t reallocated = 0;
    for (size_t i = 0; i < freed; i++) {
        Object *o = Alloc(CHUNK);
        if (!o) break;
        keep[kept] = o;
        RegisterRoot(&keep[kept]);
        kept++;
        reallocated++;
    }
    printf("Phase 4: re-allocating the freed amount (%zu x %d B): %s\n",
           freed, CHUNK, reallocated == freed ? "SUCCESS" : "FAILED");
    HeapDebugPrint("after re-allocating the freed amount");

    /* Phase 5: with every object rooted, an oversized allocation must
       fail even though Alloc runs GC automatically first. */
    Object *big = Alloc(HeapFreeSpace() + 1);
    printf("Phase 5: allocating more than the free space with all objects live -> %s\n",
           big ? "unexpectedly succeeded" : "correctly failed (out of memory)");
    HeapDebugPrint("final state");

    HeapShutdown();
    return 0;
}

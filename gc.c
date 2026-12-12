#include "gc.h"
#include "heap.h"
#include <stdlib.h>
#include <string.h>

/* Explicit root set: addresses of the pointer variables that keep
   objects alive. */
static Object **roots[MAX_ROOTS];
static size_t root_count = 0;

void RegisterRoot(Object **root) {
    if (root && root_count < MAX_ROOTS) {
        roots[root_count++] = root;
    }
}

void UnregisterRoot(Object **root) {
    for (size_t i = 0; i < root_count; i++) {
        if (roots[i] == root) {
            roots[i] = roots[--root_count];
            return;
        }
    }
}

/* Depth-first mark. Any payload word that points to the start of
   another heap object is treated as a reference (conservative scan),
   so object graphs are followed transitively. */
static void Mark(Object *obj) {
    if (!obj || obj->marked) return;
    obj->marked = true;
    uintptr_t *payload = (uintptr_t *)ObjectData(obj);
    size_t words = obj->size / sizeof(uintptr_t);
    for (size_t i = 0; i < words; i++) {
        Object *ref = HeapFindObject((void *)payload[i]);
        if (ref) Mark(ref);
    }
}

typedef struct {
    Object *from;
    Object *to;
} Move;

static Object *Remap(Move *moves, size_t n, Object *old) {
    for (size_t i = 0; i < n; i++) {
        if (moves[i].from == old) return moves[i].to;
    }
    return old; /* not a live object: leave untouched */
}

/* Sweep: drop unmarked objects, then compact the survivors down to the
   start of the buffer so all free space is one contiguous block. */
static void SweepAndCompact(void) {
    unsigned char *base = HeapBase();
    size_t used = HeapUsed();

    /* Pass 1: collect live objects in address order, assign new spots. */
    size_t live_count = 0;
    for (Object *o = (Object *)base; (unsigned char *)o < base + used; ) {
        if (o->marked) live_count++;
        o = (Object *)((unsigned char *)o + sizeof(Object) + o->size);
    }
    Move *moves = malloc((live_count ? live_count : 1) * sizeof(Move));
    size_t new_off = 0, i = 0;
    for (Object *o = (Object *)base; (unsigned char *)o < base + used; ) {
        if (o->marked) {
            moves[i].from = o;
            moves[i].to = (Object *)(base + new_off);
            new_off += sizeof(Object) + o->size;
            i++;
        }
        o = (Object *)((unsigned char *)o + sizeof(Object) + o->size);
    }

    /* Pass 2: fix pointers (roots and interior references) while the
       old layout is still intact. Every reference found in a live
       object was marked, so it is guaranteed to be in the move table. */
    for (size_t r = 0; r < root_count; r++) {
        Object *o = *roots[r];
        if (o) *roots[r] = Remap(moves, live_count, o);
    }
    for (size_t m = 0; m < live_count; m++) {
        Object *o = moves[m].from;
        uintptr_t *payload = (uintptr_t *)ObjectData(o);
        size_t words = o->size / sizeof(uintptr_t);
        for (size_t w = 0; w < words; w++) {
            Object *ref = HeapFindObject((void *)payload[w]);
            if (ref) payload[w] = (uintptr_t)Remap(moves, live_count, ref);
        }
    }

    /* Pass 3: move survivors down. Destinations never reach the source
       of a later object (new offset <= old offset), so this is safe. */
    for (size_t m = 0; m < live_count; m++) {
        Object *from = moves[m].from;
        memmove(moves[m].to, from, sizeof(Object) + from->size);
    }

    HeapSetUsed(new_off);
    free(moves);
}

void GarbageCollect(void) {
    unsigned char *base = HeapBase();
    size_t used = HeapUsed();

    /* Clear all mark bits. */
    for (Object *o = (Object *)base; (unsigned char *)o < base + used; ) {
        o->marked = false;
        o = (Object *)((unsigned char *)o + sizeof(Object) + o->size);
    }

    /* Mark everything reachable from the roots. */
    for (size_t i = 0; i < root_count; i++) {
        if (*roots[i]) Mark(*roots[i]);
    }

    /* Sweep + compact. */
    SweepAndCompact();
}

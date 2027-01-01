#include <stdio.h>
#include <string.h>
#include <dlfcn.h>
#include "types.h"
#include "gc.h" /* only for MAX_ROOTS; no implementation is linked in */

/* Payload size of each test object (80 B each together with the header,
   so the 4096 B heap holds 51 of them and then almost ends). */
#define CHUNK 56

/* The test does not link against the GC/heap implementation. Instead it
   loads libsimplegc.so at runtime and resolves the public API (declared
   in heap.h / gc.h) with dlsym. The types and constants still come from
   the headers, which contain no code. The pointers are prefixed with
   "fn" so they don't collide with the declarations from gc.h. */

static void *lib;

static void (*fnHeapInit)(size_t size);
static void (*fnHeapShutdown)(void);
static Object *(*fnAlloc)(size_t size);
static size_t (*fnHeapUsed)(void);
static size_t (*fnHeapFreeSpace)(void);
static void (*fnHeapDebugPrint)(const char *label);
static void (*fnRegisterRoot)(Object **root);
static void (*fnUnregisterRoot)(Object **root);
static void (*fnGarbageCollect)(void);

/* Resolves one symbol into a function pointer. memcpy avoids the
   pedantic warning a direct void* -> function-pointer cast would raise. */
static int LoadSymbol(const char *name, void *fn_ptr, size_t fn_size) {
    void *sym = dlsym(lib, name);
    if (!sym) {
        fprintf(stderr, "dlsym(\"%s\") failed: %s\n", name, dlerror());
        return -1;
    }
    memcpy(fn_ptr, &sym, fn_size);
    return 0;
}

#define LOAD(sym, ptr) \
    if (LoadSymbol(#sym, &ptr, sizeof(ptr)) != 0) return 1

static int LoadLibrary(const char *path) {
    lib = dlopen(path, RTLD_NOW);
    if (!lib) {
        fprintf(stderr, "dlopen(\"%s\") failed: %s\n", path, dlerror());
        return -1;
    }
    LOAD(HeapInit, fnHeapInit);
    LOAD(HeapShutdown, fnHeapShutdown);
    LOAD(Alloc, fnAlloc);
    LOAD(HeapUsed, fnHeapUsed);
    LOAD(HeapFreeSpace, fnHeapFreeSpace);
    LOAD(HeapDebugPrint, fnHeapDebugPrint);
    LOAD(RegisterRoot, fnRegisterRoot);
    LOAD(UnregisterRoot, fnUnregisterRoot);
    LOAD(GarbageCollect, fnGarbageCollect);
    return 0;
}

int main(int argc, char **argv) {
    const char *lib_path = argc > 1 ? argv[1] : "./libsimplegc.so";
    if (LoadLibrary(lib_path) != 0) return 1;
    printf("Loaded GC/heap implementation from %s\n", lib_path);

    /* Explicitly choose the heap size; HEAP_DEFAULT_SIZE is the #define
       constant from types.h. Any other value (e.g. 8192) works too. */
    fnHeapInit(HEAP_DEFAULT_SIZE);

    static Object *keep[MAX_ROOTS]; /* root slots for objects we keep alive */
    size_t kept = 0;

    /* Phase 1: allocate until the buffer is ALMOST full. Every 3rd
       object stays referenced (rooted); the other two thirds are
       garbage from the collector's point of view. */
    size_t allocated = 0;
    while (fnHeapFreeSpace() > sizeof(Object) + CHUNK) {
        Object *o = fnAlloc(CHUNK);
        if (!o) break;
        allocated++;
        if (allocated % 3 == 0) {
            keep[kept] = o;
            fnRegisterRoot(&keep[kept]);
            kept++;
        }
    }
    printf("Phase 1: allocated %zu objects of %d B until the buffer almost ended\n",
           allocated, CHUNK);
    fnHeapDebugPrint("after filling the heap");

    /* Phase 2: "free" some objects by dropping their references. */
    size_t freed = 0;
    for (size_t i = 0; i < kept; i += 2) {
        fnUnregisterRoot(&keep[i]);
        keep[i] = NULL;
        freed++;
    }
    printf("Phase 2: dropped references to %zu objects -> they are now garbage\n", freed);
    printf("         free space before GC: %zu B (one more object needs %zu B)\n",
           fnHeapFreeSpace(), sizeof(Object) + CHUNK);
    fnHeapDebugPrint("after dropping refs (GC not run yet)");

    /* Phase 3: run mark & sweep + compaction explicitly. */
    size_t used_before = fnHeapUsed();
    Object *probe = keep[1]; /* a surviving root, to observe compaction */
    printf("Phase 3: running GarbageCollect()...\n");
    fnGarbageCollect();
    printf("         reclaimed %zu B; live object moved by compaction: %p -> %p\n",
           used_before - fnHeapUsed(), (void *)probe, (void *)keep[1]);
    fnHeapDebugPrint("after GC + compaction");

    /* Phase 4: try to allocate the same amount that was freed. Before
       the GC this would have failed (not enough contiguous space);
       now it succeeds. */
    size_t reallocated = 0;
    for (size_t i = 0; i < freed; i++) {
        Object *o = fnAlloc(CHUNK);
        if (!o) break;
        keep[kept] = o;
        fnRegisterRoot(&keep[kept]);
        kept++;
        reallocated++;
    }
    printf("Phase 4: re-allocating the freed amount (%zu x %d B): %s\n",
           freed, CHUNK, reallocated == freed ? "SUCCESS" : "FAILED");
    fnHeapDebugPrint("after re-allocating the freed amount");

    /* Phase 5: with every object rooted, an oversized allocation must
       fail even though Alloc runs GC automatically first. */
    Object *big = fnAlloc(fnHeapFreeSpace() + 1);
    printf("Phase 5: allocating more than the free space with all objects live -> %s\n",
           big ? "unexpectedly succeeded" : "correctly failed (out of memory)");
    fnHeapDebugPrint("final state");

    fnHeapShutdown();
    dlclose(lib);
    return 0;
}

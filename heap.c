#include "heap.h"
#include "gc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The managed heap: one buffer of heap_capacity bytes (allocated by
   HeapInit) with bump allocation on top of it. */
static unsigned char *heap = NULL;
static size_t heap_capacity = 0;
static size_t heap_used = 0;

static size_t AlignUp(size_t n) {
    return (n + (HEAP_ALIGN - 1)) & ~(size_t)(HEAP_ALIGN - 1);
}

void HeapInit(size_t size) {
    if (size == 0) size = HEAP_DEFAULT_SIZE;
    free(heap); /* allow re-initialization with a different size */
    heap = calloc(1, size);
    heap_capacity = size;
    heap_used = 0;
}

void HeapShutdown(void) {
    free(heap);
    heap = NULL;
    heap_capacity = 0;
    heap_used = 0;
}

unsigned char *HeapBase(void)   { return heap; }
size_t HeapCapacity(void)       { return heap_capacity; }
size_t HeapUsed(void)           { return heap_used; }
size_t HeapFreeSpace(void)      { return heap_capacity - heap_used; }
void   HeapSetUsed(size_t used) { heap_used = used; }

static Object *AllocRaw(enum ObjectType type, size_t size) {
    if (!heap) HeapInit(0); /* lazy init with HEAP_DEFAULT_SIZE */
    size = AlignUp(size);
    if (heap_used + sizeof(Object) + size > heap_capacity) {
        GarbageCollect(); /* reclaim first, like a real allocator would */
        if (heap_used + sizeof(Object) + size > heap_capacity) {
            return NULL;  /* still out of memory */
        }
    }
    Object *obj = (Object *)(heap + heap_used);
    obj->type = type;
    obj->size = size;
    obj->marked = false;
    memset(ObjectData(obj), 0, size); /* no stale pointers in the payload */
    heap_used += sizeof(Object) + size;
    return obj;
}

Object *Alloc(size_t size) {
    return AllocRaw(CLASS_OBJECT, size);
}

String *AllocStr(size_t length, const char *str) {
    String *s = (String *)AllocRaw(CLASS_STRING, sizeof(size_t) + length + 1);
    if (!s) return NULL;
    s->length = length;
    memcpy(s->chars, str, length + 1);
    return s;
}

Array *AllocArray(size_t length) {
    Array *a = (Array *)AllocRaw(CLASS_ARRAY, sizeof(size_t) + length * sizeof(uintptr_t));
    if (!a) return NULL;
    a->length = length;
    for (size_t i = 0; i < length; i++) a->items[i] = 0;
    return a;
}

Object *HeapFindObject(const void *ptr) {
    const unsigned char *p = (const unsigned char *)ptr;
    if (p < heap || p >= heap + heap_used) return NULL;
    Object *obj = (Object *)heap;
    while ((unsigned char *)obj < heap + heap_used) {
        if ((const void *)obj == ptr) return obj;
        obj = (Object *)((unsigned char *)obj + sizeof(Object) + obj->size);
    }
    return NULL;
}

void HeapDebugPrint(const char *label) {
    size_t count = 0, payload = 0;
    Object *obj = (Object *)heap;
    while ((unsigned char *)obj < heap + heap_used) {
        count++;
        payload += obj->size;
        obj = (Object *)((unsigned char *)obj + sizeof(Object) + obj->size);
    }
    printf("[HEAP] %-40s objects=%-3zu payload=%-5zu B headers=%-5zu B used=%-5zu/%-4zu B free=%-4zu B\n",
           label, count, payload, count * sizeof(Object), heap_used,
           heap_capacity, heap_capacity - heap_used);
}

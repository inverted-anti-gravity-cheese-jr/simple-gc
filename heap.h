#ifndef HEAP_H
#define HEAP_H

#include "types.h"

/* Allocates the heap buffer with `size` bytes and resets it to empty.
   Passing 0 uses HEAP_DEFAULT_SIZE. Safe to call again (the previous
   buffer is freed). */
void HeapInit(size_t size);

/* Frees the heap buffer. */
void HeapShutdown(void);

/* Allocates an object with `size` bytes of payload. Payload is zeroed.
   If the buffer is full, a garbage collection runs automatically first;
   returns NULL only when there is still not enough room after GC. */
Object *Alloc(size_t size);
String *AllocStr(size_t length, const char *str);
Array *AllocArray(size_t length);

/* Heap state accessors (also used by the collector). */
unsigned char *HeapBase(void);
size_t HeapCapacity(void);
size_t HeapUsed(void);
size_t HeapFreeSpace(void);
void   HeapSetUsed(size_t used);

/* Returns the object whose header starts exactly at ptr, or NULL if
   ptr is not the start of a heap object. */
Object *HeapFindObject(const void *ptr);

/* Debug: prints how many objects are allocated and how much memory
   they occupy (payload + headers) vs. the total heap capacity. */
void HeapDebugPrint(const char *label);

#endif /* HEAP_H */

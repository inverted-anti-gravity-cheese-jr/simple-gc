#ifndef GC_H
#define GC_H

#include "types.h"

#define MAX_ROOTS 256

/* Roots are addresses of pointer variables that keep objects alive
   (in C we must register them explicitly). */
void RegisterRoot(Object **root);
void UnregisterRoot(Object **root);

/* Mark & sweep with compaction: marks everything reachable from the
   roots, frees the rest, and moves the survivors to the start of the
   heap buffer so the free space becomes one contiguous block. */
void GarbageCollect(void);

#endif /* GC_H */

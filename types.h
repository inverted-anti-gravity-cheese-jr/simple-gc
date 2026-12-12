#ifndef TYPES_H
#define TYPES_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

/* Default heap size in bytes. Pass this (or any other value) to
   HeapInit() to say explicitly how large the heap buffer should be. */
#define HEAP_DEFAULT_SIZE 4096

/* Allocation granularity: payload sizes are rounded up to a multiple
   of this, so every object start stays aligned for pointer scanning. */
#define HEAP_ALIGN 8

enum ObjectType {
    CLASS_OBJECT,
    CLASS_STRING,
    CLASS_ARRAY
};

/* Common header of every heap object. The payload (size bytes) starts
   immediately after the header, so objects are packed contiguously
   inside the heap buffer. */
typedef struct Object {
    enum ObjectType type;
    size_t size;    /* payload bytes following this header */
    bool marked;    /* GC mark bit */
} Object;

typedef struct {
    Object obj;
    size_t length;
    char chars[];   /* flexible array member */
} String;

typedef struct {
    Object obj;
    size_t length;
    uintptr_t items[];  /* flexible array member */
} Array;

/* Pointer to the payload of an object. */
#define ObjectData(obj) ((void *)((char *)(obj) + sizeof(Object)))

#endif /* TYPES_H */

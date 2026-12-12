# simple-gc

A small learning project: a simple garbage collector in C. Instead of calling `free()` by hand, you register your pointers as **roots** and the collector figures out what is still reachable.

The whole heap is just one buffer (you pick the size in bytes with `HeapInit(...)`), and objects are allocated one after another inside it. `GarbageCollect()` does **mark & sweep**: it marks everything reachable from the roots, throws away the rest, and then **compacts** — slides the surviving objects to the start of the buffer so the free space is one big block again.

`main.c` is a little test: it fills the heap until it's almost full, drops some references, runs the GC, and then successfully allocates the same amount again. `HeapDebugPrint(...)` prints how many objects are in the heap and how much memory they take.

## Build & run

```sh
make        # builds ./myapp
./myapp     # runs the test
make check  # same, but with sanitizers enabled
```

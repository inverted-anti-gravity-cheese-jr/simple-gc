# simple-gc

A small learning project: a simple garbage collector in C. Instead of calling `free()` by hand, you register your pointers as **roots** and the collector figures out what is still reachable.

The whole heap is just one buffer (you pick the size in bytes with `HeapInit(...)`), and objects are allocated one after another inside it. `GarbageCollect()` does **mark & sweep**: it marks everything reachable from the roots, throws away the rest, and then **compacts** — slides the surviving objects to the start of the buffer so the free space is one big block again.

The GC and heap (`heap.c`, `gc.c`) are built as a **shared library**, `libsimplegc.so`. `main.c` is a little test that does not link against the implementation directly: it `dlopen()`s the library at runtime (path defaults to `./libsimplegc.so`, override with the first command-line argument) and resolves the API from `heap.h` / `gc.h` with `dlsym()`. The test fills the heap until it's almost full, drops some references, runs the GC, and then successfully allocates the same amount again. `HeapDebugPrint(...)` prints how many objects are in the heap and how much memory they take.

## Build & run

```sh
make        # builds ./libsimplegc.so and ./myapp
./myapp     # runs the test (loads ./libsimplegc.so)
./myapp /path/to/libsimplegc.so   # load the library from another path
make check  # same, but with sanitizers enabled
```

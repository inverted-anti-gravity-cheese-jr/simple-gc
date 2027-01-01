# simple-gc

![screenshot](image.png)

A small learning project: a simple garbage collector in C. Instead of calling `free()` by hand, you register your pointers as **roots** and the collector figures out what is still reachable.

The whole heap is just one buffer (you pick the size in bytes with `HeapInit(...)`), and objects are allocated one after another inside it. `GarbageCollect()` does **mark & sweep**: it marks everything reachable from the roots, throws away the rest, and then **compacts** — slides the surviving objects to the start of the buffer so the free space is one big block again.

The GC and heap (`heap.c`, `gc.c`) are built as a **shared library**, `libsimplegc.so`. `main.c` does not link against the implementation directly: it `dlopen()`s the library at runtime (path defaults to `./libsimplegc.so`, override with a command-line argument) and resolves the API from `heap.h` / `gc.h` with `dlsym()`.

## Build & run

```sh
make        # builds ./libsimplegc.so and ./myapp
./myapp     # opens a raylib window with a live heap visualization
make check  # builds with sanitizers and runs the console test once
```

`main.c` has two modes:

- **visual (default)**: opens a raylib window and runs the simulation
  **forever** — fill the heap (every 3rd object rooted), drop every other
  root, run the GC, repeat — until you close the window (X button or ESC)
  or send SIGINT/SIGTERM. The window shows:
  - the heap buffer as a bar, one block per object, width proportional to
    size: green = rooted (reachable), yellow = unrooted but marked by the
    last GC, red = unrooted/unmarked (garbage), dark gray = free space;
  - a scrolling graph of heap usage over time, with a yellow vertical
    line at every GC event, so the grow/shrink sawtooth is easy to see;
  - live stats: phase, object count, used/free bytes, roots, GC runs,
    bytes reclaimed by the last GC.
- **console (`--once`)**: runs the original five-phase test once and
  exits, without opening a window. Used by `make check`.

Both modes accept the library path as an argument:

```sh
./myapp --once ./libsimplegc_san.so   # console test against another build
./myapp /path/to/libsimplegc.so       # visual mode, custom library path
```

## Demo game: bullet hell on the GC heap (`demo/`)

`demo/game.c` is a small raylib bullet-hell game that runs entirely on the
garbage-collected heap: the game state, the entity list, every wall, enemy,
bullet and blood splat — even the raylib `Texture2D` handle of the sprite
sheet — are heap objects, all reachable from a single registered root
(`g_game`). You walk with WSAD, aim with the mouse and hold the left button
to shoot; three enemy types (patrolling slimes and skeletons, orbiting
skulls) spawn randomly across a small random map, shoot back with friendly
fire enabled, and die after a few hits, bursting into blood splatter. The
player has infinite life. Pressing TAB overlays a half-transparent heap
visualization — green blocks are objects reachable from the root, red ones
are garbage waiting for the next GC — together with a heap-usage graph that
marks every GC run, and G forces a collection on demand. The heap is 20 MB
(`HEAP_BYTES`) with a 128 KB soft limit (`--gc-limit KB`) that triggers a GC,
so the grow/reclaim sawtooth stays visible instead of taking hours to fill.

![game view](image_2.png)

![heap visualization, toggled with TAB](image_1.png)

```sh
make -C demo    # builds demo/game, linked against ../libsimplegc.so
./demo/game     # WSAD + mouse, TAB = heap viz, G = force GC, ESC = quit
```

## Requirements

- A C compiler and make.
- **raylib**, expected in `~/.local` (headers in `~/.local/include`,
  `libraylib.a` in `~/.local/lib`). To install it there, build from
  source and copy the artifacts manually.
